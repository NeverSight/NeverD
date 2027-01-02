**语言**: [English](../architecture.md) | [简体中文](architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← 文档索引](README.md)

# NeverD 架构

本指南梳理 NeverD 自有代码：二进制如何流经引擎、每项决策由哪个组件负责，以及应在何处修改。LLVM、Capstone 与 Unicorn 各自维护其架构。各指令、格式与后端的详细契约见[架构细节](architecture-details.md)。

<a id="contents"></a>
<!-- i18n-section: contents -->
## 目录

- [系统边界](#system-boundary)
- [IR 表示与路径](#ir-representations-and-routes)
- [组件映射](#component-map)
- [严格提升契约](#strict-lifting-contract)
- [格式与 ISA 所有权](#format-and-isa-ownership)
- [支持范围与测试深度](#support-and-test-depth)
- [在哪里修改](#where-to-edit)
- [目录布局](#directory-layout)
- [源码与对象替换](#source-and-object-replacement)
- [CPU 执行](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## 系统边界

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

每个客户端都通过 `include/neverd/sdk/NeverDCAPI.h` 中的公共 C API 进入引擎。`tools/neverd` 中的 CLI 解析命令并创建 `neverd_session_t`。引擎状态位于 `lib/sdk/capi/SessionImpl.h`。`neverd_session_load` 选择加载器并构建 `BinaryImage`，IR 操作按需运行 `lib/pipeline/Pipeline.cpp`。`neverd` 可执行文件链接 `neverd_shared`，后者使组件归档及其 LLVM 与 Capstone 依赖保持私有。

Qt 工作台将项目写入与浏览交给一个 `neverd-worker`，源码、IR 与图读取则在最多两个一次性只读 worker 中运行。所有 worker 使用同一 C API，因此这种拆分不会引入另一套引擎语义。见[桌面工作台](gui.md)。

构建期策略位于可执行文件边界：

- `cmake/NeverDMimalloc.cmake` 选择进程分配器。`libneverd`、插件与组件归档使用宿主分配器，嵌入 SDK 的应用保持各自的分配器。
- `cmake/NeverDPerformance.cmake` 负责加速提供者。组件通过 `neverd_task_scheduler` 使用共享的 oneTBB 调度器。
- `cmake/NeverDForks.cmake` 在每次构建前通过 `scripts/build.py` 解析 NeverSight 依赖分支，并冻结一份源码快照用于编译。

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## IR 表示与路径

| 阶段 | 用途 | 所属 |
|-------|---------|-------|
| **LowIR** | 架构无关的 `NdOp` 操作、基本块、CFG 与跳转表 | `lib/ir/low` |
| **MedIR** | 类型、调用约定、内存与栈模型、标志以及类 SSA 数据流 | `lib/ir/med` |
| **HighIR** | 面向可读 C 的结构化表达式与控制流 | `lib/ir/high` |
| **LLVM IR** | 优化、由 LLVM 派生的 C、代码生成与二进制重写 | `lib/backend/llvm` |

`LowIR -> MedIR` 是共享路径。此后路径取决于命令：

- 默认反编译使用 `MedIR -> HighIR -> C`，由 `lib/backend/c/HighC` 打印。
- `lift`、`decompile --llvm` 与 `patch` 使用 `MedIR -> LLVM IR` 并跳过 HighIR。`lib/backend/c/LLVMC` 从 LLVM IR 打印 C。
- `neverd fast-decompile` 是 `lib/fast` 中的独立路径。它复用加载器、解码器与提升器，但不构建 MedIR 或 HighIR。其输出仅供阅读。
- 实验性的[解释器源码恢复](interpreter-recovery.md)阶段在进入 MedIR 之前特化严格提升的 LowIR。其证据与原生指令及补丁证书保持分离。

查询译文时，传入的字符串可能被转交给变参调用，充当格式字符串。恢复源码参数时，系统依据导入函数的消息参数角色识别该字符串。只有在对应的调用点，且各直接调用方提供的只读格式字符串一致、没有冲突用法时，才会单独推断替换参数的类型。若参数暂存于私有栈槽，槽中值的用法会归到原参数，但栈槽的所有权不会转移。这些观察既不能证实原生 ABI，也不会改变变参声明。

如果调用方可能未对低字节做扩展，HighIR 通常会在函数入口保留整型提升后的类型。对于未导出的 x86-64 ELF 函数，若只比较低字节是否相等，并且各直接调用点传入了不同但扩展方式一致的实参，就可以进一步确定源码中该参数的类型。字节局部变量也可能是另一个较宽局部变量的副本，后者保存经符号扩展或零扩展的加载结果。只有通过完整的活跃性检查，比较时才能改读较宽的局部变量。这样既保留了原来的内存读取，也不会新增读取。

`PipelineOptions::allowsAnalysisRecovery` 将显示恢复与二进制输出分开。显示路径可以保留暂定函数体，LowIR、MedIR 与 HighIR 将其标记为 `AnalysisOnly`。补丁、LLVM 提升与解释器特化保持严格，因此显示成功并不表示该函数可用于补丁或原生异常处理。

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## 组件映射

每个组件是由 `add_neverd_component_library` 创建的静态归档。公共头文件在 `include/neverd` 下镜像这些目录。

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### 核心流水线

| 目录 | 职责 |
|-----------|----------------|
| `lib/loader` | 格式检测、PE/COFF、ELF 与 Mach-O 加载、`BinaryImage` 与函数发现 |
| `lib/decode` | Capstone 与原生解码，分发到提升器 |
| `lib/lift` | 各 ISA 的手写指令语义 |
| `lib/ir` | 通用类型、LowIR、MedIR、HighIR 与内建操作 |
| `lib/pipeline` | 函数检测与每条 IR 路径的编排 |
| `lib/backend/c` | HighC 与 LLVMC 渲染，以及 C++、Rust 与 Go 拼写 |
| `lib/backend/llvm` | MedIR 到 LLVM 的降低 |
| `lib/backend/codegen` | 代码生成、PE/ELF/Mach-O 补丁与原地重写 |
| `lib/pass` | LLVM IR 变换、简化与混淆 pass |
| `lib/fast` | 快速反编译的值模型与打印器 |
| `lib/sdk` | 公共 C ABI、会话、查询、持久化与插件；将引擎聚合为 `libneverd` |
| `lib/support` | 共享辅助函数与 SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### 类型、符号与库

| 目录 | 职责 |
|-----------|----------------|
| `lib/debug` | DWARF、PDB 与链接器映射调试信息 |
| `lib/types` | 本地类型库、PDB 类型导入与类型渲染 |
| `lib/sigs` | 签名解析、数据库与匹配 |
| `lib/libc` | C 库例程的调用模型 |

见[本地类型边界](../architecture-details.md#local-types-boundary)、[Microsoft Windows 类型库](../microsoft-windows-types.md)和[可复现的类型库日期](../type-generation-reproducibility.md)。

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### 分析与证明

| 目录 | 职责 |
|-----------|----------------|
| `lib/analysis/core` | 共享分析、有限域与证明编排 |
| `lib/analysis/llvm` | LLVM 导入、标量等价与循环恢复 |
| `lib/analysis/arch` | ISA 专用恢复适配器；原生解释器恢复仅针对 x64 实现 |
| `lib/analysis/bytecode` | 外部字节码校验与降低，包括 JVM、Lua 与 Python |
| `lib/symbolic` | 符号执行、有界路径探索与 MBA 简化 |
| `lib/solver` | 位向量编码与 SAT 求解，包括可选的 Z3 后端 |
| `lib/concolic` | 带回放的 Concolic 分支翻转 |
| `lib/safety` | 堆生命周期审计与拷贝越界搜寻 |
| `lib/diff` | 结构化二进制比较 |

求解器结论不确定时，绝不授权重写。见 [Bitvector 证明后端](solver.md)。

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### 执行与其他输入

| 目录 | 职责 |
|-----------|----------------|
| `lib/emulation` | 可选的 CPU 执行与来宾操作系统模型 |
| `lib/translate` | 实验性的 x86-64 到 AArch64 翻译 |
| `lib/modules` | 由调用方声明的运行时模块 |
| `lib/unpack` | 加壳可执行文件的恢复 |
| `lib/patch` | 交互式字节补丁、汇编与导出 |
| `lib/evm` | EVM 分析与发射 |
| `lib/sbf` | Solana SBF 分析与发射 |
| `lib/dalvik` | 共享的 DEX 解码与有界执行 |
| `lib/model` | 离线模型扫描 |
| `lib/web` | 离线 Web 制品分析 |
| `lib/plugin` | 进程插件宿主 |
| `lib/tools` | 插件宿主之上的工具调用 |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## 严格提升契约

解码器与提升器以严格模式启动。若指令能解码但没有对应提升器，提升器抛出 `UnliftedInstruction`，并带上其地址、助记符与操作数。切勿跳过、猜测或用 `NOP` 替换此类指令，也切勿仅为继续执行而捕获该异常。即使关闭严格提升，非法编码仍会解码失败。

为便于检查，`decompile --func` 与工作台会在被拒绝指令周围保留部分 C 视图，并标记其地址。未知长度只会停止该路径。此视图不可重新编译，且 `--check-all`、整单元输出与原生提升仍会报告拒绝。

函数准入需要已解码的指令与控制流证据。缺少展开元数据并不排除入口，准入代码也不授予重写异常的权限。

要修复拒绝：

1. 用该架构的最小夹具复现。
2. 在 `lib/lift/<ISA>` 中添加语义。
3. 在 `unittests/lift` 中检查 LowIR 形状。
4. 当指令具有可观察行为时，在 `unittests/semantic` 中添加 Unicorn 往返测试。

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## 格式与 ISA 所有权

加载与重写分处不同位置：

| 格式 | 加载与输入重定位 | 补丁与输出重定位 |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

提升器位于 `lib/lift/<ISA>`，覆盖 X86、AArch64、ARM、MIPS、RISCV、PowerPC、SPARC、Xtensa、AVR、M68K 与 SPU，声明在 `include/neverd/lift`。目标相关的 LLVM 发射在 `lib/backend/llvm/<ISA>`，代码生成在 `lib/backend/codegen/<ISA>`。

将共享 pass 的新目标相关规则放入按目标划分的表中，用表替代内联架构判断：

- ISA 事实是 `TargetRegInfo` traits，位于 `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`。
- 调用约定规则是 `CallArgumentConvention` 条目，位于 `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`，并在 `MedCallConvention.cpp` 中注册。
- 永不返回的函数按运行时列在 `include/neverd/libc` 下。

其他目标有各自的指南：[MIPS 分析](mips.md)、[RISC-V 与 PowerPC](riscv-powerpc.md)、[SPARC](../sparc.md)、[Xtensa](../xtensa.md)、[AVR](../avr.md)、[Game Boy Advance](../game-boy-advance.md)、[16 位 NE](ne.md)、[EVM 反编译](evm.md) 与 [Solana SBF 反编译](sbf.md)。托管与字节码输入也有各自的指南：[Java 产物恢复](jvm-recovery.md)、[Python 产物恢复](python-recovery.md)、[Lua 源码恢复](lua-recovery.md)、[WebAssembly](wasm.md) 与 [.NET 程序集](cil.md)。Motorola 68000 契约以及其他指令规则见[架构细节](architecture-details.md#motorola-68000)。另见 [Cell SPU](architecture-details.md#cell-spu)。面向使用者的指令与 IR 说明见[指令参考](../instruction-reference.md)和[IR 参考](../ir-reference.md)。查询归属与当前限制见 [x87 语义契约](../x87-semantics.md)。

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## 支持范围与测试深度

README 支持矩阵的每一格都已实现，但没有任何一格穷尽覆盖每个 opcode、ABI 边角情况或工具链。`unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` 覆盖全部 12 格的重写后端。集成深度不一：

| 格式 | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | 链接夹具 | 后端网格 | 链接夹具 | 链接 Thumb 夹具 |
| ELF | 链接夹具 + 往返测试 | 对象流水线 + 往返测试 | 链接夹具 + 往返测试 | 链接夹具 + 往返测试 |
| Mach-O | 链接夹具\* | PIC/no-PIC 对象流水线\* | 链接夹具\* | 后端网格 |

- **链接夹具**：链接后的可执行文件经过加载器、流水线与补丁。
- **对象流水线**：可重定位对象经过加载、每个 IR 阶段与反编译，不链接也不运行补丁后的二进制。
- **后端网格**：代表性 IR 经过重写代码生成器并在 Unicorn 中比较，不经过该格式的加载器。
- `*`：Mach-O 夹具需要面向目标的宿主工具链。现代 macOS 无法链接 i386 可执行文件，因此 i386 使用 thin 对象。

命令见[测试指南](testing.md)。

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## 在哪里修改

| 变更 | 从这里开始 | 用此验证 |
|--------|------------|-------------|
| 添加或修复一条指令 | `lib/lift/<ISA>`；若分发变化则改公共提升器头文件 | `unittests/lift` 以及 `unittests/semantic` 中的往返测试 |
| 添加一个 `NdOp` | `include/neverd/ir/NdOps.h`，然后是该操作的每个使用者 | `NeverDLiftTests` 及相关 `NeverDSemanticTests` 用例 |
| 更改 CFG 或函数发现 | `lib/ir/low`、`lib/loader/discovery`、`lib/pipeline/PipelineFuncDetect.cpp` | CFG 与跳转表提升测试，以及专项变换套件 |
| 添加 PE 输入重定位或展开规则 | `lib/loader/COFF` | `COFFARMFormatTests` 或新的加载器夹具 |
| 添加 PE 输出重定位或补丁规则 | `lib/backend/codegen/COFF` | `PatchFormatTests`、`RewriteCodegenRTTests` 以及 PE 后端网格 |
| 更改 ELF 或 Mach-O 行为 | `lib/loader/<Format>` 或 `lib/backend/codegen/<Format>` | 对应格式测试与重写网格 |
| 更改 MedIR 或 ABI 恢复 | `lib/ir/med` | 调用约定提升测试与跨 ISA 往返测试 |
| 更改结构化控制流 | `lib/ir/high` | `NeverDCFGLoopXformTests` 与结构化 C 测试 |
| 添加 LLVM 变换 | `lib/pass/ir` 与 `include/neverd/pass/ir` | 专项变换套件；若补丁输出变化则加上 `NeverDPatchFullTests` |
| 添加 C API 操作 | `include/neverd/sdk/NeverDCAPI.h` 与 `lib/sdk/capi/NeverDCAPI*.cpp`；仅改状态时才动 `SessionImpl.h` | SDK 与 CLI 测试；保持 `neverd_last_error` 与分配约定 |
| 添加 CLI 命令 | `tools/neverd/NeverDCLIOptions.cpp`、`NeverDCLI.h`、`tools/neverd/cmd/NeverDCmd*.cpp` 以及 `neverd.cpp` 中的分发 | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| 更改内存安全分析 | `lib/safety`、`include/neverd/safety`、`include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` 与 `NeverDSafetyIntegrationTests` |
| 添加语义回归 | `unittests/semantic` 中的专项文件，并在 `unittests/semantic/CMakeLists.txt` 中注册 | 构建其测试二进制，然后运行 `ctest -R` |

保持修改范围狭窄。不要仅为统一而去动无关的加载器、提升器或后端。

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## 目录布局

- 将架构专用实现放在其组件下的 `X86/`、`ARM/` 或 `AArch64/`。`X86/` 覆盖 i386、x64 与 x87。共享分发器与接口留在组件层。
- C 渲染器把架构辅助函数放在 `render/<architecture>/`，共享接口放在 `render/HighC/` 与 `render/LLVMC/`。
- 执行、分析与脱壳代码使用 `arch/<target>/`。
- 按 ELF、COFF 与 Mach-O 分组格式代码，包括格式拥有的编码与展开记录。
- 将架构专用测试放在 `x86/`、`x86_64/`、`x86_32/`、`arm32/` 或 `aarch64/`。

移动文件不会改变组件目标、导出符号或指令语义。

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## 源码与对象替换

`SourcePatchCompiler` 负责编译器身份与产物选择。`validateSourcePatchTarget` 准入源码与所提供的 IR，`bindSourcePatch` 认证 IR 入口映射。`PatchObject` 拥有原生节区、重定位与 FDE 范围。`COFFSourceImage` 安装编译器产出的 PE 输出。两条路径都通过 `publishSourcePatch` 事务发布。见[源码与原生对象 patch](source-patching.md)，SEH 与 C++ 展开见 [Windows 异常重建](windows-exception-reconstruction.md)。

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## CPU 执行

`lib/emulation` 独立于任何来宾操作系统运行来宾代码。单独构建时使用 `NEVERD_ENABLE_CPU_EMULATION`，或使用 `NEVERD_ENABLE_DRIVER_EMULATION` 以加入 x64 Windows 驱动环境。

| 目录 | 职责 |
|-----------|----------------|
| `core/` | 内存、故障、寄存器与共享执行规则 |
| `arch/` | x64 与 ARM64 状态、指令准入与页表 |
| `backends/` | Unicorn、KVM（Linux）、WHP（Windows）与 HVF（macOS） |
| `abi/` | 来宾调用约定 |
| `runtime/` | CPU 会话与工作负载预算 |
| `os/` | Windows、Linux、Android 与 Darwin 模型 |

对于经过校验的契约，`auto` 在 ISA 匹配时选择宿主硬件后端，否则选择 Unicorn。硬件不可用即为错误，执行在产生副作用后不再切换后端。Linux ARM64 KVM 与 Windows ARM64 WHP 仍有验证缺口。

见 [CPU 执行](cpu-execution.md)、[CPU 执行与来宾环境](emulation.md)、[来宾进程模拟](process-emulation.md)、[macOS/iOS 进程环境](darwin-emulation.md)、[macOS HVF](macos-hvf.md) 与 [Windows 驱动模拟](driver-emulation.md)。另见[远程调试](../remote-debugging.md)、[Android 原生模拟](../android-native-emulation.md)、[已发布 Android GKI 内核](android-gki-kernels.md)、[Linux 和 Android 内核镜像与模块](linux-kernel.md)、[运行时模块](runtime-modules.md)、[脱壳](unpack.md)、[驱动调度](driver-scheduling.md) 与 [离线 QEMU 保存检查](../qemu-save-snapshot.md)。

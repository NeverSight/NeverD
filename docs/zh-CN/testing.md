**语言**: [English](../testing.md) | [简体中文](testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← 文档索引](README.md)

# 测试 NeverD

NeverD 测试检查三件事：IR 表示是否具有预期形状、流水线路径能否处理二进制夹具，以及生成代码是否保持可观察行为。从覆盖本次变更的最小套件开始，有风险的变更再使用聚合目标。各套件的详细覆盖见[测试细节](testing-details.md)。

<a id="contents"></a>
<!-- i18n-section: contents -->
## 目录

- [配置测试构建](#configure-a-test-build)
- [增量 CTest 工作流](#incremental-ctest-workflow)
- [一次性目标](#one-shot-targets)
- [代码变更时应改哪些测试？](#which-tests-should-change-with-code)
- [测试布局](#test-layout)
- [夹具如何生成](#how-fixtures-are-produced)
- [专项套件](#focused-suites)
- [分配器验证](#allocator-validation)
- [加速库](#acceleration-libraries)
- [与 CI 的关系](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## 配置测试构建

除非启用 `BUILD_TESTING`，否则测试关闭。完整套件使用 Release。Debug 保留断言，但对基准测试过慢。

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` 每次运行都会刷新 NeverSight 依赖。将 `neverd-dependency-inputs.json`、`neverd-build-receipt.json` 与测试证据一并保存。刷新失败不算通过。

夹具需要 `PATH` 上的这些工具：

- 交叉编译用 `clang`，链接 ELF 与 PE 夹具另需 `ld.lld` 与 `lld-link`。
- SBF 源码测试需要 `rustc`，源码方言测试需要 `rustc` 与 `go`。
- 在 Windows 上，提升与调用契约测试会下载 x86_64 Linux 头文件。离线构建时设置 `NEVERD_TEST_LINUX_X64_SYSROOT`。
- 在 macOS 上，若独立 Clang 找不到 `libSystem`，则设置 `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"`。

跳过的测试属于未执行覆盖。阅读跳过原因，不要将其报告为通过。构建配置见 [CONTRIBUTING.md](CONTRIBUTING.md)。

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## 增量 CTest 工作流

构建所属可执行文件，然后运行其标签：

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

要运行单个用例，先列出名称再选择它：

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| 选项 | 用途 |
|--------|---------|
| `-N` | 列出用例但不运行 |
| `-L '<regex>'` | 按测试二进制标签选择 |
| `-R '<regex>'` | 按用例名称选择 |
| `--output-on-failure` | 仅显示失败用例的输出 |
| `--stop-on-failure` | 第一次失败后停止 |
| `--parallel 4` | 最多同时运行四个用例 |

CTest 以 `DISCOVERY_MODE PRE_TEST` 发现用例，因此二进制必须先存在。在复用的构建树中，过期可执行文件可能注册相同用例。检查 `ctest --show-only=json-v1`，然后使用 `ctest -I` 或直接运行重建后的二进制。超时位于 `cmake/AddNeverD.cmake`。

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## 一次性目标

这些目标会构建其依赖并运行 CTest，例如 `cmake --build build-release --target check-neverd`。

| CMake 目标 | 选择范围 |
|--------------|-----------|
| `check-neverd` | 每个已注册测试 |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | 每个 `NeverDSBF*Tests` 目标 |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` 排除单独的变换与补丁二进制。`NeverDIndCallXformTests` 与 `NeverDAvxUpperXformTests` 没有快捷目标，因此按标签选择。

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## 代码变更时应改哪些测试？

| 变更 | 先从此开始 | 然后考虑 |
|--------|------------|---------------|
| 提升器或解码器 | `NeverDLiftTests` 中的具名用例 | 对应的语义往返测试 |
| CFG、函数检测、跳转表 | `NeverDLiftTests` 中的 CFG 与 switch 用例 | `NeverDSwitchXformTests`、`NeverDCFGLoopXformTests`、`NeverDTwoTableXformTests` |
| MedIR、ABI、标志、类型、SSA | MedIR 与调用约定用例 | 跨 ISA 的 `NeverDSemanticTests` 用例 |
| HighIR 或结构化 C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`、`NeverDCSourcePresentationTests` |
| LLVM 到 C 的输出 | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| 加载器或输入重定位 | `unittests/lift` 中对应格式夹具 | 该格式的完整加载与反编译测试 |
| 重写代码生成 | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| 补丁所用的 LLVM 变换 | 专项变换二进制 | `NeverDPatchFullTests` |
| C API 或 CLI | `NeverDSessionCAPITests`、`unittests/semantic/common/CLIEndToEndTests.cpp`、`tools/neverd/tests/unified_cli_test.py` | 相关的流水线或格式套件 |
| EVM 或 SBF | 所属族中最小的 `NeverDEVM*Tests` 或 `NeverDSBF*Tests` 目标 | 该族的全部目标 |
| Cell SPU | `SPUDecoder`、`SPUImage`、`SPUInstruction`、`SPUInstructionShape` 与 `FastSPU` 用例 | `NeverDELFIntegerTargetTests` 与 `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`、`NeverDMedStackAlignmentTests` 与 `FastM68K.*` | 更改裸映像映射时再运行 `NeverDObjectInspectorTests` 与 `NeverDSessionCAPITests` |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` 与 `NeverDLiftTests` 中的 `GameBoyAdvancePipeline` 用例 | 卡带检查变化时再运行 `NeverDObjectInspectorTests` |
| Libc 识别 | `NeverDLibCTests` | 语义调用与 ABI 用例 |
| 内存安全分析 | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| 进程执行 | `NeverDTestProcessTests` | 每个受支持宿主上的一个受影响用例 |
| 离线函数语料 | `scripts.tests.test_make_function_samples`、`scripts.tests.test_prepare_function_corpus`、`scripts.tests.test_export_function_views`、`scripts.tests.test_check_function_corpus`、`scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | [函数语料](../function-corpus.md)流水线 |

在最低稳定边界上测试。用 LowIR 形状测试固定提升器行为，当两种看似合理的形状可能表现不同时再做往返测试。小型断言优于整个函数的 golden dump。

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## 测试布局

`add_neverd_unittest` 创建一个 GoogleTest 可执行文件，并为每个用例赋予等于目标名称的 CTest 标签。`unittests/` 下的大多数目录镜像 `lib/` 中的组件。

| 源 | 目标与 CTest 标签 | 覆盖范围 |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | 提升器、IR 阶段、加载器、重定位、反编译与补丁 |
| `unittests/semantic` | `NeverDSemanticTests` | 指令、ABI、控制流与 C 表达式语义 |
| `unittests/semantic` | `NeverDPatchFullTests` | 四种 ISA 与三种格式上的重写等价性 |
| `unittests/semantic` | `NeverD*XformTests` | 能快速重新链接的小型变换探针 |
| `unittests/loader` | `NeverDRawISATests` | 从原始字节识别指令集 |
| `unittests/libc` | `NeverDLibCTests` | 已知 libc 名称与分类 |
| `unittests/safety` | `NeverDSafetyTests`、`NeverDSafetyIntegrationTests` | 堆生命周期审计与拷贝越界搜寻 |
| `unittests/evm` | `NeverDEVM*Tests` | EVM 解码、分析、语义与后端 |
| `unittests/sbf` | `NeverDSBF*Tests` | SBF 加载、校验、语义与后端 |
| `unittests/plugin` | `NeverDPluginTests`、`NeverDPythonPluginTests` | 原生与 Python 插件 |
| `unittests/corpus` | `NeverD*EHCorpusTests` | 来自真实二进制的异常元数据 |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | 子进程、引号处理、重定向与退出码 |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) 与各目录中的 `CMakeLists.txt` 是注册的权威来源。

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### 固定二进制语料

`unittests/corpus` 是由真实工具链构建的二进制子模块，每个都按摘要固定，并带有最低恢复预期。在配置时启用：

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

每个族还有自己的目标，例如 `check-neverd-windows-eh-corpus`。

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## 夹具如何生成

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### 生成与检入的夹具

`unittests/lift/CMakeLists.txt` 在构建期间交叉编译 C 与汇编夹具。构建 `NeverDLiftTests` 会通过 `lift-test-objects` 刷新它们。如需手动实验，可将 `NEVERD` 指向另一 CLI。

`unittests/safety/fixtures/binaries` 保存检入的 x86-64 与 AArch64 PE、ELF 与 Mach-O 镜像。缺少任何一个都会导致配置失败。用 `make -C unittests/safety/fixtures matrix` 重新生成。

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Unicorn 差分往返测试

1. 编写小型 C 或汇编用例，或构建 LLVM IR。
2. 用 Clang 或 LLVM 为目标编译它。
3. 在 Unicorn 中运行原始机器码并记录结果。
4. 用 NeverD 提升它，再把发出的 LLVM IR 编译回机器码。
5. 用相同的 ABI、输入、内存布局与 CPU 模型运行新代码。
6. 比较结果。

共享测试驱动是 [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp)。设置 `NEVERD_SEMANTIC_HIGHC=1` 或 `NEVERD_SEMANTIC_LLVMC=1`，改为测试该路径反编译出的 C。比较两次此类运行的失败用例，以判断一次变更。确定性的语义失败必须使测试失败；仅在缺少外部工具时才跳过。

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### EVM 与 SBF 差分测试

EVM 与 SBF 套件将生成后端与独立解释器比较。更改任一族后，运行其全部目标。对于 EVM，还要运行针对上游的实时审计：

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

需要官方 oracle 或语料的 SBF 用例会在本地跳过，除非设置了 `NEVERD_SBPF_ORACLE` 与 `NEVERD_AGAVE_CONFORMANCE_ROOT`。见 [EVM 反编译](evm.md) 与 [Solana SBF 反编译](sbf.md)。

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## 专项套件

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### 异常 ELF 输入

内存测试将 50,000 次直接跳转、损坏的节表目录和 4 GiB 稀疏段组合起来，既检查能否完成分析，也核对指令覆盖和返回值。

对于 `ET_EXEC` 和 `ET_DYN`，分析器可以改用经独立校验的 `PT_LOAD` 映射，报告 `elf.section_table_invalid`，不改写输入。没有节表本身不是错误。`ELFLoader::validateBuffer` 仍会拒绝损坏的节表目录。加载器仍会校验目标指令集和 ABI。

恢复要求至少一个 `PT_LOAD` 段包含文件数据，不能替代 `ET_REL` 目标文件的节表，也不能推断存放在第 0 号节头里的程序头数量（`PN_XNUM`）。4 GiB 用例保留完整的虚拟地址范围，但只能读取有文件数据的前缀。

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### 快速反编译检查

`NeverDFastDecompileTests` 对每个架构的小型手工汇编镜像运行快速路径。单独统计被省略的函数，因为省略并不算改进。

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### GUI 函数列表与导航

工作台测试覆盖分页、取消、过滤重试与导航。见[桌面工作台](gui.md)。

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### 结构化二进制比较

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

这些回归不建立性能排名。见[二进制比较](../binary-diff.md)。

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### 库识别

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

见[库识别](library-recognition.md)。

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### MIPS ELF 分析与源码往返测试

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

原生往返测试 `unittests/lift/mips/native-object-roundtrip.py` 需要 Linux 上的 `qemu-user` 与 MIPS 的 GNU binutils。见 [MIPS 分析](mips.md)。

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### 源码与原生对象替换测试

`NeverDSourcePatchTests` 覆盖 C API、CLI、发布与异常。`NeverDSourcePatchMatrixTests` 覆盖四种架构与三种格式，`SourcePatchPE` 检查 PE 展开行。将 `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` 指向兼容的 Clang。`NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` 会把缺少 Windows 运行时输入变成失败。见[源码与原生对象 patch](source-patching.md)。

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### CPU、进程与驱动检查

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` 需要可用的 x64 KVM 宿主。`NeverDThreadPointerTests` 检查 x64 与 ARM64 上的线程指针访问。对于驱动，使用 `NEVERD_ENABLE_DRIVER_EMULATION=ON` 配置：

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` 将每个已校验后端与 Unicorn 比较。见 [CPU 执行](../architecture.md#cpu-execution)、[来宾进程模拟](process-emulation.md) 与 [Windows 驱动模拟](driver-emulation.md)。

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### 复现已校验的 ARM64 CPU 测量

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

重新构建前先保存基线可执行文件，然后比较两者：

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

这些是微基准，不测量完整操作系统吞吐量。见 [macOS HVF](macos-hvf.md)。

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### 运行时模块资源与持久缓冲区

[运行时模块参考](../runtime-modules.md#verification)列出各套件。还要测试上面的仅 CPU 构建，以及关闭执行的构建，后者由 `NeverDExecutionSDKDisabledTests` 检查 SDK。

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Android 类清单性能

测量前先运行 `check-neverd-mobile`。每次运行使用新的输出目录。

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## 分配器验证

分配器测试可以在没有 LLVM 的情况下运行：

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

在完整构建中，`NeverDAllocatorTests` 还会检查 SDK 分配：

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

用 `-DNEVERD_ENABLE_MIMALLOC=OFF` 重复独立运行，以覆盖系统分配器。要比较性能，分别在该选项关闭与开启时构建同一修订，在相同输入上交替运行 `neverd-bench`，并确认两次构建产生相同结果。

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## 加速库

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

将四个 `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` 选项全部设为 `OFF`，重复运行以得到基线。还要检查 `NEVERD_ENABLE_MIMALLOC=OFF`、Debug，以及 Unix 上的 ASan/UBSan。oneTBB 调度器不支持首次使用后的 fork 或动态卸载 SDK；此类宿主需要 `NEVERD_ENABLE_TBB=OFF`。用 `neverd-acceleration-bench` 或 `neverd-sorted-search-bench` 测量，并比较全部输出。

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## 与 CI 的关系

- `CI` 在 Linux、macOS 与 Windows 上构建带测试的 Release。`Repository and script checks` 作业先运行，`Source provenance` 并行运行。
- `scripts/audit_ci_test_inventory.py` 检查发现的测试，`scripts/audit_ci_test_results.py` 将每个选中测试与其结果对账。
- `LLVM Style` 运行文档检查。`EVM Upstream Audit` 运行 EVM 审计。`Desktop GUI` 负责 `tools/neverd-qt/`。
- 没有任何单个 CI 分片会运行每一个昂贵套件，因此带全部交叉工具的本地 `check-neverd` 是最完整的信号。

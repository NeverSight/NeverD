**Languages**: [English](testing.md) | [简体中文](zh-CN/testing.md) | [繁體中文](zh-TW/testing.md) | [日本語](ja/testing.md) | [한국어](ko/testing.md) | [Français](fr/testing.md) | [Deutsch](de/testing.md) | [Español](es/testing.md) | [Italiano](it/testing.md) | [Русский](ru/testing.md) | [العربية](ar/testing.md)

[← Documentation Index](README.md)

# Testing NeverD

NeverD tests check three things: that a representation has the expected shape, that a pipeline route handles a binary fixture, and that generated code keeps observable behavior. Start with the smallest suite that covers your change, and use the aggregate targets for risky changes. Detailed coverage for each suite is in [testing details](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Contents

- [Configure a test build](#configure-a-test-build)
- [Incremental CTest workflow](#incremental-ctest-workflow)
- [One-shot targets](#one-shot-targets)
- [Which tests should change with code?](#which-tests-should-change-with-code)
- [Test layout](#test-layout)
- [How fixtures are produced](#how-fixtures-are-produced)
- [Focused suites](#focused-suites)
- [Allocator validation](#allocator-validation)
- [Acceleration libraries](#acceleration-libraries)
- [CI relationship](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## Configure a test build

Tests are off unless `BUILD_TESTING` is enabled. Use Release for the full suite. Debug keeps assertions but is too slow for benchmarks.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` refreshes NeverSight dependencies on each run. Keep `neverd-dependency-inputs.json` and `neverd-build-receipt.json` with your test evidence. A failed refresh is not a pass.

Fixtures need these tools on `PATH`:

- `clang` for cross-compilation, plus `ld.lld` and `lld-link` for linked ELF and PE fixtures.
- `rustc` for the SBF source tests, and `rustc` and `go` for the source dialect tests.
- On Windows, the lift and call-contract tests download x86_64 Linux headers. Set `NEVERD_TEST_LINUX_X64_SYSROOT` for an offline build.
- On macOS, set `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"` if a standalone Clang cannot find `libSystem`.

A skipped test is unexecuted coverage. Read the skip reason and do not report it as a pass. See [CONTRIBUTING.md](../CONTRIBUTING.md) for build profiles.

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## Incremental CTest workflow

Build the owning executable, then run its label:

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

To run one case, list the names and then select it:

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| Option | Purpose |
|--------|---------|
| `-N` | List cases without running them |
| `-L '<regex>'` | Select by test-binary label |
| `-R '<regex>'` | Select by case name |
| `--output-on-failure` | Show output only for failures |
| `--stop-on-failure` | Stop after the first failure |
| `--parallel 4` | Run up to four cases at once |

CTest discovers cases with `DISCOVERY_MODE PRE_TEST`, so the binary must exist first. In a reused build tree, a stale executable can register the same cases. Check `ctest --show-only=json-v1`, then use `ctest -I` or run the rebuilt binary directly. Timeouts live in `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## One-shot targets

These targets build their dependencies and run CTest, for example `cmake --build build-release --target check-neverd`.

| CMake target | Selection |
|--------------|-----------|
| `check-neverd` | Every registered test |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | Every `NeverDSBF*Tests` target |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` excludes the separate transform and patch binaries. `NeverDIndCallXformTests` and `NeverDAvxUpperXformTests` have no shortcut target, so select them by label.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## Which tests should change with code?

| Change | Start with | Then consider |
|--------|------------|---------------|
| Lifter or decoder | A named case in `NeverDLiftTests` | The matching semantic roundtrip |
| CFG, function detection, jump tables | CFG and switch cases in `NeverDLiftTests` | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, flags, types, SSA | MedIR and calling-convention cases | Cross-ISA `NeverDSemanticTests` cases |
| HighIR or structured C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| LLVM-to-C output | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| Loader or input relocation | The matching format fixture in `unittests/lift` | A full load and decompile test for that format |
| Rewrite code generation | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| LLVM transform used by patching | The focused transform binary | `NeverDPatchFullTests` |
| C API or CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | The related pipeline or format suite |
| EVM or SBF | The smallest owning `NeverDEVM*Tests` or `NeverDSBF*Tests` target | All targets of that family |
| Cell SPU | The `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape` and `FastSPU` cases | `NeverDELFIntegerTargetTests` and `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests` and `FastM68K.*` | `NeverDObjectInspectorTests` and `NeverDSessionCAPITests` when raw mapping changes |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` and `GameBoyAdvancePipeline` cases in `NeverDLiftTests` | `NeverDObjectInspectorTests` when cartridge inspection changes |
| Libc recognition | `NeverDLibCTests` | Semantic call and ABI cases |
| Memory-safety analysis | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| Process execution | `NeverDTestProcessTests` | One affected case on each supported host |
| Offline function corpus | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | The [function corpus](function-corpus.md) pipeline |

Test at the lowest stable boundary. Use a LowIR shape test to pin down a lifter, and a roundtrip when two plausible shapes could behave differently. Prefer a small assertion to a golden dump of a whole function.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## Test layout

`add_neverd_unittest` creates one GoogleTest executable and gives each case a CTest label equal to the target name. Most directories under `unittests/` mirror a component in `lib/`.

| Source | Target and CTest label | Coverage |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Lifters, IR stages, loaders, relocations, decompilation and patching |
| `unittests/semantic` | `NeverDSemanticTests` | Instruction, ABI, control-flow and C-expression semantics |
| `unittests/semantic` | `NeverDPatchFullTests` | Rewrite equivalence across four ISAs and three formats |
| `unittests/semantic` | `NeverD*XformTests` | Small transform probes that relink quickly |
| `unittests/loader` | `NeverDRawISATests` | Instruction-set identification from raw bytes |
| `unittests/libc` | `NeverDLibCTests` | Known libc names and classification |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Heap-lifetime audit and copy-overflow hunt |
| `unittests/evm` | `NeverDEVM*Tests` | EVM decoding, analysis, semantics and backends |
| `unittests/sbf` | `NeverDSBF*Tests` | SBF loading, verification, semantics and backends |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | Native and Python plugins |
| `unittests/corpus` | `NeverD*EHCorpusTests` | Exception metadata from real binaries |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Child processes, quoting, redirection and exit codes |

[`unittests/CMakeLists.txt`](../unittests/CMakeLists.txt) and the `CMakeLists.txt` in each directory are the source of truth for registration.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### Pinned binary corpus

`unittests/corpus` is a submodule of binaries built by real toolchains, each pinned by digest with minimum recovery expectations. Enable it at configure time:

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

Each family also has its own target, such as `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## How fixtures are produced

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### Generated and checked-in fixtures

`unittests/lift/CMakeLists.txt` cross-compiles C and assembly fixtures during the build. Building `NeverDLiftTests` refreshes them through `lift-test-objects`. Set `NEVERD` to point these tests at another CLI for a manual experiment.

`unittests/safety/fixtures/binaries` holds checked-in PE, ELF and Mach-O images for x86-64 and AArch64. Configuration fails if one is missing. Regenerate them with `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Unicorn differential roundtrips

1. Write a small C or assembly case, or build LLVM IR.
2. Compile it for the target with Clang or LLVM.
3. Run the original machine code in Unicorn and record the result.
4. Lift it with NeverD and compile the emitted LLVM IR back to machine code.
5. Run the new code with the same ABI, inputs, memory layout and CPU model.
6. Compare the results.

The shared driver is [`SemanticRoundTripFixture.cpp`](../unittests/semantic/SemanticRoundTripFixture.cpp). Set `NEVERD_SEMANTIC_HIGHC=1` or `NEVERD_SEMANTIC_LLVMC=1` to test decompiled C from that route instead. Compare the failing cases of two such runs to judge a change. A deterministic semantic failure must fail the test; reserve skips for missing external tools.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### EVM and SBF differential tests

EVM and SBF suites compare generated backends with an independent interpreter. After changing either family, run all of its targets. For EVM, also run the live upstream audit:

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

SBF cases that need the official oracle or corpus skip locally unless `NEVERD_SBPF_ORACLE` and `NEVERD_AGAVE_CONFORMANCE_ROOT` are set. See [EVM](evm.md) and [Solana SBF](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## Focused suites

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### Adversarial ELF inputs

In-memory tests combine 50,000 direct jumps, a damaged section directory and a sparse 4 GiB segment. They check instruction coverage and the returned value, not just completion.

For `ET_EXEC` and `ET_DYN`, analysis can fall back to independent, checked `PT_LOAD` mappings. It reports `elf.section_table_invalid` without changing the input. A missing table is not itself an error. `ELFLoader::validateBuffer` still rejects a damaged directory. The loader still checks the target ISA and ABI.

Recovery needs at least one file-backed `PT_LOAD`. It cannot replace the sections of an `ET_REL` object or supply a program header count stored in section zero (`PN_XNUM`). In the 4 GiB case, the virtual range is preserved but only the file-backed prefix is readable.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### Fast decompile checks

`NeverDFastDecompileTests` runs the fast route on small hand-assembled images for each architecture. Count omitted functions separately, because an omission is not an improvement.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### GUI function lists and navigation

Workbench tests cover paging, cancellation, filter retry and navigation. See the [desktop workbench](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### Structural binary comparison

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

These regressions establish no performance ranking. See [binary comparison](binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### Library recognition

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

See [library recognition](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### MIPS ELF analysis and source roundtrips

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

The native roundtrip `unittests/lift/mips/native-object-roundtrip.py` needs `qemu-user` and GNU binutils for MIPS on Linux. See [MIPS analysis](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### Source and native object replacement tests

`NeverDSourcePatchTests` covers the C API, CLI, publication and exceptions. `NeverDSourcePatchMatrixTests` covers four architectures and three formats, and `SourcePatchPE` checks PE unwind rows. Point `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` at a compatible Clang. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` turns missing Windows runtime inputs into failures. See [source patches](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### CPU, process and driver checks

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` needs a usable x64 KVM host. `NeverDThreadPointerTests` checks thread-pointer access on x64 and ARM64. For drivers, configure with `NEVERD_ENABLE_DRIVER_EMULATION=ON`:

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` compares each checked backend with Unicorn. See [CPU execution](architecture.md#cpu-execution), [process emulation](process-emulation.md) and [driver emulation](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### Reproduce checked ARM64 CPU measurements

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Save the baseline executable before rebuilding, then compare the two:

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

These are microbenchmarks and do not measure full OS throughput. See [macOS HVF](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### Runtime module resources and persistent buffers

The [runtime module reference](runtime-modules.md#verification) lists the suites. Also test the CPU-only build above and a build with execution disabled, where `NeverDExecutionSDKDisabledTests` checks the SDK.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Android class inventory performance

Run `check-neverd-mobile` before measuring. Use a new output directory for each run.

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
## Allocator validation

The allocator tests can run without LLVM:

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

In a full build, `NeverDAllocatorTests` also checks SDK allocations:

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

Repeat the standalone run with `-DNEVERD_ENABLE_MIMALLOC=OFF` to cover the system allocator. To compare performance, build the same revision with the option off and on, alternate `neverd-bench` runs on identical inputs, and confirm that both builds produce the same results.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## Acceleration libraries

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

Repeat with all four `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` options set to `OFF` for the baseline. Also check `NEVERD_ENABLE_MIMALLOC=OFF`, Debug, and ASan/UBSan on Unix. The oneTBB scheduler does not support fork after first use or dynamic unloading of the SDK; such hosts need `NEVERD_ENABLE_TBB=OFF`. Measure with `neverd-acceleration-bench` or `neverd-sorted-search-bench` and compare all output.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## CI relationship

- `CI` builds Release with tests on Linux, macOS and Windows. The `Repository and script checks` job runs first, and `Source provenance` runs alongside.
- `scripts/audit_ci_test_inventory.py` checks the discovered tests, and `scripts/audit_ci_test_results.py` reconciles each selected test with its result.
- `LLVM Style` runs the documentation checks. `EVM Upstream Audit` runs the EVM audit. `Desktop GUI` owns `tools/neverd-qt/`.
- No single CI shard runs every expensive suite, so a local `check-neverd` with all cross tools is the most complete signal.

**語言**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← 文件索引](README.md)

# 測試 NeverD

NeverD 測試檢查三件事：表示是否具有預期形狀、管線路徑能否處理二進位 fixture，以及產生的程式碼是否保持可觀察行為。先從涵蓋本次變更的最小套件開始，高風險變更再使用彙總目標。各套件的詳細覆蓋見[測試細節](testing-details.md)。

<a id="contents"></a>
<!-- i18n-section: contents -->
## 目錄

- [設定測試建置](#configure-a-test-build)
- [增量 CTest 工作流程](#incremental-ctest-workflow)
- [一次性目標](#one-shot-targets)
- [程式碼變更時應改哪些測試？](#which-tests-should-change-with-code)
- [測試佈局](#test-layout)
- [Fixture 如何產生](#how-fixtures-are-produced)
- [聚焦套件](#focused-suites)
- [記憶體配置器驗證](#allocator-validation)
- [加速程式庫](#acceleration-libraries)
- [與 CI 的關係](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## 設定測試建置

除非啟用 `BUILD_TESTING`，否則不會建置測試。完整套件使用 Release。Debug 會保留斷言，但對基準測試過慢。

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` 每次執行都會更新 NeverSight 相依項目。請把 `neverd-dependency-inputs.json` 與 `neverd-build-receipt.json` 連同測試證據一併保留。更新失敗不算通過。

Fixture 需要這些工具位於 `PATH`：

- `clang` 用於交叉編譯，另需 `ld.lld` 與 `lld-link` 以產生已連結的 ELF 與 PE fixture。
- `rustc` 用於 SBF 原始碼測試，原始碼方言測試則需要 `rustc` 與 `go`。
- 在 Windows 上，提升與呼叫契約測試會下載 x86_64 Linux 標頭檔。離線建置請設定 `NEVERD_TEST_LINUX_X64_SYSROOT`。
- 在 macOS 上，若獨立 Clang 找不到 `libSystem`，請設定 `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"`。

被略過的測試屬於未執行的覆蓋。請讀取略過原因，不要把它回報為通過。建置設定見[貢獻指南](CONTRIBUTING.md)。

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## 增量 CTest 工作流程

先建置所屬可執行檔，再執行其標籤：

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

若只要執行單一案例，先列出名稱再選取：

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| 選項 | 用途 |
|--------|---------|
| `-N` | 列出案例但不執行 |
| `-L '<regex>'` | 依測試二進位標籤選取 |
| `-R '<regex>'` | 依案例名稱選取 |
| `--output-on-failure` | 僅在失敗時顯示輸出 |
| `--stop-on-failure` | 第一次失敗後停止 |
| `--parallel 4` | 最多同時執行四個案例 |

CTest 以 `DISCOVERY_MODE PRE_TEST` 發現案例，因此二進位必須先存在。在重用的建置樹中，過期的可執行檔可能註冊相同案例。請檢查 `ctest --show-only=json-v1`，再使用 `ctest -I` 或直接執行重建後的二進位。逾時設定位於 `cmake/AddNeverD.cmake`。

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## 一次性目標

這些目標會建置其相依項目並執行 CTest，例如 `cmake --build build-release --target check-neverd`。

| CMake 目標 | 選取範圍 |
|--------------|-----------|
| `check-neverd` | 每個已註冊測試 |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | 每個 `NeverDSBF*Tests` 目標 |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` 不含獨立的轉換與 patch 二進位。`NeverDIndCallXformTests` 與 `NeverDAvxUpperXformTests` 沒有捷徑目標，請依標籤選取。

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## 程式碼變更時應改哪些測試？

| 變更 | 先從這裡開始 | 接著考慮 |
|--------|------------|---------------|
| Lifter 或解碼器 | `NeverDLiftTests` 中的具名案例 | 對應的語意往返 |
| CFG、函式偵測、跳躍表 | `NeverDLiftTests` 中的 CFG 與 switch 案例 | `NeverDSwitchXformTests`、`NeverDCFGLoopXformTests`、`NeverDTwoTableXformTests` |
| MedIR、ABI、旗標、型別、SSA | MedIR 與呼叫慣例案例 | 跨 ISA 的 `NeverDSemanticTests` 案例 |
| HighIR 或結構化 C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`、`NeverDCSourcePresentationTests` |
| LLVM 至 C 輸出 | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| 載入器或輸入重定位 | `unittests/lift` 中對應的格式 fixture | 該格式的完整載入與反編譯測試 |
| 重寫程式碼產生 | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| Patch 使用的 LLVM 轉換 | 聚焦的轉換二進位 | `NeverDPatchFullTests` |
| C API 或 CLI | `NeverDSessionCAPITests`、`unittests/semantic/common/CLIEndToEndTests.cpp`、`tools/neverd/tests/unified_cli_test.py` | 相關的管線或格式套件 |
| EVM 或 SBF | 最小的所屬 `NeverDEVM*Tests` 或 `NeverDSBF*Tests` 目標 | 該系列的全部目標 |
| Cell SPU | `SPUDecoder`、`SPUImage`、`SPUInstruction`、`SPUInstructionShape` 與 `FastSPU` 用例 | `NeverDELFIntegerTargetTests` 與 `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`、`NeverDMedStackAlignmentTests` 與 `FastM68K.*` | 更改裸映像對應時再執行 `NeverDObjectInspectorTests` 與 `NeverDSessionCAPITests` |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` 與 `NeverDLiftTests` 中的 `GameBoyAdvancePipeline` 用例 | 卡帶檢查變化時再執行 `NeverDObjectInspectorTests` |
| Libc 識別 | `NeverDLibCTests` | 語意呼叫與 ABI 案例 |
| 記憶體安全分析 | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| 行程執行 | `NeverDTestProcessTests` | 每個受支援宿主上一個受影響案例 |
| 離線函式語料 | `scripts.tests.test_make_function_samples`、`scripts.tests.test_prepare_function_corpus`、`scripts.tests.test_export_function_views`、`scripts.tests.test_check_function_corpus`、`scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | [函式語料](../function-corpus.md)管線 |

在最低的穩定邊界進行測試。用 LowIR 形狀測試釘住 lifter；當兩種看似合理的形狀可能行為不同時，使用往返。寧可寫一個小斷言，也不要傾印整份函式的黃金輸出。

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## 測試佈局

`add_neverd_unittest` 建立一個 GoogleTest 可執行檔，並為每個案例指定與目標名稱相同的 CTest 標籤。`unittests/` 下的多數目錄對應 `lib/` 中的元件。

| 來源 | 目標與 CTest 標籤 | 覆蓋 |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Lifter、IR 階段、載入器、重定位、反編譯與 patch |
| `unittests/semantic` | `NeverDSemanticTests` | 指令、ABI、控制流程與 C 運算式語意 |
| `unittests/semantic` | `NeverDPatchFullTests` | 四種 ISA 與三種格式的重寫等價 |
| `unittests/semantic` | `NeverD*XformTests` | 可快速重新連結的小型轉換探針 |
| `unittests/loader` | `NeverDRawISATests` | 從原始位元組識別指令集 |
| `unittests/libc` | `NeverDLibCTests` | 已知 libc 名稱與分類 |
| `unittests/safety` | `NeverDSafetyTests`、`NeverDSafetyIntegrationTests` | 堆積生命週期稽核與複製溢位搜尋 |
| `unittests/evm` | `NeverDEVM*Tests` | EVM 解碼、分析、語意與後端 |
| `unittests/sbf` | `NeverDSBF*Tests` | SBF 載入、驗證、語意與後端 |
| `unittests/plugin` | `NeverDPluginTests`、`NeverDPythonPluginTests` | 原生與 Python 外掛 |
| `unittests/corpus` | `NeverD*EHCorpusTests` | 真實二進位中的例外中繼資料 |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | 子行程、引號、重新導向與結束碼 |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) 與各目錄中的 `CMakeLists.txt` 是註冊資訊的依據。

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### 固定的二進位語料庫

`unittests/corpus` 是由真實工具鏈建置的二進位子模組，每份都以摘要固定，並附最低恢復預期。在設定時啟用：

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

每個系列也有自己的目標，例如 `check-neverd-windows-eh-corpus`。

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## Fixture 如何產生

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### 產生的與已檢入的 fixture

`unittests/lift/CMakeLists.txt` 在建置期間交叉編譯 C 與組合語言 fixture。建置 `NeverDLiftTests` 會透過 `lift-test-objects` 更新它們。設定 `NEVERD` 可讓這些測試指向另一個 CLI，供手動實驗。

`unittests/safety/fixtures/binaries` 保存已檢入的 x86-64 與 AArch64 PE、ELF 與 Mach-O 映像。缺少任一檔案時設定會失敗。以 `make -C unittests/safety/fixtures matrix` 重新產生。

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Unicorn 差分往返

1. 撰寫小型 C 或組合語言案例，或建立 LLVM IR。
2. 以 Clang 或 LLVM 為目標編譯。
3. 在 Unicorn 中執行原始機器碼並記錄結果。
4. 以 NeverD 提升，再把輸出的 LLVM IR 編譯回機器碼。
5. 以相同的 ABI、輸入、記憶體佈局與 CPU 模型執行新程式碼。
6. 比較結果。

共用驅動是 [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp)。設定 `NEVERD_SEMANTIC_HIGHC=1` 或 `NEVERD_SEMANTIC_LLVMC=1`，改為測試該路徑反編譯出的 C。比較兩次這類執行的失敗案例，以判斷變更。確定性的語意失敗必須讓測試失敗；略過僅保留給缺少的外部工具。

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### EVM 與 SBF 差分測試

EVM 與 SBF 套件會把產生的後端與獨立直譯器比較。變更任一系列後，請執行其全部目標。對 EVM，另執行即時的上游稽核：

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

需要官方 oracle 或語料庫的 SBF 案例，除非設定 `NEVERD_SBPF_ORACLE` 與 `NEVERD_AGAVE_CONFORMANCE_ROOT`，否則會在本機略過。見 [EVM 反編譯](evm.md) 與 [Solana SBF 反編譯](sbf.md)。

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## 聚焦套件

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### 異常 ELF 輸入

記憶體測試將 50,000 次直接跳躍、損毀的區段表目錄與 4 GiB 稀疏載入區組合起來。除了確認分析完成，也會核對指令涵蓋範圍和回傳值。

對於 `ET_EXEC` 和 `ET_DYN`，分析器可改用經獨立驗證的 `PT_LOAD` 映射，回報 `elf.section_table_invalid`，不改寫輸入。沒有區段表本身並非錯誤。`ELFLoader::validateBuffer` 仍會拒絕損毀的區段表目錄。載入器仍會驗證目標指令集與 ABI。

復原需要至少一個含有檔案資料的 `PT_LOAD` 區段。它不能取代 `ET_REL` 目的檔的區段表，也不能推斷存放在第 0 號區段標頭裡的程式標頭數量（`PN_XNUM`）。4 GiB 測試案例保留完整的虛擬位址範圍，但只有檔案提供資料的前段可讀取。

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### 快速反編譯檢查

`NeverDFastDecompileTests` 對各架構的小型手工組譯映像執行快速路徑。省略的函式應另行計數，因為省略不算改進。

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### GUI 函式清單與導覽

工作臺測試涵蓋分頁、取消、篩選重試與導覽。見[桌面工作臺](gui.md)。

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### 結構性二進位比較

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

這些回歸不建立效能排名。見[二進位比較](../binary-diff.md)。

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### 程式庫識別

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

見[程式庫識別](library-recognition.md)。

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### MIPS ELF 分析與原始碼往返

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

原生往返 `unittests/lift/mips/native-object-roundtrip.py` 需要 Linux 上的 `qemu-user` 與 MIPS 的 GNU binutils。見[MIPS 分析](mips.md)。

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### 原始碼與原生物件替換測試

`NeverDSourcePatchTests` 涵蓋 C API、CLI、發布與例外。`NeverDSourcePatchMatrixTests` 涵蓋四種架構與三種格式，`SourcePatchPE` 檢查 PE 展開列。將 `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` 指向相容的 Clang。`NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` 會把缺少的 Windows 執行階段輸入轉成失敗。見[原始碼與原生物件 patch](source-patching.md)。

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### CPU、行程與驅動程式檢查

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` 需要可用的 x64 KVM 宿主。`NeverDThreadPointerTests` 檢查 x64 與 ARM64 上的執行緒指標存取。驅動程式請以 `NEVERD_ENABLE_DRIVER_EMULATION=ON` 設定：

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` 把每個已核對後端與 Unicorn 比較。見[CPU 執行](../architecture.md#cpu-execution)、[來賓行程模擬](process-emulation.md) 與 [Windows 驅動模擬](driver-emulation.md)。

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### 重現已核對的 ARM64 CPU 量測

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

重建前先保存基線可執行檔，再比較兩者：

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

這些是微基準測試，並不量測完整作業系統吞吐量。見[macOS HVF](macos-hvf.md)。

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### 執行階段模組資源與持續緩衝區

[執行階段模組參考](../runtime-modules.md#verification)列出相關套件。另請測試上述僅 CPU 的建置，以及關閉執行的建置；後者由 `NeverDExecutionSDKDisabledTests` 檢查 SDK。

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Android 類別清冊效能

量測前先執行 `check-neverd-mobile`。每次執行使用新的輸出目錄。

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
## 記憶體配置器驗證

記憶體配置器測試可以在沒有 LLVM 的情況下執行：

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

完整建置中，`NeverDAllocatorTests` 也會檢查 SDK 配置：

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

以 `-DNEVERD_ENABLE_MIMALLOC=OFF` 重複獨立執行，以涵蓋系統記憶體配置器。若要比較效能，請以同一修訂分別在關閉與開啟該選項下建置，對相同輸入交替執行 `neverd-bench`，並確認兩份建置產生相同結果。

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## 加速程式庫

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

將全部四個 `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` 選項設為 `OFF` 以取得基線並重複執行。另檢查 `NEVERD_ENABLE_MIMALLOC=OFF`、Debug，以及 Unix 上的 ASan/UBSan。oneTBB 排程器不支援首次使用後 fork，也不支援動態卸載 SDK；這類宿主需要 `NEVERD_ENABLE_TBB=OFF`。以 `neverd-acceleration-bench` 或 `neverd-sorted-search-bench` 量測，並比較全部輸出。

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## 與 CI 的關係

- `CI` 在 Linux、macOS 與 Windows 上以 Release 建置並執行測試。`Repository and script checks` 工作先執行，`Source provenance` 同時進行。
- `scripts/audit_ci_test_inventory.py` 檢查已發現的測試，`scripts/audit_ci_test_results.py` 將每個選取的測試與其結果對帳。
- `LLVM Style` 執行文件檢查。`EVM Upstream Audit` 執行 EVM 稽核。`Desktop GUI` 負責 `tools/neverd-qt/`。
- 沒有任何單一 CI 分片會執行每個昂貴套件，因此在具備全部交叉工具時，本機 `check-neverd` 是最完整的訊號。

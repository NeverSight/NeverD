**語言**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← 文件索引](README.md)

# NeverD 架構

本指南描繪 NeverD 自有程式碼：二進位如何流經引擎、每項決策由哪個元件負責，以及應在何處修改。LLVM、Capstone 與 Unicorn 仍維護各自的架構。個別指令、格式與後端的詳細契約見[架構細節](architecture-details.md)。

<a id="contents"></a>
<!-- i18n-section: contents -->
## 目錄

- [系統邊界](#system-boundary)
- [IR 表示與路徑](#ir-representations-and-routes)
- [元件對照](#component-map)
- [嚴格提升契約](#strict-lifting-contract)
- [格式與 ISA 所有權](#format-and-isa-ownership)
- [支援範圍與測試深度](#support-and-test-depth)
- [應在何處修改](#where-to-edit)
- [目錄佈局](#directory-layout)
- [原始碼與物件替換](#source-and-object-replacement)
- [CPU 執行](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## 系統邊界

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

每個用戶端都透過 `include/neverd/sdk/NeverDCAPI.h` 中的公開 C API 進入引擎。`tools/neverd` 中的 CLI 解析命令並建立 `neverd_session_t`。引擎狀態位於 `lib/sdk/capi/SessionImpl.h`。`neverd_session_load` 選擇載入器並建立 `BinaryImage`，IR 操作則依需求執行 `lib/pipeline/Pipeline.cpp`。`neverd` 可執行檔連結 `neverd_shared`，後者讓元件封存檔及其 LLVM 與 Capstone 相依項目保持私有。

Qt 工作臺把專案寫入與瀏覽交給單一 `neverd-worker`，並在最多兩個用完即棄的唯讀工作行程中讀取原始碼、IR 與圖。所有工作行程都使用同一套 C API，因此這項拆分不會加入另一套引擎語意。見[桌面工作臺](gui.md)。

建置期策略位於可執行檔邊界：

- `cmake/NeverDMimalloc.cmake` 選擇行程記憶體配置器。`libneverd`、外掛與元件封存檔使用宿主的記憶體配置器，嵌入 SDK 的應用程式則保留自己的。
- `cmake/NeverDPerformance.cmake` 負責加速提供者。元件透過 `neverd_task_scheduler` 使用共用的 oneTBB 排程器。
- `cmake/NeverDForks.cmake` 在每次建置前透過 `scripts/build.py` 解析 NeverSight 相依分支，並凍結一份原始碼快照供編譯使用。

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## IR 表示與路徑

| 階段 | 用途 | 歸屬 |
|-------|---------|-------|
| **LowIR** | 與架構無關的 `NdOp` 操作、基本區塊、CFG 與跳躍表 | `lib/ir/low` |
| **MedIR** | 型別、呼叫慣例、記憶體與堆疊模型、旗標與近似 SSA 的資料流 | `lib/ir/med` |
| **HighIR** | 用於可讀 C 的結構化運算式與控制流程 | `lib/ir/high` |
| **LLVM IR** | 最佳化、由 LLVM 衍生的 C、程式碼產生與二進位重寫 | `lib/backend/llvm` |

`LowIR -> MedIR` 為共用路徑。其後路徑依命令而定：

- 預設反編譯使用 `MedIR -> HighIR -> C`，由 `lib/backend/c/HighC` 輸出。
- `lift`、`decompile --llvm` 與 `patch` 使用 `MedIR -> LLVM IR` 並略過 HighIR。`lib/backend/c/LLVMC` 從 LLVM IR 輸出 C。
- `neverd fast-decompile` 是 `lib/fast` 中的獨立路徑。它重用載入器、解碼器與 lifter，但不建立 MedIR 或 HighIR。其輸出僅供閱讀。
- 實驗性的[直譯器原始碼恢復](interpreter-recovery.md)階段會在 MedIR 之前特化嚴格提升後的 LowIR。其證據與原生指令及 patch 憑證分開保存。

查詢譯文時，傳入的字串可能會轉交給可變參數呼叫，作為格式字串。還原原始碼參數時，系統依據匯入函式的訊息參數角色辨識該字串。只有在相符的呼叫點，且各直接呼叫端提供的唯讀格式字串一致、沒有衝突用法時，才會另外推斷替換參數的型別。若參數暫存於私用堆疊槽，槽中值的用法會歸到原參數，但儲存空間的所有權不會轉移。這些觀察既不能證實原生 ABI，也不會變更可變參數宣告。

若呼叫端可能未擴展低位元組，HighIR 通常會在函式入口保留整數提升後的型別。對於未匯出的 x86-64 ELF 函式，若只比較低位元組是否相等，且各直接呼叫點傳入不同但擴展方式一致的引數，就能進一步確定原始碼中該參數的型別。單一位元組的區域變數也可能是另一個較寬區域變數的副本，後者保存經符號擴展或零擴展的載入結果。只有通過完整的活躍性檢查，才能在比較時改讀較寬的區域變數。這樣會保留原有的記憶體讀取，不會新增讀取。

`PipelineOptions::allowsAnalysisRecovery` 區分顯示用恢復與二進位輸出。顯示路徑可以保留暫定本體，LowIR、MedIR 與 HighIR 會將其標為 `AnalysisOnly`。patch、LLVM 提升與直譯器特化仍維持嚴格，因此顯示成功並不表示該函式已具備 patch 或原生例外處理的資格。

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## 元件對照

每個元件都是由 `add_neverd_component_library` 建立的靜態封存檔。公開標頭檔在 `include/neverd` 下對應這些目錄。

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### 核心管線

| 目錄 | 職責 |
|-----------|----------------|
| `lib/loader` | 格式偵測、PE/COFF、ELF 與 Mach-O 載入、`BinaryImage` 與函式發現 |
| `lib/decode` | Capstone 與原生解碼，並分派至 lifter |
| `lib/lift` | 各 ISA 手寫的指令語意 |
| `lib/ir` | 共用型別、LowIR、MedIR、HighIR 與 intrinsic |
| `lib/pipeline` | 函式偵測，以及每條 IR 路徑的協調 |
| `lib/backend/c` | HighC 與 LLVMC 呈現，以及 C++、Rust 與 Go 的寫法 |
| `lib/backend/llvm` | MedIR 降至 LLVM |
| `lib/backend/codegen` | 程式碼產生、PE/ELF/Mach-O patch 與就地重寫 |
| `lib/pass` | LLVM IR 轉換、化簡與混淆 pass |
| `lib/fast` | 快速反編譯的值模型與印出器 |
| `lib/sdk` | 公開 C ABI、工作階段、查詢、持久化與外掛；將引擎彙整為 `libneverd` |
| `lib/support` | 共用輔助函式與 SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### 型別、符號與程式庫

| 目錄 | 職責 |
|-----------|----------------|
| `lib/debug` | DWARF、PDB 與連結器對照表的除錯資訊 |
| `lib/types` | 本機型別程式庫、PDB 型別匯入與型別呈現 |
| `lib/sigs` | 簽章解析、資料庫與比對 |
| `lib/libc` | C 程式庫常式的呼叫模型 |

見[本機型別邊界](../architecture-details.md#local-types-boundary)、[Microsoft Windows 型別程式庫](../microsoft-windows-types.md)和[可重現的型別程式庫日期](../type-generation-reproducibility.md)。

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### 分析與證明

| 目錄 | 職責 |
|-----------|----------------|
| `lib/analysis/core` | 共用分析、有限域與證明協調 |
| `lib/analysis/llvm` | LLVM 匯入、純量等價與迴圈恢復 |
| `lib/analysis/arch` | ISA 專用恢復配接器；原生直譯器恢復目前僅實作 x64 |
| `lib/analysis/bytecode` | 外部位元組碼驗證與下降，包含 JVM、Lua 與 Python |
| `lib/symbolic` | 符號執行、有界路徑探索與 MBA 化簡 |
| `lib/solver` | 位元向量編碼與 SAT 求解，包含可選的 Z3 後端 |
| `lib/concolic` | 帶重播的 concolic 分支翻轉 |
| `lib/safety` | 堆積生命週期稽核與複製溢位搜尋 |
| `lib/diff` | 結構性二進位比較 |

求解器若得出無法判定的結果，絕不得授權重寫。見[Bitvector 證明後端](solver.md)。

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### 執行與其他輸入

| 目錄 | 職責 |
|-----------|----------------|
| `lib/emulation` | 可選的 CPU 執行與來賓作業系統模型 |
| `lib/translate` | 實驗性的 x86-64 至 AArch64 翻譯 |
| `lib/modules` | 呼叫方宣告的執行階段模組 |
| `lib/unpack` | 加殼可執行檔的恢復 |
| `lib/patch` | 互動式位元組 patch、組譯與匯出 |
| `lib/evm` | EVM 分析與輸出 |
| `lib/sbf` | Solana SBF 分析與輸出 |
| `lib/dalvik` | 共用 DEX 解碼與有界執行 |
| `lib/model` | 離線模型掃描 |
| `lib/web` | 離線 Web 製品分析 |
| `lib/plugin` | 行程外掛宿主 |
| `lib/tools` | 外掛宿主之上的工具呼叫 |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## 嚴格提升契約

解碼器與 lifter 以嚴格模式啟動。若指令能解碼但沒有對應的 lifter，lifter 會拋出 `UnliftedInstruction`，並附上其位址、助憶碼與運算元。絕不可略過、猜測或以 `NOP` 取代這類指令，也絕不可只為了繼續執行而捕捉該例外。即使關閉嚴格提升，非法編碼仍會在解碼階段失敗。

供檢視時，`decompile --func` 與工作臺會在被拒絕的指令周圍保留部分 C 檢視，並標出其位址。未知長度只會停止該路徑。此檢視不可重新編譯，且 `--check-all`、整單元輸出與原生提升仍會回報拒絕。

函式准入需要已解碼的指令與控制流程證據。缺少展開中繼資料並不排除某個入口，准入程式碼也不授予改寫例外的權限。

若要修正一次拒絕：

1. 以該架構的最小 fixture 重現。
2. 在 `lib/lift/<ISA>` 加入語意。
3. 在 `unittests/lift` 檢查 LowIR 形狀。
4. 當該指令具有可觀察行為時，在 `unittests/semantic` 加入 Unicorn 往返。

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## 格式與 ISA 所有權

載入與重寫分屬不同位置：

| 格式 | 載入與輸入重定位 | Patch 與輸出重定位 |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

Lifter 位於 `lib/lift/<ISA>`，涵蓋 X86、AArch64、ARM、MIPS、RISCV、PowerPC、SPARC、Xtensa、AVR、M68K 與 SPU，宣告則在 `include/neverd/lift`。目標專用的 LLVM 輸出位於 `lib/backend/llvm/<ISA>`，程式碼產生位於 `lib/backend/codegen/<ISA>`。

共用 pass 的新目標專用規則應放入各目標的資料表，不要寫成內嵌的架構檢查：

- ISA 事實是 `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp` 中的 `TargetRegInfo` 特性。
- 呼叫慣例規則是 `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp` 中的 `CallArgumentConvention` 項目，並在 `MedCallConvention.cpp` 註冊。
- 永不返回的函式依執行階段列於 `include/neverd/libc`。

其他目標各有指南：[MIPS 分析](mips.md)、[RISC-V 與 PowerPC](riscv-powerpc.md)、[SPARC](../sparc.md)、[Xtensa](../xtensa.md)、[AVR](../avr.md)、[Game Boy Advance](../game-boy-advance.md)、[16 位元 NE](../ne.md)、[EVM 反編譯](evm.md) 與 [Solana SBF 反編譯](sbf.md)。受控與位元組碼輸入也各有指南：[Java 產物還原](jvm-recovery.md)、[Python 產物還原](python-recovery.md)、[Lua 原始碼還原](lua-recovery.md)、[WebAssembly](../wasm.md) 與 [.NET 組件](../cil.md)。Motorola 68000 契約以及其他指令規則見[架構細節](architecture-details.md#motorola-68000)。另見 [Cell SPU](architecture-details.md#cell-spu)。面向使用者的指令與 IR 說明見[指令參考](../instruction-reference.md)與[IR 參考](../ir-reference.md)。查詢歸屬與目前限制見 [x87 語意契約](../x87-semantics.md)。

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## 支援範圍與測試深度

README 支援矩陣的每一格都已實作，但沒有任何一格窮盡涵蓋每個 opcode、ABI 邊界情況或工具鏈。`unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` 涵蓋全部 12 格的重寫後端。整合深度不一：

| 格式 | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | 已連結 fixture | 後端網格 | 已連結 fixture | 已連結 Thumb fixture |
| ELF | 已連結 fixture + 往返 | 目的檔管線 + 往返 | 已連結 fixture + 往返 | 已連結 fixture + 往返 |
| Mach-O | 已連結 fixture\* | PIC/no-PIC 目的檔管線\* | 已連結 fixture\* | 後端網格 |

- **已連結 fixture**：已連結的可執行檔經過載入器、管線與 patch。
- **目的檔管線**：可重定位目的檔經過載入、每個 IR 階段與反編譯，但不連結或執行 patched 二進位。
- **後端網格**：代表性 IR 經過重寫程式碼產生器，並在 Unicorn 中比較，不經過該格式的載入器。
- `*`：Mach-O fixture 需要目標的宿主工具鏈。現代 macOS 無法連結 i386 可執行檔，因此 i386 使用 thin 目的檔。

命令見[測試指南](testing.md)。

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## 應在何處修改

| 變更 | 從這裡開始 | 以此驗證 |
|--------|------------|-------------|
| 新增或修正指令 | `lib/lift/<ISA>`；若分派變更，則含公開 lifter 標頭檔 | `unittests/lift` 以及 `unittests/semantic` 中的往返 |
| 新增 `NdOp` | `include/neverd/ir/NdOps.h`，接著是該操作的每個消費者 | `NeverDLiftTests` 與相關的 `NeverDSemanticTests` 案例 |
| 變更 CFG 或函式發現 | `lib/ir/low`、`lib/loader/discovery`、`lib/pipeline/PipelineFuncDetect.cpp` | CFG 與跳躍表提升測試、聚焦的轉換套件 |
| 新增 PE 輸入重定位或展開規則 | `lib/loader/COFF` | `COFFARMFormatTests` 或新的載入器 fixture |
| 新增 PE 輸出重定位或 patch 規則 | `lib/backend/codegen/COFF` | `PatchFormatTests`、`RewriteCodegenRTTests` 與 PE 後端網格 |
| 變更 ELF 或 Mach-O 行為 | `lib/loader/<Format>` 或 `lib/backend/codegen/<Format>` | 對應的格式測試與重寫網格 |
| 變更 MedIR 或 ABI 恢復 | `lib/ir/med` | 呼叫慣例提升測試與跨 ISA 往返 |
| 變更結構化控制流程 | `lib/ir/high` | `NeverDCFGLoopXformTests` 與結構化 C 測試 |
| 新增 LLVM 轉換 | `lib/pass/ir` 與 `include/neverd/pass/ir` | 聚焦的轉換套件；若 patch 輸出變更，另加 `NeverDPatchFullTests` |
| 新增 C API 操作 | `include/neverd/sdk/NeverDCAPI.h` 與 `lib/sdk/capi/NeverDCAPI*.cpp`；僅狀態才改 `SessionImpl.h` | SDK 與 CLI 測試；維持 `neverd_last_error` 與配置慣例 |
| 新增 CLI 命令 | `tools/neverd/NeverDCLIOptions.cpp`、`NeverDCLI.h`、`tools/neverd/cmd/NeverDCmd*.cpp` 以及 `neverd.cpp` 中的分派 | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| 變更記憶體安全分析 | `lib/safety`、`include/neverd/safety`、`include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` 與 `NeverDSafetyIntegrationTests` |
| 新增語意回歸 | `unittests/semantic` 中的聚焦檔案，並在 `unittests/semantic/CMakeLists.txt` 註冊 | 建置其測試二進位，再執行 `ctest -R` |

修改範圍應保持狹窄。不要為了求一致而改動無關的載入器、lifter 或後端。

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## 目錄佈局

- 將架構專用實作放在所屬元件的 `X86/`、`ARM/` 或 `AArch64/` 下。`X86/` 涵蓋 i386、x64 與 x87。共用分派器與介面留在元件層。
- C 呈現器把架構輔助函式放在 `render/<architecture>/`，共用介面放在 `render/HighC/` 與 `render/LLVMC/`。
- 執行、分析與脫殼程式碼使用 `arch/<target>/`。
- 格式程式碼依 ELF、COFF 與 Mach-O 分組，包含該格式擁有的編碼與展開記錄。
- 架構專用測試放在 `x86/`、`x86_64/`、`x86_32/`、`arm32/` 或 `aarch64/`。

移動檔案不會改變元件目標、匯出符號或指令語意。

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## 原始碼與物件替換

`SourcePatchCompiler` 負責編譯器身分與製品選擇。`validateSourcePatchTarget` 准入原始碼與提供的 IR，`bindSourcePatch` 驗證 IR 入口對應。`PatchObject` 負責原生節區、重定位與 FDE 範圍。`COFFSourceImage` 安裝編譯器產出的 PE 輸出。兩條路徑都透過 `publishSourcePatch` 交易發布。見[原始碼與原生物件 patch](source-patching.md)；SEH 與 C++ 展開見[Windows 例外重建](windows-exception-reconstruction.md)。

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## CPU 執行

`lib/emulation` 獨立於任何來賓作業系統執行來賓程式碼。可單獨以 `NEVERD_ENABLE_CPU_EMULATION` 建置，或以 `NEVERD_ENABLE_DRIVER_EMULATION` 加入 x64 Windows 驅動程式環境。

| 目錄 | 職責 |
|-----------|----------------|
| `core/` | 記憶體、故障、暫存器與共用執行規則 |
| `arch/` | x64 與 ARM64 狀態、指令准入與分頁表 |
| `backends/` | Unicorn、KVM（Linux）、WHP（Windows）與 HVF（macOS） |
| `abi/` | 來賓呼叫慣例 |
| `runtime/` | CPU 工作階段與工作負載預算 |
| `os/` | Windows、Linux、Android 與 Darwin 模型 |

對於已核對的契約，當 ISA 相符時 `auto` 會選擇宿主的硬體後端，否則使用 Unicorn。硬體不可用即為錯誤，且執行在產生效應後絕不會切換後端。Linux ARM64 KVM 與 Windows ARM64 WHP 仍有驗證缺口。

見[CPU 執行](cpu-execution.md)、[CPU 執行與來賓環境](emulation.md)、[來賓行程模擬](process-emulation.md)、[macOS/iOS 行程環境](darwin-emulation.md)、[macOS HVF](macos-hvf.md) 與 [Windows 驅動模擬](driver-emulation.md)。另見[遠端除錯](../remote-debugging.md)、[Android 原生模擬](../android-native-emulation.md)、[已發布 Android GKI 核心](android-gki-kernels.md)、[Linux 與 Android 核心映像檔和模組](../linux-kernel.md)、[執行階段模組](runtime-modules.md)、[脫殼](unpack.md)、[驅動程式排程](driver-scheduling.md) 與 [離線 QEMU 保存檢查](../qemu-save-snapshot.md)。

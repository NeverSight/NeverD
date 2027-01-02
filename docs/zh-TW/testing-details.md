**語言**: [English](../testing-details.md) | [简体中文](../zh-CN/testing-details.md) | [繁體中文](testing-details.md) | [日本語](../ja/testing-details.md) | [한국어](../ko/testing-details.md) | [Français](../fr/testing-details.md) | [Deutsch](../de/testing-details.md) | [Español](../es/testing-details.md) | [Italiano](../it/testing-details.md) | [Русский](../ru/testing-details.md) | [العربية](../ar/testing-details.md)

# 測試細節

本參考頁收錄[測試指南](testing.md)背後的詳細套件涵蓋、fixture 與驗證紀錄。可依測試、目標或選項搜尋。完整英文版見[英文參考頁](../testing-details.md)。

**目錄**

- [其他說明](#其他說明)
- [Cell SPU](#cell-spu)
- [Motorola 68000](#motorola-68000)
- [入口堆疊值的原始碼恢復](#入口堆疊值的原始碼恢復)
- [傳統 GS 復原檢查](#傳統-gs-復原檢查)
- [MXCSR 還原檢查](#mxcsr-還原檢查)
- [分段寫入還原檢查](#分段寫入還原檢查)
- [具體入口記憶體種子](#具體入口記憶體種子)
- [設定測試建置](#設定測試建置)
- [直譯器還原檢查](#直譯器還原檢查)
- [x64 x87 上下文所有權](#x64-x87-上下文所有權)
- [結構化 C 控制流程與呼叫檢查](#結構化-c-控制流程與呼叫檢查)
- [LLVM C 物件儲存](#llvm-c-物件儲存)
- [CPU 執行測試](#cpu-執行測試)
- [Linux 程序設定檔測試](#linux-程序設定檔測試)
- [驅動程式模擬檢查](#驅動程式模擬檢查)
- [測試配置](#測試配置)
- [fixture 如何產生](#fixture-如何產生)
- [一次性目標](#一次性目標)
- [增量 CTest 工作流程](#增量-ctest-工作流程)
- [哪些測試應隨程式碼變更？](#哪些測試應隨程式碼變更)
- [與 CI 的關係](#與-ci-的關係)
- [目前 Solana SBF 一致性與 sanitizer profile](#目前-solana-sbf-一致性與-sanitizer-profile)
- [Android 類別清單效能](#android-類別清單效能)
- [Android 程式碼參照效能](#android-程式碼參照效能)
- [行動 SDK 匯出證據](#行動-sdk-匯出證據)
- [行動端 Swift String ABI 證據](#行動端-swift-string-abi-證據)
- [模組化 MBA 簡化](#模組化-mba-簡化)
- [ARM32 與堆疊框架轉送測試矩陣](#arm32-與堆疊框架轉送測試矩陣)
- [x64 原生同步例外](#x64-原生同步例外)
- [分階段提交 RAM 效果](#分階段提交-ram-效果)
- [完整 x87 狀態](#完整-x87-狀態)
- [ARM64 CPU 效能測量](#arm64-cpu-效能測量)
- [已釋出 Android GKI 核心契約](#已釋出-android-gki-核心契約)
- [有界目錄批次屬性](#有界目錄批次屬性)
- [有界 Darwin 硬連結](#有界-darwin-硬連結)
- [原生不透明狀態檢查](#原生不透明狀態檢查)
- [原始碼與原生物件 patch](#原始碼與原生物件-patch)
- [原生 Lift 驗收](#原生-lift-驗收)
- [Darwin dylib 匯入偏移](#darwin-dylib-匯入偏移)
- [普通 Darwin 整檔案鎖覆蓋](#普通-darwin-整檔案鎖覆蓋)
- [普通 Darwin 檔案同步覆蓋](#普通-darwin-檔案同步覆蓋)
- [普通 Darwin 資料同步覆蓋](#普通-darwin-資料同步覆蓋)
- [新建普通 Darwin 完成覆蓋](#新建普通-darwin-完成覆蓋)
- [新建普通 Darwin 諮詢鎖覆蓋](#新建普通-darwin-諮詢鎖覆蓋)
- [新建普通 Darwin 屬性覆蓋](#新建普通-darwin-屬性覆蓋)
- [普通 Darwin 完整同步與屏障完成覆蓋](#普通-darwin-完整同步與屏障完成覆蓋)
- [顯式普通時間戳修改](#顯式普通時間戳修改)
- [顯式檔案系統觀測](#顯式檔案系統觀測)
- [宣告式掛載列舉](#宣告式掛載列舉)
- [Swift 純量指令補全](#swift-純量指令補全)
- [顯式普通目錄權限模式](#顯式普通目錄權限模式)
- [顯式普通目錄時間戳](#顯式普通目錄時間戳)
- [顯式普通目錄所有權](#顯式普通目錄所有權)
- [符號連結所有權迴歸測試](#符號連結所有權迴歸測試)
- [新建目錄的檔案系統快照](#新建目錄的檔案系統快照)
- [符號連結 vnode 的檔案系統快照](#符號連結-vnode-的檔案系統快照)
- [合併後的原始碼修補驗收](#合併後的原始碼修補驗收)
- [傳統對齊向量移動](#傳統對齊向量移動)
- [有限普通 RAM 讀取迴歸測試](#有限普通-ram-讀取迴歸測試)
- [原生純量查詢回歸測試](#原生純量查詢回歸測試)
- [Windows、Linux 和 macOS 桌面驗證](#windowslinux-和-macos-桌面驗證)
- [互動式修補的職責](#互動式修補的職責)
- [選定函式宣告檢查](#選定函式宣告檢查)
- [純量跳轉驗證](#純量跳轉驗證)
- [返回槽上的中性原子操作](#返回槽上的中性原子操作)
- [標準監督態讀取稽核](#標準監督態讀取稽核)
- [OR/XOR 運算式的常數覆蓋](#orxor-運算式的常數覆蓋)
- [遞增指標存取的映像儲存](#遞增指標存取的映像儲存)

## 其他說明

`PEFixedImageTest.MachineExitDiscoversBoundedCopyDestination` 檢查內部呼叫和有界字複製迴圈的指標、計數自動細化。獨立暫存器和記憶體預期涵蓋零計數、提前終止、緩衝區重疊及高位框架位址；仍拒絕完整或部分返回儲存格損壞，並檢查精確及少一單位的操作、查詢預算。
`InterpreterMachineRegionSourceTest.BoundedCopyDiscoversPointerAndCountContexts` 在 O0/O2 下透過兩種 C 輸出和 ASan/UBSan 核對完整狀態與記憶體。這些自建樣例不構成一般 ABI 恢復認證。

有界 `REP MOVS/STOS` 的機器狀態原始碼測試涵蓋使用者與核心選擇模型、四種元素寬度、正反方向、重疊記憶體及零計數的無效指標。`X86NativeStateAudit.RepTransfers*` 驗證兩種字前綴順序、精確編碼與運算元、完整狀態和逐位元組結果。額外前綴、位址覆寫、分段、REPNE 和未證明的計數仍被拒絕；此審核不授予記憶體、無故障、其他狀態保留或普通 ABI 假設。

`HighSwiftEmitter.StackScalarBindingsDoNotInventPhysicalStackWrites` 透過原始碼管線檢查 x64/ARM64 Mach-O 的整數、浮點及混合堆疊參數。`IncomingHomeSource.StackInitializationRequiresAbsenceOfAllObservers` 確保記憶體讀取、呼叫、堆疊位址逸出，以及不透明或記憶體 intrinsic 仍保留入口儲存初始化。純值路徑直接使用宣告參數，不額外產生實體 SP 寫入，並保留暫存器浮點狀態效應。macOS 行動端矩陣獨立編譯並執行還原的 Swift；產生成功本身不代表執行驗證。

`NeverDLLVMCValueTests` 在 O0/O2 及兩種 LLVM 型別保留設定下，與獨立的 Windows x64 ABI 函式編譯執行可變參數呼叫。原生 x64 以 va_arg 驗證浮點值；其他架構明確略過。

[← 文件索引](README.md)

## Cell SPU

檢查位址零的進入點、格式錯誤的區段、保留編碼和四個字的順序。確認被呼叫的函式可以讀取堆疊時，不會直接轉送保存值。確認 Fast 明確指出不支援的輸入。

檢查區域儲存位移（包括零）仍留在裝置上，而不是宿主指標（`SPUImage.LocalStoreOffsetsAreNotHostPointers`）。讀取函式標頭需要進入點堆疊位移（`SPUImage.HeaderReadNeedsTheEntryStackOffset`）；Fast 不得把它列印成宿主解除參照（`FastSPU.AHeaderReadIsNotAHostDereference`）。與進入點保存同時出現的區域儲存讀取要保留實體暫存器儲存區（`FastSPU.LocalStoreReadKeepsThePhysicalRegisterSaveArea`）。不可用的運算元必須讓被拒絕的傳遞保持原樣。

檢查呼叫端擁有的槽和回鏈保留每一個字（`SPUImage.CallerSlotsAndBackChainsKeepEveryWord`）。進入點暫存器讀取需要依體系結構順序給出已知字（`SPUInstruction.EntryRegisterNeedsKnownWordsInArchitecturalOrder`）。

被呼叫函式看到調整後的堆疊，呼叫端恢復自己的堆疊（`SPUImage.TheCalleeSeesTheAdjustedStackAndTheCallerRecoversItsOwn`）。被轉送的連結保存仍可作為資料使用（`SPUImage.AForwardedLinkSaveCanStillBeUsedAsData`）。呼叫上下文需要裝置 PC 和四個堆疊字（`SPUInstructionShape.CallContextRequiresADevicePCAndFourStackWords`）。Fast 不得隱藏被呼叫函式可以讀取的框架（`FastSPU.DoesNotHideAFrameThatCanBeReadByTheCallee`）。即使沒有記憶體存取，連結讀取也可觀察（`FastSPU.ALinkReadIsObservableEvenWithoutMemoryAccesses`）。受守衛的呼叫使用整條指令的連結（`FastSPU.AGuardedCallUsesTheLinkOfTheWholeInstruction`）。私有連結和回鏈不得變成自由變數（`FastSPU.PrivateLinkAndBackChainDoNotBecomeFreeVariables`）。

檢查事件時保留已取樣的呼叫目標（`SPUImage.TestingAnEventPreservesTheSampledCallTarget`）。作為資料使用的本地連結仍是區域儲存位移（`SPUImage.ALocalLinkUsedAsDataIsAnOffset`）。跳過事件呼叫時保留傳入的結果字（`SPUImage.SkippingAnEventCallKeepsTheIncomingResultWord`）。傳入的和準備好的字會到達讀取框架的被呼叫函式（`SPUImage.IncomingAndPreparedWordsReachAFrameReadingCallee`）。有效的中斷模式更新保留已取樣的呼叫目標（`SPUInstruction.InterruptModeChangeKeepsTheSampledCallTarget`）。

可觀察的保留暫存器保存是裝置輸入，而不是呼叫參數（`SPUImage.PreservedWordsAreDeviceInputsAndNotCallParameters`）。間接呼叫把本地 PC 和暫存器字傳給裝置（`SPUImage.IndirectCallsPassLocalPCAndRegisterWordsToTheDevice`）。迴圈回邊不會發明傳入的回呼參數（`SPUImage.LoopBackEdgeDoesNotInventAnIncomingCallbackArgument`）。回呼字需要參數槽和本地 PC（`SPUInstructionShape.CallbackWordsRequireArgumentSlotsAndALocalPC`）。

條件回呼保留更早的純量參數（`SPUImage.ConditionalCallbackKeepsTheEarlierScalarArgument`）。Fast 暫存回呼字並列印裝置本地間接呼叫（`FastSPU.IndirectCallbacksUseADevicePCAndPreparedArgumentWords`）。事件回呼轉送未改變的首選輸入（`FastSPU.EventCallbacksForwardTheUnchangedPreferredInput`）。迴圈回呼只從入口暫存器堆讀取一次第一個參數（`FastSPU.LoopCallbackReadsItsFirstArgumentFromTheEntryFileOnce`）。連續回呼只轉送純量傳回值（`FastSPU.ConsecutiveCallbacksForwardOnlyTheScalarReturn`）。回呼複製只讀取可觀察的入口通道（`FastSPU.CallbackCopyReadsOnlyObservableEntryLanes`）。

檢查捨入模式、例外旗標和信箱位元寬度。測試條件分支的兩條路徑。目標暫存器與連結暫存器重疊時，寫入連結仍須保留原目標。檢查 `iret` 是否透過裝置狀態恢復執行。

```sh
cmake --build build-release --target NeverDELFIntegerTargetTests NeverDFastDecompileTests
ctest --test-dir build-release -R '^(SPUDecoder|SPUImage|SPUInstruction|SPUInstructionShape|FastSPU)\.' --output-on-failure
```

## Motorola 68000

執行 `NeverDELFIntegerTargetTests` 和 `NeverDMedStackAlignmentTests`。更改裸映像對應時也執行 `NeverDObjectInspectorTests` 和 `NeverDSessionCAPITests`。再執行 `NeverDFastDecompileTests` 中的 `FastM68K.*`。分別以 `m68k`、`m68010`、`m68020` 解碼相同位元組，並核對系統向量、68020 記憶體位元欄、TAS、CAS 與壓縮十進位運算。

## 入口堆疊值的原始碼恢復

`NeverDSourceEntryBindingTests` 編譯並執行 x64/ARM64、PE/ELF、HighC/LLVMC 的入口堆疊參數矩陣，涵蓋完整模組、單獨呼叫者、顯式浮點位元傳遞、快取重用與重設。負向測試拒絕不完整寫入、未對齊參數、堆疊位址逃逸及未定義輸入；獨立被呼叫函式定義檢查固定參數宣告。主機執行不等於原生 Windows ARM64 驅動程式驗證。 矩陣也涵蓋 RBP、x29/x30 框架的還原；檢查儲存位元組被覆寫、SP 還原但 RBP 改變、把返回位址當參數等反例，以及 ELF 與 Windows 保留暫存器的差異。

新增矩陣以 O0/O2 和 UBSan 執行有號與無號的 1/2/4 位元組讀取，涵蓋兩條 C 路徑、完整輸出與僅選呼叫者；呼叫者只寫入實際讀取的位元組，並拒絕超出宣告寬度的讀取。

混合寬度矩陣以 O0/O2 和 UBSan 執行同槽前綴及完整讀取。原生框架反例涵蓋兩種讀取順序，並拒絕僅有窄讀取、或完整讀取屬於另一槽的證據。

已知暫存器呼叫涵蓋 x64/ARM64 PE/ELF、完整模組及僅選呼叫者的兩條 C 路徑，並保留原始間接 LowIR。負例涵蓋部分寫入、不透明副作用、暫存值重用、記憶體呼叫槽和預算耗盡。

`PEFunctionAddresses.*` 檢查 x64 PE 無堆疊框架葉函式、歸屬與指令邊界、拒絕的前綴及窄運算元、可呼叫出口、取消，以及 1/2/4/16 個工作執行緒的結果一致性。特徵測試涵蓋全部 16 種條件 rel32 編碼、正負位移、明確入口範圍和來源重定位限制。Python 補充特徵測試要求每個單位置條件區分全部原始衝突宣告，保留備選名稱與必須聯合使用的位置，並避免重複既有宣告。

`DriverKernelSEH.V2*`、`COFFExceptionParser.*V2*` 和 `DriverSEHV2Execution.*` 涵蓋規範化的 V2 表、部分恢復、畸形中繼資料和原始連結的驅動程式例外。執行 `NeverDNativeDriverTests`、`NeverDDriverEmulationTests`、`NeverDWindowsProcessTests` 和 `NeverDCOFFExceptionV2Tests`；不可用的主機後端仍顯式跳過。

`DriverMSRExecution.*` 與 `DriverMSRDeclaration.*` 在可用後端檢查明確 MSR 輸入、全寬拆分、狀態保留、重複讀取、精確指令預算、缺少/無效宣告及不授予記憶體權限。`KernelMSRRead.*` 檢查未使用宣告仍保留依賴。執行原生驅動、驅動模擬與核心快照測試；不可用的 WHP/HVF 記為略過，不算原生驗證。

NeverD 的測試回答三個不同問題：表示形狀是否符合預期、完整 pipeline 路徑能否
處理二進位 fixture，以及產生的程式碼是否維持行為。先選擇能回答本次變更問題的
最小套件；對高風險提取請求，再執行較廣的彙總測試。

`PipelineOutcome.ResolvedCalls*` 檢查暫存器分組、call／invoke 身分、堆疊位元組封裝與拆分、窄值留在各自的堆疊槽，以及缺少位元組時的拒絕。`MedCallABI.AnIndirectCallRecordsTheSlotOfEachNarrowStackValue` 檢查記錄的偏移。`MedCallABI.CallbackTableAddressDoesNotReplaceTheActualFirstArgument` 涵蓋 x64、ARM32、AArch64 的 ELF、PE、Mach-O。`LowInstructionBoundary.AArch64ImportedCopyNeedsExactLengthSourceOwnerAndAllPaths` 涵蓋三種格式，拒絕長度被改寫、可寫或越界範圍、同名本地函式、錯誤來源暫存器、替代入口及可重定位映像。主機 C 差分測試將原始 C 獨立以 O0 編譯，產生的 C 仍以 O2 編譯，避免主機最佳化器錯算迴圈遞推而污染對照。AArch64 FMA 檢查僅在 x86 主機要求 `-mfma`。

## 傳統 GS 復原檢查

`NeverDX86LegacyGSRecoveryTests` 檢查通用交換／兩次交換後置條件、完整寬度的分段記憶體位址、別名、FS／記憶體／旗標保持、與 MXCSR 共存、非法狀態及暫存槽、原子拒絕、效果保留與預算邊界。`PEFixedImageTest.RawLegacyGS*` 檢查原生編碼准入及憑據綁定。機器狀態與原生／LLVM 細化測試拒絕不支援的原始碼契約，包括未使用的宣告。`LegacyGSExecutionPolicy.RemainsUnmodeled` 維持具體執行拒絕。這些是符號與策略測試，並非原生特權指令執行。

## MXCSR 還原檢查

`InterpreterSpecialization.MXCSR*` 涵蓋任意入口狀態、精確記憶體值、保留位元、DAZ、別名、非法形式、節點投影及精確/不足預算。`PEFixedImageTest.RawMXCSR*` 檢查傳統/VEX 原生位元組與繫結遮罩的憑據。機器狀態及原生/LLVM 精化測試確保未使用的能力也不能擴大介面。

`InterpreterSpecialization.ProducerHintProvesFiniteFrameWordAtJoin` 檢查兩條入邊數值域的聯集，以及已證明不相交的寫入後仍保留已儲存框架指標。部分位元提示、上限不足和無界輸入均不得發布部分圖。

## 分段寫入還原檢查

`InterpreterSpecialization.SegmentedWrite*` 檢查獨立位元組記憶體結果、全部純量寬度、基址加法回繞、堆疊別名、覆寫的指標來源、跨節點失效及精確與不足預算。`SegmentedWritesAndReadsShareLinearMemory` 涵蓋相同及不同段基址。`PEFixedImageTest.RawSegmented*` 檢查原生位元組、有效返回槽別名拒絕及能力變更憑據。既有憑據相容性數值維持不變。建置特化、PE 固定映像、機器狀態及原生/LLVM 細化測試；原始碼與證明拒絕測試也涵蓋未使用的寫入能力。

## 具體入口記憶體種子

執行 `NeverDSymbolicTests`、`NeverDConcolicTests` 與 `NeverDConcolicIntegrationTests`。`LowIRConcolicMemory.*` 和符號層測試涵蓋兩種位元組序、別名寫入、獨立儲存空間、缺漏及非法範圍、重設與晚種子、精確/不足/零預算、epoch、模型寬度、候選重新執行及去重；既有原生架構/格式矩陣維持回歸。

## 設定測試建置

除非啟用 `BUILD_TESTING`，否則不會建置測試。完整套件通常使用 Release；Debug
保留斷言與單步能力，但刻意不最佳化，不代表解碼基準效能。

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
cmake --build build-release --parallel 4
```

完整 fixture 集合要求 `clang` 能跨目標編譯，並要求 LLVM linker（`ld.lld`
與 `lld-link`）位於 `PATH`。CMake 無條件建置許多可重定位 fixture，並在存在
對應 linker 時建置已連結 ELF/PE fixture。因主機無法編譯或連結 fixture 而略過
的測試屬於未執行覆蓋，不代表該目標通過。

複製、建置設定與 macOS 預先建置 LLVM 說明見
[CONTRIBUTING.md](CONTRIBUTING.md)。

## 直譯器還原檢查

```sh
cmake --build build-release --target NeverDInterpreterSpecializationTests \
  NeverDDevirtualizationSourceTests --parallel 4
ctest --test-dir build-release -L '^NeverD(InterpreterSpecialization|DevirtualizationSource)Tests$' \
  --output-on-failure
```

```sh
cmake --build build-release --target NeverDLowIRUndefinedIndependenceTests \
  NeverDOriginalBinaryUndefinedIndependenceTests \
  NeverDX86UndefinedEffectsTests NeverDX86CarryArithmeticFlagTests \
  NeverDX86LogicIdentityTests NeverDX86NoIndexAddressTests --parallel 4
build-release/bin/NeverDLowIRUndefinedIndependenceTests
build-release/bin/NeverDOriginalBinaryUndefinedIndependenceTests \
  --gtest_filter='OriginalBinaryUndefinedIndependence.*'
build-release/bin/NeverDX86UndefinedEffectsTests
build-release/bin/NeverDX86CarryArithmeticFlagTests
build-release/bin/NeverDX86LogicIdentityTests
build-release/bin/NeverDX86NoIndexAddressTests
```

恢復 API 測試涵蓋 v1/v2/v3 預設值、明確預算、截斷結構、各層 reserved 欄位與未來尾部相容性。CLI 測試在兩種 ABI、兩個原始碼後端下檢查欄位／查詢預算耗盡及成功恢復，拒絕非法十進位上限，並要求 `--devirtualize`。預算耗盡不得發布原始碼或部分殘餘圖。

v4 測試固定前綴大小與填充，拒絕截斷配置和未知旗標，保留舊介面/未來擴充行為，並驗證未要求報告時 C 中仍保留有號範圍。獨立 CLI 用例分別要求串接以保留關聯、要求範圍以證明無號堆疊比較；兩個 C 後端皆在 O0/O2 下執行並啟用未定義行為陷阱。關閉探索必須改變依賴探索的恢復結果。解析測試涵蓋零串接、整數極值、溢位、錯誤範圍與缺少前提。Python 檢查配置、旗標、簽章與具有所有權的失敗報告。

`NeverDByteMemoryForwardingTests` 涵蓋重疊寫入的最後寫入者、兩種位元組順序、直到 i128 的整位元組寬度、已定義值、保持關聯的 undef/poison 快照及部分覆寫。反例在未知別名、位址空間轉換、呼叫、有序存取、生命週期變更、缺少位元組、動態或無效位移、分支及迴圈處保留讀取。測試也涵蓋大量輸入的 PHI、零預算、精確預算、預算耗盡及預設拒絕快照。原始與改寫 LLVM 在 O0/O2 下對照獨立算術基準執行；既有 MBA、LLVMC 及直譯器原始碼測試保護管線相容性。

新增回歸在兩種記憶體模式和位元組順序下保留純位元運算 intrinsic，並檢查普通呼叫、operand bundle、convergent、生命週期、記憶體副作用及陷阱仍構成邊界。原始及改寫程式在 O0/O2 啟用未定義行為陷阱，對照獨立基準檢查傳回值中的數值位址及緩衝區每個位元組。

位元組活躍性回歸涵蓋不重疊讀取、部分被觀察的寫入，以及多個後續寫入組成的覆蓋。條件式位址測試涵蓋 AND/OR/XOR、32/64 位元、兩種位元組序、錯誤根、不完整遮罩、繞過檢查的合流及每個位址預算邊界。O0/O2 獨立 oracle 檢查兩個分支結果、全部十六種位址餘數及輸出緩衝區的每個位元組。

位址關係回歸涵蓋整數與指標 PHI/select、雙端序與指標寬度、穩定及變動的回邊、未定義/freeze 輸入邊、無入口錨點的環、相鄰位址/輸出預算及僅改寫位址時的分析失效。O0/O2 迴圈以逐次獨立 oracle 比較回傳值與整個緩衝區，包括不能視為常數位址的移動位址反例。

數值位址測試涵蓋單一寫入者的完整與子字轉發、不新增快照的 undef/poison、雙端序、32/64 位元表示、模運算負位移、部分重疊、不同根與 alloca 的別名、可擲出例外的呼叫、迴圈、相鄰工作量與用途預算，以及僅刪除寫入時的分析失效。O0/O2 執行將原始與改寫 IR 對照獨立基準，同時檢查傳回值及別名緩衝區的每個位元組。

`NeverDMedMutableSourceTests` 和 `NeverDLLVMCValueTests` 在 O0/O2 下執行獨立撰寫的迴圈、區塊重排、入口回邊、執行期堆疊運算、較早讀取、分支匯合、部分別名、布林真值和包含零輸入的位元計數。反例要求在發射前拒絕畸形輸入、截斷目標、歧義承載和預算耗盡。超過 SSA 限制的 CLI 案例執行 HighC 和 LLVMC。大型窄圖驗證超過原區塊數上限後的執行，儲存預算的恰好達限與超限分別測試。 連續更新和跨區塊儲存運算式鏈也會檢查產生 C 的大小與執行結果。

新增迴歸限制 LLVM 提升前的私有讀寫數量和 C 輸出大小，執行長混合運算鏈、重新排序的 SSA 區塊、重疊的客戶記憶體寫入及零回傳值的 O0/O2 檢查；關鍵案例還經過實際 LLVM 最佳化管線，並驗證模組產生遭拒後可以安全重用發射器。

複合條件回歸在 O0/O2 下執行包含非零常數相等、無符號比較、兩種運算元順序的有符號比較、擴寬布林輸入及全部布林否定組合的合取和析取。C 發射必須保留完整真值表，且不得解引用不存在的零比較運算元。整數位址儲存涵蓋對齊與未對齊的 32/64/128 位元承載；位元組儲存陣列保留明確對齊及精確的首位址與部分存取，不得產生純量對陣列賦值或不相容型別的別名存取。

`NeverDLowIRRefinementTests` 涵蓋實際恢復的殘餘圖、不同結構的有限迴圈、零次迭代、獨立動態產生者、條件見證、重疊輸入視圖、複製與溢出關聯、兩邊不可變讀取證據、強制系統旗標及返回槽保留。錯誤候選、額外寫入、不完整或無限路徑、過期證據、暫存區衝突與共享預算耗盡必須拒絕證書；既有獨立性測試仍拒絕可觀察的任意值。

`NeverDLowIRRefinementTests` 中的 `CompleteModel`、`CompletedTargetFacts`、`ConditionalImplication` 和 `PartitionedCoverage` 案例使用小輸入域的獨立窮舉判定，並檢查格式錯誤的輸入、過期快取、不完整列舉及剛好/不足預算。實際 LowIR 與二進位精化案例在固定邏輯閘數限制下檢查條件乘積及原始/恢復圖的所有終止分支，拒絕被修改的最終觀察、不相關輸入域與缺少的目標。`FiniteValues` 測試區分編碼失敗與搜尋、值數量及全域預算造成的拒絕。

同一目標中的 `LowIRLoopRefinement.*` 和 `BinaryLowIRLoopRefinement.*` 涵蓋任意 64 位元計數、巢狀字典序排名、真實原生殘餘程式碼、入口前綴範本、重疊視圖及相關溢出。負例拒絕錯誤迴圈本體、縮小入口域、不下降的排名、無號回繞、遺忘先前寫入、遺漏切點、畸形範本和共用預算耗盡。成功的有限分支不能授權不完整的歸納證明。

`LowIRLoopInference.*` 和 `BinaryLowIRLoopInference.*` 使用獨立編寫的計數器、堆疊儲存、提前返回、原生呼叫和封裝旗標案例，涵蓋窄位元算術拓寬，以及運算式不同但語意相等的旗標狀態。格式錯誤的圖、缺失或偽造的來源、不終止／回繞迴圈，以及推導或證明預算耗盡均不得產生憑證。

零前綴回歸檢查串接分組、非標準位寬及窮舉位元組對，並保留未知與非零位元。獨立編寫的框架迴圈涵蓋兩種位元組序中分別寫入低位值與高位零、窄位寬、錯誤算術與填補、恰好及不足的推斷預算，以及獨立的完整證明查詢預算。

共用入口與共用回跳區塊的迴歸涵蓋零擴展的 32 位元及完整的 64 位元計數器、非單位步長純量排名、錯誤結果、不進展與回繞路徑，以及純量和組合排名搜尋之間恰好足夠或耗盡的累計預算。`LowIRLoopInference.SharedHeaderAndLatchNeedLexicographicRanks`。 另有遞增與重設迴歸，要求不必每輪只展開一個計數器位元即可收斂，並拒絕缺乏進展和無符號回繞。 排程迴歸涵蓋迴圈攜帶的非單位步長累加器、有效非單位步長純量排名旁可能回繞的單位計數器，以及有效組合排在早期視窗之後的三個計數器。恰好足夠和少一次的排名預算檢查確定性的繼續搜尋，並防止重複候選。

同一目標中的 `LowIRLoopPlanPairing.*` 檢查暫存器重新命名、不同算術主體、雙方獨立前綴快照、述詞保留、共用框架輸入、巢狀切點覆蓋和獨立證明預算。缺少關係、錯誤寫入、無效暫存值繫結、不完整配對或中繼資料預算耗盡均不得產生憑證。

`LowIRLoopAlignment.*` 使用獨立編寫的一般與旋轉框架計數迴圈：兩個預設自關係計畫各自證明成功，首次配對失敗，另一個候選切點則證明關係成立。迴歸涵蓋多切點排列、錯誤結果與框架寫入、缺失或過期的原始記錄、明確的未定義值 witness、不遞減或回繞的計數器、格式錯誤的圖、失敗嘗試的累計查詢、恰好足夠的總預算及搜尋限額耗盡。任何拒絕結果都不得包含憑證。 新增案例涵蓋分離的重設與進展階段、移動退出判斷後需要跨族配對的等價迴圈、不重複推斷的共用快取，以及快取中繼資料合計超限。後接獨立迴圈的案例以明確的 16384 次查詢上限驗證完整週期覆蓋。空候選族與重複候選族不消耗符號查詢，切點不足必須拒絕。同時檢查恰好足夠與少一次的全域預算、錯誤結果、缺失進展、原始證據及未定義值 witness。 過濾候選族回歸涵蓋保持結果不變的算術菱形、局部匯合與僅在邊界匯合，以及能繞過可達匯合點退出或返回迴圈邊界的路徑。測試原始過濾族重複時仍嘗試候選過濾族、先成功的過濾計畫由後續完整分支嘗試重用、恰好足夠／少一次／零 `MaxCutSelectionWork`、失敗後累計的 `CutSelectionWork`，以及全域圖工作預算耗盡後不啟動符號推斷。兩種分支候選族都驗證完整週期覆蓋；菱形關係使用明確的推斷與證明查詢上限。

`LowIRLoopAlignment.DirectRanks*` 應檢查暫存器／框架載體重新命名、相容框架聯集、任一配對端衝突，以及常數秩、運算式秩和實際 8 位元組／4 位元組框架輸入的保守拒絕。計費 oracle 必須從公開自關係計畫獨立推導選用掃描、比較與中繼資料成本，再檢查恰好足夠及少一單位的限額，不得複製成功搜尋回傳的總量。重複提案應消耗嘗試次數與工作量，但不新增檢查器查詢；選用次數耗盡後仍應允許後續一般配對證明成功。錯誤結果、框架或保留狀態修改、缺失進展及過期原始證據，仍須在完整觀測與所選 witness 不變時拒絕。`InterpreterLLVMRefinement.PreservationRestoresEntryAcrossLoopCutpoints` 應透過公開搜尋自動發現原始碼關係計畫，不手工指定切點位址或秩配對，再準備新模型，由組合檢查器重新驗證原生與 LLVM 兩個前提。這些要求不代表某次測試已通過，也不授予一般 ABI 認證。

`LowIRLoopAlignment.PlanCutCap*` 檢查零、少一與恰好足夠的計畫上限、過大模板不發起符號查詢、完整循環覆蓋、畸形圖，以及兩個方向的後續篩選模板證明。獨立推斷保持相容。`LLVMModel.RejectedBodyTemplateDoesNotHideAValidGuardedHeader` 也檢查單切點對齊上限仍允許多次推斷嘗試。錯誤結果仍須拒絕憑證。

局部計數器回歸涵蓋框架和暫存器、遞增和遞減、低位／中間位／高位、非標準寬度、兩種位元組順序及三位元組框架字。測試檢查延遲發現新區間、竄改保留位元、不進展和無保護回繞、無效新增入口、恰好足夠／不足的推導預算，以及既有單切點搜尋。

前置階段回歸涵蓋兩個及三個順序迴圈重用同一倒數計數字、與原有巢狀迴圈階段組合、恰好足夠與少一次的排名／查詢預算、不進展迴圈，以及重設回前一階段。同寬但錯誤的階段常數、錯誤結果及框架寫入必須由完整檢查器拒絕且不產生憑證；缺失原始證據仍回報不支援。

`NeverDLowIRRefinementTests` 中的 `InterpreterMachineStateModel.*` 使用獨立撰寫的 LowIR 案例，檢查原始入口旗標、狀態碼與客體 RAX 的區分、全部 17 個狀態字、部分暫存器分片、封裝旗標、動態拒絕狀態的持續保留、客體堆疊框架寫入、兩個分支以及循環推斷後的全新證明。錯誤輸出、遺失狀態、記憶體變更、過期指令記錄、非法輸入和產生預算耗盡必須失敗。既有機器狀態原始碼測試也涵蓋兩條 C 路徑的 O0/O2；模型測試本身不證明編譯後的 C。

`NeverDLLVMInterpreterModelTests` 將獨立編寫的 LLVM 與完整狀態 LowIR 參考實作比較，涵蓋位寬、平行 PHI、switch、客體記憶體、獨立狀態碼、poison 檢查、內建函式值域、被拒絕的契約及四種建模預算。測試完成任意字長倒數迴圈的完整證明，並拒絕遭改寫的狀態碼。獨立 C 用例經 O1/O2 編譯後必須滿足相同觀察契約。這些測試驗證受支援的模型；自動不變量發現與編譯器正確性仍是獨立義務。 變數位移用例涵蓋全部四種位寬、經遮罩或分支限制的位移量、邊界及越界位移量、無回繞與精確旗標、嚴格 poison 拒絕，以及 O1/O2 編譯後的 C。

`LLVMGuestAlignment.*` 將載入和儲存與獨立位元組記憶體參考實作比較，涵蓋正確和錯誤的對齊域、自由高位址位元、解析後的預設對齊、部分寬度、未使用或被覆寫的存取、不可達分支及恰好/少一單位的建構預算。`InterpreterLLVMRefinement.GuestAlignmentRequiresBothFreshPremises` 透過兩次新鮮關係檢查驗證原生堆疊儲存、相符的入口同餘條件和遭改寫的原始碼效果。

`LLVMByteSwap*`、`LLVMScalarByteSwap.*` 和 `InterpreterLLVMRefinement.ByteSwapRequiresBothFreshPremises` 以獨立位元組複製及位移／遮罩參照檢查高位元組保留、跨區塊值、poison 保留、嚴格呼叫契約與獨立計數的精確／少一預算。Clang O1/O2 測試必須包含實際交換 intrinsic；小型原生位元組交換／BSWAP 測試檢查雙方的新證明，並拒絕錯誤值或遺漏高半字清零。

`NeverDLLVMScalarEquivalenceTests` 涵蓋完整迴圈域、零次迴圈、PHI 同時交換、switch、高位輸入、最後分區反例、產生 poison 的額外更新、回傳範圍、不支援的契約，以及精確、少一單位及零預算。獨立雙寬與溢位參考實作涵蓋各支援字寬的漏斗位移端點及帶溢位約束的乘法；獨立巢狀迴圈 C 於 O1/O2 檢查編譯器輸入形態。狀態模型測試也檢查漏斗位移端點。`SymExpr.ConstantWindowSharesActualWorkWithoutRelaxingQueryCeilings` 檢查累計查詢計費與不變的局部上限。

`LLVMScalarDecision.*` 涵蓋深層精確位移/擴展約束、常數分支決策、兩條迴圈回邊、保留高資料位元、末端未定義操作、不終止、已檢查函式的後續修改，以及精確/少一/局部預算。`LLVMScalarDecisionCompiled.DeepOneAndTwoBackedgeOracles` 將獨立撰寫的單回邊和雙回邊遞推與無號 C oracle 在 O0/O2 下比較，共 32,768 次呼叫。這些是純量模型檢查，不代表原生 ABI 或完整二進位還原涵蓋。

`LLVMScalarDemand.*` 在固定工作預算內證明不同的非線性迴圈函式本體，保留全部16個控制分區及自由高位輸入，拒絕最後分區的輸出或定義性失敗，並檢查精確/不足的工作預算及節點上限。`LLVMScalarDemandCompiled.*` 在 O0/O2 對照獨立無號算術 oracle，共執行262,144次呼叫。測試驗證查詢時機，不刪除來源操作或縮小輸入域。

`SymKnownBitsTests` 以全部位元組輸入對及任意精度邊界值檢查事實，涵蓋擴展恆等關係、不回繞加法、不同來源及全定義位移語意。亦檢查精確/少一預算、快取命中計費、儲存上限、獨立上下文、深度、運算元數量與不支援的位寬。`SymExprExtensionTests` 檢查常數高位元與完整位移計數。純量等價回歸在證明值域約束時保留符號資料，拒絕最後分區差異及已執行的 poison，並以精確/少一預算核驗完整證明計費。 `SymMBAExtensionTests` 在關閉取樣驗證時要求推導證據，檢查全部位元組輸入對，並保留有號、窄進位、位元反相及工作量耗盡的邊界。

`NeverDLLVMScalarLoopRecoveryTests` 涵蓋前綴與前驅攜帶值重構、零次迴圈分支、自回邊迴圈判斷前移、仿射狀態、回繞時的等式退路、額外更新的 poison、高位元資料差異及不支援的輸入契約。精確／少一累計預算檢查原子拒絕；獨立算術 oracle 在 O0/O2 執行原始與恢復 LLVM，涵蓋全部位元組控制輸入。這些測試不代表原生 ABI 恢復或預設短 C 輸出已完成。

迴圈述詞回歸涵蓋 8/16/32/64 位元 PHI、交換比較運算元與分支極性、有號/無號擴展、不同外部初值、衝突入口觀察、多回邊、隱藏符號資料反例、截斷拒絕、原始 poison/不終止及構造/證明/候選/轉換限制的原子拒絕。獨立無號 oracle 在 O0/O2 對照原始與恢復後的 LLVM，共 458,752 次呼叫並啟用未定義行為陷阱；來源函式及父模組保持不變。

退出邊界回歸涵蓋8/16/32/64位元模運算條件、遞減步長、兩種極性、零次迴圈、共享出口、僅零資料一致的錯誤相鄰邊界、步長無法到達的邊界、超限切片、poison、缺少同寬葉節點及原子預算拒絕。有效前綴初值前的40個未使用參數不得擠占有界搜尋位置。獨立無號 oracle 在 O0/O2 執行原始與恢復後的 LLVM，共458,752次呼叫並啟用未定義行為陷阱。

同一測試目標也涵蓋 `recoverLLVMScalarSource`：搜尋前準備、僅清理而無迴圈變換、全位寬未使用狀態、死碼中的溢位/精確位移/除法及 assume 義務、不支援的副作用、精確/少一累計預算與有界繼續。獨立算術 oracle 在 O0/O2 執行原始與準備後的 LLVM，涵蓋所有位元組控制值及確定性全位寬狀態。成功或拒絕都必須保持來源函式及其父模組不變。

來源準備守衛測試涵蓋帶註解的模恆等式、不同前驅中的等價運算式、不同分支值保留、原始溢位/exact 位移/截斷/擴展拒絕及精確/不足累計預算。獨立無號 oracle 在 O0/O2 對照原始與準備後的函式本體，共131,072次呼叫並啟用未定義行為陷阱。既有語義 pass 測試繼續涵蓋獨立述詞的拒絕規則。

遮罩回歸涵蓋交換運算元、零欄位、保留輸入高位元、完整資料證明失敗後的替代值、所有回邊、回繞／溢位拒絕、超過32項的批次，以及精確／少一預算下的原子拒絕。獨立 LLVM 與產生 C 的算術預期在 O0/O2 下檢查其與位寬恢復的組合。自等價回歸保留完整控制域、poison/undef 與不支援約束的拒絕、非終止、局部上限和精確／少一工作計費；修改同一函式後，舊結果不再有效。這些仍是純量 LLVM 覆蓋，不是原生 ABI 認證。

共用遮罩包含關係測試窮舉全部位元組輸入對，涵蓋非連續遮罩與最高128位元字，保留未知／高位元，並限制超出項數和位寬上限時的節點增長。帶兩條回邊的符號迴圈必須相對獨立閉式運算式證明遮罩 XOR 遞推。控制相依測試按正規化後的位移量儲存計費，並保留精確／少一預算及寬值保守退路。

位寬回歸涵蓋非零常數、不變簽章、更寬輸入和intrinsic、可觀察高位元、有號次序、新增溢位及精確／不足預算。同一純量候選在x86-64、AArch64、大端AArch64及ARM32目標三元組下測試，屬於LLVM層涵蓋範圍，不代表原生ABI認證。原始／還原LLVM與產生C分別通過O0/O2獨立算術oracle，C啟用未定義行為trap。

種子回歸涵蓋全部外部入口一致性、多回邊、隱藏高位資料、poison、平行交換、失敗批次分拆、超過 32 個攜帶變數及原子預算。純量證明測試區分已完成的未知查詢與全域工作量耗盡，並在不列舉資料位元時證明安全位移。符號測試窮舉位元組值、遮罩及計數，保留可觀察高位、來源身分與大計數語義。跨位寬位移視圖必須共用完整數值計數。這些檢查不認證原生 ABI 恢復。

新增迴圈迴歸涵蓋窄位寬末索引回繞、分離的 body/latch、兩種入口條件方向、等式運算元交換、單位步長變數換序與遞減、零次路徑的高位資料差異、新增執行的 poison 和錯誤邊界候選。精確／少一建構及證明預算和候選耗盡保持整體拒絕。原始 LLVM 與產生 C 在 O0/O2 下對照獨立算術 oracle 執行。

`NeverDLLVMCScalarLoopRecoveryTests` 檢查預設整模組與單函式輸出、回傳路徑清理後的持續恢復、函式身分和屬性、呼叫繫結、既有及新增內建函式與符號衝突、共用預算、副作用呼叫、缺少輸入定義性、中繼資料、映像投影、外部區塊位址和外來函式選擇。獨立算術與旋轉 oracle 在 O0/O2 下執行產生的 C，並啟用未定義行為陷阱；算術也與獨立編譯的原始 LLVM 對照，涵蓋所有位元組控制輸入、邊界字值及確定性的完整位寬資料。

`SymSimplifyPredicates.*` 也對照獨立階段與完整 pass 的策略、回報工作量、恰好與少一單位預算、停用階段及帶混淆標記的函式。純量原始碼回歸涵蓋 8/32/64 位元算術編碼迴圈終止條件、有號溢位拒絕，以及跨輪次與函式共用的建構限制。發布失敗時保留原 IR；產生的 C 在 O0/O2 下與獨立編譯的原始 LLVM 及算術 oracle 對照執行。

`SymKnownBits.*` 以窮舉位元組配對算術檢查無損遮罩與有號位移往返，涵蓋負值、不同來源、捨棄的未知位元、不符的因子或位移量及寬位移過移。直到 128 位元的檢查保留精確與少一單位的查詢預算，且不新增 DAG 節點。純量決策測試加入不同回邊的正負數更新、來源修改後舊事實及溢位拒絕、保持符號化的高資料位元，以及對獨立無號 oracle 的 16,384 次 O0/O2 呼叫。

`SymKnownBits.*` 也窮舉位元組配對檢查倍數排序與跨位寬乘積，拒絕回繞、錯誤係數或因子重複次數，以及將窄位寬溢位移至更寬的字。直到 128 位元的查詢保留精確與少一單位工作預算，且不新增 DAG 節點。純量測試不列舉資料位元即可證明重複加法及乘法，保留所有迴圈溢位義務，並對獨立 oracle 執行 16,384 次 O0/O2 呼叫。

`LLVMScalarAssume*` 檢查完整迴圈域、最後分區失敗、不可達與已到達的假條件、全部位元組輸入上的累積定義性、精確/少一預算、IR 修改及不支援的呼叫契約。四個目標 triple 驗證共享建模；8,192 次 O0/O2 呼叫對照獨立無號 oracle。狀態模型測試另行檢查相同義務及運算元 bundle 拒絕。

`LLVMScalarProjection.*` 涵蓋巢狀欄位、位元視窗、未使用參數保留、多個回傳、回邊、未選取運算的溢位/位移/assume 義務、最後分區失敗、不終止、未知契約、輸入修改及精確/少一預算。四種目標三元組驗證共用語意。`LLVMScalarProjectionCompiled.*` 透過 LLVM 陣列橋接原始聚合，與投影視窗及獨立無號算術在 O0/O2 下對照。`SymExpr.RightShift*` 窮舉位元組對，檢查符號延伸、進位、保留高位元、完整計數與有界探索。

`LLVMScalarInputs.*` 檢查有序混合位寬映射、零參數與無名介面、死算術及 assume 的輸入需求、輸出突變、未知契約、包裝拒絕，以及精確/不足的累計預算。證明測試恢復完整原始簽名，不固定省略輸入。`LLVMScalarInputsCompiled.*` 在 O0/O2 執行原始及精簡循環介面，對照獨立無號 oracle，並改變所有省略參數。

`NeverDLLVMScalarStateProjectionTests` 涵蓋重疊與非對齊視窗、8/16/32/64 位元單元、迴圈、入口遮罩、來源修改、狀態範圍、保留 poison、外部記憶體拒絕及精確/少一預算。原記憶體函式與 LLVM 聚合橋在 O0/O2 下對獨立位元組/算術 oracle 執行 172,032 次比較；純量證明另行檢查。`SymKnownBits.*` 窮舉位元組對並檢查 128 位元、不同因子、放寬遮罩、回繞加總及預算邊界。`LLVMCIntrinsicSemantics.AssumeEvaluatesItsConditionAndRefusesBundles` 驗證 O0/O2 條件單次求值與 bundle 拒絕。

迴圈中繼資料回歸測試在全部控制分區及精確/少一預算下，比較計數迴圈與獨立公式。過大或為零的剝離歷史計數不能掩蓋錯誤結果、不終止或 poison。透過 API 建立的畸形中繼資料單獨驗證匯入器的拒絕行為，避免與 LLVM 組合語言解析混淆；機器狀態測試保留狀態副作用及輸入限制。

初始化契約回歸涵蓋部分及分離的位元組範圍、固定別名、兩個分支、每個返回點、迴圈首輪讀取與迴圈內先寫後讀。先讀後寫、漏寫、客體寫入、未知別名、特殊記憶體存取、物件外範圍，以及輸入／工作預算耗盡，都必須失敗。獨立的僅輸出狀態字 C 案例在 O1/O2 編譯後保留精確 LLVM 屬性，並通過全新的原生到 LLVM 組合證明。

受條件保護的倒數測試涵蓋拒絕本體模板後的重試、任意字長輸入的完整迴圈頭證明、切點與查詢預算的累計計費，以及真實入口契約違規時立即拒絕。

`NeverDInterpreterLLVMRefinementTests` 檢查全新的原生到 LLVM 組合證明、精確文字／函式綁定、獨立預算、完整觀察項及刻意擴大的原始碼域。修改位元組、殘餘程式、結果、旗標、狀態碼、框架寫入、poison 或錯誤／過期迴圈方案，都必須拒絕組合憑據。任意字長倒數要求兩段歸納前提；獨立 C 案例在 O1/O2 編譯後驗證實際序列化 LLVM 輸入。狀態模型回歸拒絕隱藏入口回邊，對入口集合計費且不複製附屬來源資訊。

`InterpreterLLVMRefinement.Preservation*` 涵蓋局部／重疊範圍、非法請求、獨立計算的準備開銷、兩端相同的最終破壞、跨迴圈的入口保存／還原、新鮮不透明狀態證據及後期拒絕。`NeverDPEFixedImageTests` 也是 API 使用端，需要重新建置。未提供請求時的結果、計數與摘要另行對照基準。

`InterpreterLLVMRefinement.Collection*` 檢查有限與歸納證明所需的保留／延遲策略、可達壞分支、後期原始碼拒絕、入口保存及全部四種原生策略身分。編譯組合層遺漏傳遞的故障，確認每項必要選項確實到達原生檢查器。

```sh
cmake --build build-release --target NeverDLLVMCScalarLoopRecoveryTests --parallel 4
build-release/bin/NeverDLLVMCScalarLoopRecoveryTests
cmake --build build-release --target NeverDLLVMScalarLoopRecoveryTests --parallel 4
build-release/bin/NeverDLLVMScalarLoopRecoveryTests
cmake --build build-release --target NeverDLLVMScalarEquivalenceTests --parallel 4
build-release/bin/NeverDLLVMScalarEquivalenceTests
cmake --build build-release --target NeverDLLVMScalarResultProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarResultProjectionTests
cmake --build build-release --target NeverDLLVMScalarStateProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarStateProjectionTests
cmake --build build-release --target NeverDLLVMScalarInputProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarInputProjectionTests
cmake --build build-release --target NeverDLLVMInterpreterModelTests --parallel 4
build-release/bin/NeverDLLVMInterpreterModelTests
cmake --build build-release --target NeverDInterpreterLLVMRefinementTests --parallel 4
build-release/bin/NeverDInterpreterLLVMRefinementTests
```

兩層和三層迴圈的快取相等退出測試涵蓋運算元相關性、變動邊界、計數器重設及損壞的複製。

比較快取回歸涵蓋相等與不等、帶守衛和常數摺疊的初始化、擴寬後才出現的欄位，以及位元組、雙字與四字快取中的第 7/31/63 位元。保留受檢查位元而只改變相鄰位元，也必須由完整狀態比較拒絕。零步長、移動邊界、計數器重設與共用預算耗盡必須拒絕。

泛化前綴回歸涵蓋匯合入口、首個零次迭代見證、隱藏暫存器／堆疊框架差異、非標準布林述詞、原生陷阱約束、相關聯的堆疊保存，以及錯誤或預算耗盡的計畫。獨立兩層／三層等值退出計數器與原生位元組檢查無號輸入界限、零值／最大值輸入域、非單位步長和錯誤原始指令。推導及最終證明均必須拒絕不完整結果。

獨立編寫的分支迴圈迴歸涵蓋兩種分支方向、錯誤迴圈本體、不終止的相鄰分支，以及共用搜尋／證明預算耗盡。 `LowIRLoopInference.AlternativeLoopsReachBothPrefixesWithinSharedBudgets`.

巢狀推導回歸涵蓋兩層與三層迴圈、遞增與遞減計數器、自動階段常數及實際原生迴圈本體切點。不可達或互斥的前綴域、錯誤本體、不終止或回繞轉換，以及共用搜尋／證明預算耗盡均必須拒絕。前綴證據不能取代完整區段涵蓋。

```sh
cmake --build build-release --target NeverDLowIRRefinementTests --parallel 4
build-release/bin/NeverDLowIRRefinementTests
```

`NeverDLowIRUndefinedIndependenceTests` 檢查完整無環 LowIR 圖的兩次執行獨立性。兩側共用一般入口輸入；每次新產生的架構未定義值在複製、重疊寫入、溢出儲存與重新載入中保持來源關聯。控制述詞先於路徑假設接受檢查。憑證要求 `Complete` 效果中繼資料，並精確綁定每條指令的完整邊界與操作摘要。缺少證據、可達迴圈、呼叫、未知別名或預算耗盡都會拒絕憑證。結論受明確觀察項與無故障堆疊框架契約限制，並非原生程式碼到 C 的完整等價證明。

`FreshChoiceProjection.*` 歸屬 `NeverDInterpreterSpecializationTests`。獨立符號上下文與原有替換演算法比較精確節點順序，位元組輸入 oracle 檢查投影值及保留的選擇。迴歸涵蓋上下文和 leaf 准入、零容量及精確容量、回退，以及共用增量鏈的總遍歷工作量，不採用計時門檻。

以下行為採用預設的嚴格審計契約。`NeverDOriginalBinaryUndefinedIndependenceTests` 使用獨立撰寫、固定映射的 x64 位元組，驗證實體原生 CALL/RET、改寫的返回目標、有限間接目標全集和不可變載入。同一測試目標也檢查直接分支完整收集、精確位元組／效果／映射／讀取見證綁定、外層返回時入口 RSP 及返回位址槽保持，以及堆疊框架與映像分離前提的可滿足性。缺失或重疊指令、不符合精確陷阱和明確環境投影規則的未審計分支、不終止或超出預算的迴圈、不完整目標列舉、執行設定／契約不符和預算耗盡均須拒絕，且不產生憑證或殘餘程式碼。成功要求每條可行原生路徑完整結束。此選用閘門不認證迴圈不變量、例外分派、啟用 CET 的執行或原生程式碼到 C 的等價性；一般恢復仍獨立可用。該目標也檢查嚴格提升的 `INT3`/`UD2` 終止邊界及其完整位元組、操作摘要綁定。未定義輸出附屬中繼資料的 `Missing` 必須保持不變；僅經符號執行證明不可達的陷阱可進入憑證，任意可行陷阱路徑都須傳回 `ContractViolation`，且無憑證、無殘餘程式碼。不建模陷阱後的循序執行或例外恢復，不使用 `codeFollowsTrap`，靜態 LowIR API 的支援範圍保持不變。

實體返回回歸涵蓋直接及間接呼叫跳過無效行內位元組、可達的錯誤返回位置、完整目標列舉及恰好和不足的預算。完整狀態關係拒絕被改動的結果；獨立 C 經 O1/O2 編譯後也必須保留完整框架寫入，返回值相同不能掩蓋返回槽位元組變化。

顯式原生交疊測試涵蓋真實 x64 跳入立即數的分支、兩個可行分支的結果，以及位於先前指令內部的間接返回入口。合成提供器測試涵蓋兩種收集順序的包含式交疊、未執行直接分支上的衝突位元組、兩種順序的程式碼／讀取一致性及候選讀取。精確和不足的位元組預算按間接轉移累計計入重複交疊位元組。分支結果改變、靜態或循環介面使用及證據矛盾均必須拒絕憑證；啟用選項或改變額度會改變摘要。

拒絕邊界的明確啟用測試涵蓋不可達的 RCL、LOCK 記憶體 XADD 和 REP MOVS、符號路徑矛盾、任意值控制的分支，以及入口、間接跳躍、CALL 和 RET 抵達時的精確拒絕。測試也檢查可達後綴的獨立入口、候選與原生位址重合、格式錯誤或不完整的證據、資源耗盡、靜態/迴圈介面拒絕，以及精化證明的三層摘要繫結。修改不可達指令，或在無保留邊界時切換選項，都會改變證書摘要。這些測試驗證宣告的有限證明範圍，不證明未審計指令的語義。

封裝旗標測試涵蓋全部純量入口旗標組合、特權遮罩、兩次執行的 TF/AC 條件、不同未定義產生點、相關副本、原生呼叫、兄弟路徑狀態、強制最終系統狀態觀察、畸形證據及資源計費。有限迴圈必須結束每條可行輸入路徑；安全分支不能掩蓋無限或截斷路徑。RDSSPD/RDSSPQ 檢查涵蓋 16 個通用暫存器和兩種寬度、高位元保持、保留 `Missing` 證據及偽造投影拒絕。機器狀態測試在兩個 C 後端的 O0/O2 下啟用未定義行為陷阱，與獨立使用者模式旗標預言機比較，並檢查環境失敗狀態不會被後續操作清除。 INCSSPD/INCSSPQ 測試涵蓋兩種寬度和全部通用暫存器、不可達邊界保留、安全兄弟路徑完成後的可行陷阱、零運算元及偽造陷阱證據。

`NeverDX86DecodeDetailTests` 涵蓋三種解碼入口、兩種 x64 位址寬度、有號位移邊界、必要前綴、真正的 i386 disp16、moffs、截斷輸入及無詳細資訊的重複使用。只有精確的重定位欄位可繫結，錯誤寬度、偏移或數值均不能繫結。原生獨立性及關係證明測試也保留完整框架寫入，拒絕可觀察的任意旗標及被修改的移位候選。

`NeverDLowUndefinedDigestTests` 檢查獨立 SHA-256 向量、每個已儲存欄位、有號序號位元、順序、排除填補位元組及輸入不變性，涵蓋內嵌緩衝增長、199/200 操作邊界與更長增量範圍。`LowIRRefinement.StaleUnusedInputRefusesAcrossDigestStorageBoundaries` 在兩條路徑檢查真實過期證據的拒絕與重新繫結。保留 `NeverDLiftTests` 的 `InputDigest.*` 覆蓋；修改獨立實作時重新編譯受影響呼叫端。記錄實際 sanitizer、可攜路徑及主機覆蓋；摘要微基準無法單獨證明原生等價。

```bash
cmake --build build-release --target NeverDLowUndefinedDigestTests --parallel 4
build-release/bin/NeverDLowUndefinedDigestTests
```

`NeverDX86UndefinedEffectsTests` 檢查未定義位元中繼資料、已定義／保留旗標及過期憑證拒絕。`NeverDX86CarryArithmeticFlagTests` 以算術參考實作檢查暫存器和記憶體形式 ADC/SBB 的輔助進位。`NeverDX86LogicIdentityTests` 檢查相同運算元的 AND 在 64 位元模式下寫入 32 位元目的暫存器時，仍清零其所屬 64 位元暫存器的位元 63:32，同時保留窄位寬寫入未涵蓋的位元。

`X86RotateUndefinedEffects.*` 以純量算術基準涵蓋全部原始計數、運算元寬度、CL 重疊、高位元組別名及記憶體目的運算元。`X86BitTestUndefinedEffects.*` 涵蓋暫存器/立即數索引、來源與目的重疊、擴充暫存器、已定義旗標及暫存器高位寫入。中繼資料反例拒絕遭修改的運算元、編碼及不支援的形式。原生證明區分同一任意位的關聯讀取與不同任意位，檢查恰好及不足的產生者預算，並拒絕可觀察的未定義溢位。完整狀態細化檢查接受選定見證，拒絕零位見證或遭竄改的候選。

`X86XaddAudit.*` 透過無號算術基準檢查全部 65,536 對位元組輸入、較寬位元寬度的旗標邊界、暫存器/高位元組重疊、兩次寫回、REX 位元組寬度限制及完整暫存器保留。原生檢查要求不產生新的任意位元，同時保留先前的相依性；兩種見證皆接受未修改的 XADD，竄改總和、交換來源值或已定義旗標則遭拒。`/6` 別名使用完整移位計數矩陣，並透過修改群組編號/解碼 ID 的反例拒絕語義錯配。 記憶體測試也窮舉位元組輸入對，涵蓋位址覆寫前綴、擴充、IP 相對及 i386 16 位元定址、有號位移、相鄰位元組及過期解碼細節的拒絕。完整框架原生檢查保留先前任意值相依性及精確／不足預算檢查；竄改儲存位址會違反返回槽契約。

`X86DoubleShiftUndefinedEffects.*` 以獨立逐位元轉移基準檢查 16/32/64 位元運算的全部原始位元組計數，涵蓋來源／目的／CL 重疊及精確生成守衛。原生檢查先捨棄 RAX 再隔離旗標，區分計數 16 與 17，保留先前相依性並執行精確／不足預算檢查。完整狀態關係拒絕被修改的有定義部分及全零位元見證；低字未定義不允許清除有定義的高位元。畸形形式不發布部分證據。

`*Deferred*` 案例涵蓋不可達跳轉側與落空側、缺失或畸形程式碼、符號矛盾守衛、任意控制、選值見證及完整狀態變異。合成提供者驗證不會擷取不可達後繼，而可達的畸形中繼資料仍被拒絕。精確／不足指令、操作、造訪及查詢預算、可達壞分支和無限迴圈均不能認證前綴。策略改變會改變憑證摘要，靜態與迴圈 API 拒絕此選項。

`NeverDPEFixedImageTests` 使用獨立建構的 PE 檔案，檢查含重定位的指令與不可變資料、匯入寫入範圍、畸形標頭／表格、別名及來源資訊竄改。原生到 LowIR 與精確 LLVM 證明接受相符候選，拒絕結果、狀態或原始位元組遭修改的候選。準備預算耗盡維持獨立分類，允許明確提高限額後重試；一般載入也接受含 40000 筆有效重定位記錄、超過預設分析預算的檔案。

`FrameOffsets.*`、`NativeStackSpecialization.*` 與 `OriginalBinaryUndefinedIndependence.*` 檢查 2/4/8/16/32 位元組對齊的全部餘數、自由高位、跨呼叫儲存、倒數迴圈、別名破壞、錯誤分派、無關大遮罩、必要分區升級及恰好／少一次預算。獨立原生控制檢查帶分支約束的對齊、內部無符號返回清理、錯誤清理量與帶前綴返回。這些測試不表示分區迴圈已具備自動原生至 LLVM 的完整證明。

原生框架快取回歸涵蓋以一次載入的查詢預算執行 64 次重複對齊載入、查詢預算少一、位址越界，以及一條路徑返回後另一謂詞下的相同位址。仍執行完整狀態竄改和快取鍵/容量測試。

重複可行性回歸保留全部 130 條原始指令，同時使用與兩條直線指令相同的查詢預算；查詢或指令預算少一仍拒絕，分支及入口域變更後的可達陷阱、求解閘預算耗盡和候選狀態被修改仍拒絕。

框架偏移回歸涵蓋 558 個切片寬度／對齊／餘數／偏移組合，在不足以展開整個根相減的閘預算下證明；並檢查來源或偏移不匹配的切片、未約束的稀疏遮罩、模運算進位與回繞、巢狀遮罩及節點／查詢耗盡。原生測試驗證部分對齊指標的精確儲存，拒絕缺失對齊和框架外存取，並在完整狀態精化中拒絕被修改的儲存值。

入口同餘證明測試涵蓋對齊1/2/4/16的全部餘數、兩個不同根暫存器、自由高位元、非法定義域、矛盾入口常數、不回繞範圍、排除區間空隙、保存義務和精確/少一查詢預算。迴圈歸納模板保留原入口根條件。重新執行的原生獨立性/關係證明與原生至LLVM檢查拒絕不匹配的定義域及改變的狀態碼，憑證摘要繫結兩側定義域。案例獨立撰寫，不從ABI或單次執行推斷對齊條件。 另將獨立撰寫的帶入口檢查C函式原樣編譯為O1/O2，在兩個餘數下證明與實際原生指令序列一致；同一編譯產物在不同餘數下必須拒絕。

暫存器分區回歸涵蓋大小端、高位框架根、覆寫與重疊欄位、後續邊、擴大的前驅、原生 CALL/RET，以及剛好足夠或少一步的預算。兩種 C 路徑在 O0/O2 執行全部四種記憶體情況。原生細化檢查分別綁定兩個選擇器值，並非無約束輸入證明。獨立 LLVM 案例驗證：將假分支移至共享匯合點之前，不可使它在真分支後繼續執行，並檢查 PHI 複製與儲存。

入口對齊回歸涵蓋更細分區、全部允許餘數、不同高位根位址、最後案例失敗，以及精確與少一預算。兩個 C 後端均在 O0/O2 下以不可存取的被拒客體位址及無效旗標驗證：狀態 2 必須保留全部狀態位元組。模型細化檢查相同拒絕語義；C/Python 測試涵蓋 v5 配置、所有權及舊版與未來尾部。原生證明控制明確拒絕未綁定的對齊域。

`StringTransfer.*` 與重複搬移迴歸檢查重疊、零次數、暫存變數隔離、容量／預算限制及指標失效。`MachineStringSourceTests.cpp` 針對四種寬度與兩個方向，將原生執行及兩條 C 路徑的 O0/O2 結果與獨立的全部暫存器、旗標及堆疊參考結果比較。

`ControlDiscovery.*` 與 `NativeStackSpecialization.*` 涵蓋根位址低位元條件、高位元和完整根相依、不完整遍歷、恰好足夠及不足的遍歷預算，以及有限不可變位址證據的保留。

未解析目標的守衛測試涵蓋不可達的非法階段、入口或回邊之後確實可達的未知目標、精確細化次數上限，以及相鄰的成功與耗盡探索預算。拒絕時不得發布殘餘程式碼、來源記錄或讀取見證。完整恢復之後的可選探索開銷不是必要預算的下界。

依需求投影框架關係的迴歸涵蓋自動及既有暫存器載體、高位根位址與模回繞、只約束低位元組的條件、兄弟邊事實衝突或缺失、相鄰查詢預算結果及求解器 unknown。窄位需求不能把部分指標證明當作全寬證明；拒絕恢復時不發布殘留程式碼或見證。

有限子欄位回歸涵蓋高半部與低半部選擇值、可觀察的任意負載、暫存器與框架槽、兩種位元組順序、窄載體、後續取值域擴大、不相交遮罩及缺失事實。缺失的可達目標、無界選擇值、共用查詢預算耗盡及求解器 unknown 均不得發布殘餘程式碼或證明憑據。 測試也涵蓋整字需求下的自動探索、未使用的手動提示、根衍生酬載和前段常數視窗。

公開工作預算測試涵蓋預設值和 32 位元最大值、求值與相依性探索各自耗盡、兩種原始碼 ABI 和 C 後端，以及無效 CLI 參數。C/Python 配置檢查涵蓋 v7、繼承欄位驗證和 v1–v6 對未來尾部的忽略。預算拒絕時不得發布原始碼和復原見證；節點求值計數達到最大值時不得回繞。

可選的重複目的地切鏈測試在同一固定操作預算下比較一般迴圈與巢狀迴圈，執行殘餘迴圈，區分解碼模式，並確認零鏈長行為不變。關聯反例必須在預設策略下成功、啟用選項後拒絕發布。重複原生呼叫／返回槽、相依重播及後到前驅以兩種設定執行。公開旗標測試涵蓋兩種原始碼 ABI／後端、預設與未知旗標、舊 API 忽略擴充及報告布林值。

`NativeStackSpecialization.NarrowAddressDemandRetainsCompletePointer` 檢查條件約束下暫存器和框架槽指標的合流、兩種位元組順序、模回繞及高根位址、堆疊還原和 120 個框架位元組。配套反例拒絕損壞的指標，並檢查查詢、操作、求值和細化預算恰好足夠或少一次的情況，以及相依發現和上下文耗盡。

有限值觀察者測試涵蓋提前拒絕、常數、空投影及最後一次 UNSAT 查詢。不可變讀取回歸確保遇到反例後保留執行期載入，對不同讀取範圍重新驗證快取位址域，並在憑證畸形時拒絕發布任何部分證據。

仿射控制測試涵蓋八次求解預算下的低位元條件、兩種位元組順序中的暫存器與框架槽載體、模數回繞、框架位元組觀測及堆疊還原。非字面常數形式的矛盾條件必須剪除不支援的分支；低 32 位元相同而高位元不同的兩個根值必須保留各自的間接跳躍目標。

`FiniteQueryCache.*` 檢查恰好足夠與少一個儲存單位的邊界、命中更新使用順序、一次淘汰多個不同大小記錄、反覆淘汰和變數重新命名後的查詢。重複存入、未命中、格式錯誤的結果及過大候選均不改變使用順序。快取項目淘汰後，已傳回的證明副本仍然有效。

`ControlStateRecovery.*Marginal*` 涵蓋目標與業務欄位的獨立值域乘積超過聯合上限、殘餘程式的具體輸出、聯合關係放寬後由較晚前驅引入新目標、缺少可達目標，以及超限或列舉不完整時捨棄整個值域。這些原創案例驗證值域變更會重新排程分析，且失敗不會發布部分圖。 框架槽位變體驗證聯合關係放寬後，兩種位元組順序下的別名失效處理。

`InterpreterTransferChain.*` 檢查相關值、唯一及動態分支、延遲前驅、框架邊界、別名拒絕與預算。新增原生 CALL/RET 測試檢查重複指令、返回槽位元組及堆疊恢復。生產者重播及原生到 LLVM 控制涵蓋契約不符、憑據變更、錯誤結果與缺少的堆疊寫入。

`NeverDX86NoIndexAddressTests` 檢查 32／64 位元位址寬度下無索引的 x86 SIB 定址：忽略縮放位元、目的暫存器寬度、載入／儲存、完整未定義輸出中繼資料、區段偏移與位址來源。測試拒絕將虛擬暫存器用作基底或寬度錯誤的索引，並保留 REX.X 選取的真實 R12 索引。EVEX 廣播及遮罩移動測試也涵蓋這些形式、非作用中記憶體存取抑制與不一致的 SIB 中繼資料。

移位回歸涵蓋所有八位元原始次數、零次移位旗標組合、兩種 x86 模式、全部純量位寬、CL 與目的地重疊、AH/CH/DH/BH、擴充暫存器及記憶體。以位元組建模的符號執行對照逐位算術模型，檢查已定義結果與守衛條件。關係測試檢查複製與新生旗標、暫存溢出保存、迴圈重訪、未定義值衍生次數、分支拒絕、畸形編碼及摘要和預算失敗。有限不可變讀取涵蓋 1/2/4/8 位元組、輸入相關選擇、路徑內單位址集合、完整讀取見證與上限綁定，並拒絕相依、缺失、可寫、無檔案支援、重定位或無界候選。

核心測試檢查上下文拆分、固定點匯合、動態迴圈、重疊暫存器、別名失效、有限目標派發，以及拒絕時不提供部分替代程式碼。原始碼測試組譯原創的暫存器式、堆疊式與有限位址 x64 機器，還原兩條 C 輸出路徑，在 O0/O2 下啟用未定義行為陷阱編譯，並與獨立的無號算術和記憶體參考實作對照執行。有限位址 fixture 涵蓋輸入選擇的記錄與相關游標／key 控制欄位；原生檢查涵蓋 SysV 和 Win64 呼叫慣例。測試也涵蓋公開 CLI、還原預算及不支援輸入的報告。需要支援跨目標編譯的 Clang 與 LLD；原始 ELF 的執行另需 x64 Linux 主機。缺少工具或主機不符屬於略過的涵蓋範圍，不代表通過。

`ControlStateRecovery.LongTransparentLoop*` 涵蓋獨立撰寫的 20 階段迴圈、動態算術參考實作、未知 selector 拒絕及預算耗盡。`LongTransparentPhasesKeepExactBitDemands` 檢查 selector 同位元組內的無關位元仍是可觀察的執行期資料，不會成為控制需求。`ProducerClosureChargesWorkBeforeAnotherRestart` 檢查反向探索及重播在新圖啟動前消耗共用預算，且不發布部分結果。

`X86ShiftCarry.*` 以連續單位元位移驗證窄位寬算術右移的進位、遮罩後的計數，以及 APX 目的暫存器和旗標抑制行為。
`NarrowArithmeticShiftCarrySurvivesBothSourceBackends` 在 O0/O2 下啟用未定義行為陷阱，執行兩條恢復 C 路徑，涵蓋全部位元組值和原始計數。
`NeverDLLVMCIntrinsicSemanticTests` 也在 O0/O2 下執行 i1/8/16/32/64/128 的有號與無號整數 min/max，檢查賦值與內嵌結果、運算元產生順序及單次求值。不支援的純量位寬和格式錯誤的運算元必須明確失敗。

## x64 x87 上下文所有權

`NeverDX86X87ConvertStateTests` 在預設/NoOpt 與 C O0/O2 路線比較原始指令及原生 LLVM、HighC、LLVMC 輸出，檢查轉換、八種算術形式、旗標、MMX/EMMS、滿/空堆疊、呼叫、包裝函式、入口迴圈與獨立入口。其測試夾具透過 `BinaryImage::X87ContextOverride` 在所有主機上固定使用自有上下文；整數載入、符號與 x87 FPU 測試集亦涵蓋 System V 的具型別投影。四種 FLDENV/FRSTOR 格式涵蓋待處理例外、標籤與保留載荷；適用情況涵蓋四種 RC、三種有效 PC 及 64 種例外遮罩。Low/Med/High 契約拒絕非法形狀、偽造控制代碼與截斷選擇器。窄回傳保留呼叫副作用，並拒絕實際需要的未知位元。原生對照需要 x64 與 Clang；不宣稱涵蓋全部指令、平台、CPU、故障優先順序或具型別的浮點匯入 ABI。

## 結構化 C 控制流程與呼叫檢查

`HighControlFlowSemantics.*` 檢查移動迴圈出口或尾部時是否保留其他跳躍仍引用的標籤。測試涵蓋直接進入迴圈頭部、尾部出口及替換後的 break，並以獨立回傳值預期執行 O0/O2 編譯的產生 C。

`HighCPointerAddresses.Required*` / `UnknownConditionsFailOnlyWhenRead` 檢查推斷出的必要暫存器引數是否保留末尾未知欄位。讀取未知的必要引數或條件必須明確觸發陷阱；省略、空指標和巢狀運算元不能被悄悄替換為零。已知值和已證明不被讀取的多餘運算元仍可執行。陷阱是診斷邊界，不是還原行為等價的證明。

## LLVM C 物件儲存

`NeverDLLVMCAllocaTests` 將原 LLVM 與輸出 C 在 O0/O2 下編譯執行並啟用未定義行為陷阱，觀察完整動態範圍、含填補的元素步長、16/32/64 位元組對齊、同時與迴圈配置的獨立性，以及數量產生呼叫只求值一次。一般及保留型別的 C 路徑都保留儲存；未支援或溢位的配置形狀與明確堆疊儲存/還原在死碼刪除前拒絕。這些測試驗證 C 配置行為，不證明原堆疊位址或例外框架身分。

同一測試目標也比較靜態純量、指標、陣列和緊密記錄最高 128 位元組的對齊、全域對齊、零填補字串的完整儲存，以及初始化器、傳回、呼叫、選擇和指標轉整數中的純量全域位址身分；依適用範圍涵蓋一般/保留型別及整個模組/單一函式輸出。

## CPU 執行測試

`NeverDIntegerABITests` 為 Windows x64、Linux x64 與 Linux ARM64 建置原始 Clang fixture，透過真實十參數函式檢查暫存器／堆疊參數及呼叫框架。Unicorn/KVM/WHP 矩陣會明確略過不可用的主機／ISA 組合；skip 不代表通過。`NeverDExecutionBudgetTests` 不依賴計時 sleep，檢查共用續接預算、預約失敗與絕對 deadline。

`NeverDCPUEmulationTests` 涵蓋 ARM64 指令、控制流程、載入、CPU 內容、別名、快取失效與有界迴圈；軟體設定也會執行 FP/SIMD 與 TLS。`NeverDUserExecutionTests` 檢查 CPL3/EL0 頁面權限、別名、保護錯誤、內容及位址空間切換。`NeverDServiceRequestTests` 驗證 SYSCALL/SVC 在進入傳輸前攔截、保留狀態並恰好消耗一次要求；這是交接協定，不代表完整 OS 服務實作。`NeverDExecutionConfigurationTests` 驗證共用設定解析、區分建置支援與即時探測，並在變更前拒絕不支援要求。公開 SDK/CLI 測試不需 Windows 模型。`NeverDThreadPointerTests` 檢查 FS 基底、`TPIDR_EL0`、內容還原與權限。`NeverDKvmCancellationTests` 使用不會結束的 x64 客體驗證進行中的 KVM 中斷、恢復及呼叫端 signal 狀態不變；沒有 KVM 時明確略過。

```bash
cmake --build build-cpu --target NeverDKvmRunTests NeverDKvmCancellationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDKvm(Run|Cancellation)Tests$' --output-on-failure
```

```bash
cmake --build build-cpu --target NeverDIntegerABITests NeverDExecutionBudgetTests NeverDCPUEmulationTests NeverDUserExecutionTests NeverDServiceRequestTests NeverDExecutionConfigurationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(IntegerABI|ExecutionBudget|CPUEmulation|UserExecution|ServiceRequest|ExecutionConfiguration)Tests$' --output-on-failure
```

缺少 ARM64 硬體或 hypervisor 表示原生覆蓋被略過，不是通過。Unicorn 與交叉編譯不能證明原生 KVM/WHP 執行。

`NeverDParallelExecutionTests` 強制處理器呼叫重疊與寫入等待期間取消，並驗證獨立 CPU 狀態、實體別名原子競爭和私有傳輸暫存。`NeverDRunControlTests` 檢查獨立 WHP binding 可同時持有兩份資源租約，而共享 binding 序列化存取。`NeverDMMIOAtomicTests` 比較原始 x64 原子／更新指令與全部 ARM64 LSE 案例的裝置及 RAM 結果，涵蓋寬寫入兩次觀察、過期預覽、提供者失敗與提交／停止競爭。`KernelMMIOFailure` 涵蓋別名、同值寫入、重複提交、電源變化、解除映射與擁有者銷毀。不可用平台明確跳過；包裝層會合只證明處理器呼叫能並行，不證明硬體同時退休指令。ARM64 KVM/WHP 原生驗證仍需對應主機。

```bash
cmake --build build-cpu --target NeverDParallelExecutionTests NeverDMMIOAtomicTests NeverDRunControlTests --parallel 4
ctest --test-dir build-cpu/unittests/emulation -L '^NeverD(ParallelExecution|MMIOAtomic|RunControl)Tests$' --output-on-failure
```

## Linux 程序設定檔測試

獨立[程序測試套件](process-emulation.md#驗證)會編譯真實 x64/AArch64 ELF fixture。`NeverDLinuxProcessTests` 檢查啟動、program-header 政策、服務續接、二進位輸出、客體錯誤與資源停止。`NeverDProcessPublicTests` 經由 C API/CLI 測試且不變更分析映像。`NeverDExecutionSessionTests` 檢查兩個 CPU 共用記憶體／預算，以及要求／錯誤恰好消耗一次。`NeverDX64MemoryUpdateTests` 檢查記憶體算術、SETcc、BT、XMM/MXCSR、寫入 observer、REP 邊界及預備裝置讀取。`DriverBackendParityTests.cpp` 執行原始與重定位 WDK fixture，並將完整可觀察報告與 Unicorn 比較；缺少映像／後端會明確略過。

`LinuxStartupTests.cpp` 在每個已設定的傳輸上執行編譯出的 x64/AArch64 fixture 的 C 函式庫啟動：已宣告的標準輸入管道及其狀態、資源限制、隨機位元組、強健串列、宣告為缺失的 rseq，以及隨實測分支模型而定的 CPUID 廠商。其檔案對映案例以 `pread64` 讀取 `linux_files` 中的檔案，私有對映一段超過檔案結尾的範圍，以 `MAP_FIXED` 取代一頁，並檢查管道、輸出串流、無效描述元、未對齊偏移、低於最小位址與超出使用者範圍的固定位址，以及超過最大檔案偏移的偏移所對應的錯誤；存取檔案結尾之後的頁必須引發錯誤。主機有 x86-64 glibc 時，一個針對它建置、採用延遲繫結的程式經由主機自己的 `ld.so` 與 `libc.so.6`（連同其狀態作為 `linux_files` 檔案提供）執行，讀取標準輸入，並看到 `ptrace(PTRACE_TRACEME)` 像未被追蹤的程式那樣回應。`LinuxMemory.Fixed*` 檢查固定位址的錯誤順序，以及取代在預算中計入被取代的頁、被拒絕時保留它們。interpreter 夾具把一個獨立的 `ET_DYN` interpreter 與指名它的程式配對，程式分別以位置無關與固定位址方式連結：interpreter 檢查 `AT_BASE` 是自己的基址、`AT_PHDR` 與 `AT_ENTRY` 描述的是程式，回報其基址後進入程式，程式再次檢查自己的輔助向量；缺少的 interpreter、其他架構的 interpreter、自帶 `PT_INTERP` 的 interpreter 與固定位址可執行檔都會被拒絕。原始 `ptrace` 模式檢查 `PTRACE_TRACEME` 只成功一次、其他請求會停止、受追蹤任務的信號會停止，而 SIGKILL 仍會終止它。原始 `futex` 模式檢查喚醒與等待在主機核心上給出的錯誤，之後一個無人能喚醒的等待會停止。原始 `uname` 模式讀取已宣告的身分（補上系統名稱與機器名稱），沒有宣告時停止。相對名稱模式從已宣告的工作目錄出發開啟名稱（包括 `.` 與 `..`），並讀取簡單名稱的狀態與連結，沒有工作目錄時停止。計時器模式依據已宣告的 monotonic 時鐘檢查原始 `clock_nanosleep`、`getitimer`、`setitimer` 及 x64 `alarm`；停止模式涵蓋將要到期的計時器、CPU 時間計時器與絕對睡眠。

checked x64 亦支援帶遮罩的傳統 `ADD`、`SUB`、`MUL`、`DIV`、`SQRT`、`MIN`、`MAX` 的 `SS`、`SD`、`PS`、`PD` 形式。`X64SSEInstructions.def` 統一定義運算元寬度、對齊與准入規則。`MaskedSSEArithmeticMatchesIndependentHostExecution` 以獨立本機 CPU 參照驗證暫存器與 RAM 形式，涵蓋四種捨入模式、FTZ、有符號零、次正规輸入及 NaN；`SSEMemoryObserverStopsBeforeResultAndStatusChanges` 驗證停止請求先於效果提交。未遮罩例外、x87、AVX 仍未開放。

`X64PackedIntegerTests.cpp` 使用 `X64PackedIntegerCases.def` 中的原始編碼和 180 組固定向量結果，並與原生 x64 編譯器 intrinsic 獨立核對。暫存器與頁尾別名 RAM 案例保留其他 XMM、整數哨兵值、FLAGS、MXCSR 和來源位元組。觀察器停止／失敗與可恢復讀取故障保留狀態，修復後可重試一次。未對齊觸發 `#GP(0)`；MMX、LOCK 與 MMIO 仍在回呼前拒絕。原生 CI 強制執行 WHP 的兩個特權級。

`X64PackedShiftTests.cpp` 與原始 `X64PackedShiftCases.def` 使用 16 個立即數計數和 21 個變數計數，將十種移位與獨立純量計算、宿主 SSE2 intrinsic 對照。涵蓋計數／目標別名、高位忽略、對齊、觀察器、可恢復故障和裝置拒絕。`X64VectorTestSupport.h` 與打包算術測試共用暫存器與 RAM 斷言。原生 CI 強制執行 WHP 的兩個特權級。

`X64VectorMaskTests.cpp` 將獨立原始編碼與純量位元擷取及原生 SSE intrinsic 比較，涵蓋每個來源位元、全部 16 個 GPR × 16 個 XMM 組合及兩種 REX.W 值。完整公開暫存器快照、RAM 與資料觀察器驗證零擴展及狀態保留；指令停止、回呼失敗與不支援的形式不得發布副作用。KVM/WHP 原生驗收要求執行兩個特權層級。

`X64ShuffleTests.cpp` 使用 `X64ShuffleCases.def` 中的獨立編碼，並以原生 intrinsic 驗證純量通道選取結果。涵蓋全部 256 個控制值、暫存器與自身來源、頁尾記憶體別名、全部 XMM 暫存器配對、完整公開 CPU 狀態和 RAM、觀察回呼停止與例外、權限、對齊錯誤及重試。MMX、VEX/EVEX、LOCK 與裝置運算元必須無副作用地拒絕。原生 KVM/WHP 驗收要求兩個特權層級的這些案例全數通過；無法使用的主機/ISA 組合仍明確跳過。 `UNPCKLPS`、`UNPCKHPS`、`UNPCKLPD` 與 `UNPCKHPD` 沿用相同狀態/錯誤矩陣及獨立純量、原生對照，並檢查記憶體來源搭配每個 XMM 目的暫存器。

`X64PartialMoveTests.cpp` 與 `X64PartialMoveCases.def` 對照獨立的純量/原生載入儲存參考結果，涵蓋全部 16 個 XMM 暫存器及 NaN/次正規數的原始位元。非對齊存取、別名、跨頁錯誤、權限修復、觀察者停止/失敗和重試均檢查完整 CPU 狀態及兩頁 RAM。頁尾運算元只需八位元組，儲存無需讀取權限。暫存器別名、拒絕形式和裝置回呼另行驗證；原生 KVM/WHP 在兩個權限層級均為必測。

`X64IntegerFloatTests.cpp` 使用獨立的 `X64IntegerFloatCases.def` 編碼、`APFloat` 預期值，以及保存/還原浮點狀態後執行的原生指令。涵蓋兩種整數寬度、四種捨入模式、精度黏滯狀態、FTZ、所有 GPR/XMM 組合及完整 CPU/RAM 保留。非對齊、跨頁、頁尾來源、權限修復、觀察者停止/失敗和重試均檢查精確範圍。原生 KVM/WHP 在兩個權限層級均為必測。

`X64FloatIntegerTests.cpp` 使用獨立的 `X64FloatIntegerCases.def` 編碼、`APFloat` 和原生暫存器/記憶體指令，檢查捨入及截斷轉換。兩種整數寬度均涵蓋帶正負號邊界、中點值、NaN、無窮、次正規數、全部捨入模式、黏滯狀態和 FTZ。檢查所有 GPR/XMM 組合、完整 CPU/RAM 狀態、精確頁尾讀取、可復原跨頁錯誤及觀察者取消/重試。兩個權限層級的原生 KVM/WHP 結果均為必測。

`X64SSEComparisonTests.cpp` 使用獨立的 `X64SSEComparisonCases.def` 編碼、`APFloat` 排序及保存/還原宿主 FLAGS 和浮點狀態的原生指令。21 種原始輸入的全部配對涵蓋 NaN/次正規優先級、零、無窮及相鄰值。檢查所有 XMM 配對與別名、MXCSR 黏滯位元、捨入無關性、DF 保留、完整 CPU/RAM 狀態、精確頁尾/跨頁讀取及觀察者取消/重試。兩個權限層級的原生 KVM/WHP 結果均為必測。

`X64SSEPredicateTests.cpp` 使用 `X64SSEPredicateCases.def` 的獨立條件、`X64SSEComparisonCases.def` 的共用原始輸入、`APFloat` 排序及原生指令對照。測試涵蓋全部輸入配對、混合通道例外優先級、純量高位保留、XMM 別名、完整 CPU/RAM 狀態、頁尾/跨頁讀取、對齊優先級及觀察者/故障重試。直接 Capstone 檢查涵蓋全部控制位元組、兩種語法、兩種解碼 API 與 32/64 位元模式。兩個權限層級的原生 KVM/WHP 結果均為必測；保留控制值、VEX/EVEX 與裝置運算元仍排除。 數值矩陣按指令及比較條件拆分，捨入與控制矩陣按指令拆分。`NativeCPUTests.def` 仍要求所有原始組合；客體時限及 15 秒 CTest 時限維持不變。編譯期檢查要求每個指令/條件組合恰好出現一次。

`X64SSEPrecisionTests.cpp` 結合獨立的 `X64SSEPrecisionCases.def` 編碼、`APFloat` 精度捨入及原生指令對照。範圍檢查使用無界指數下的捨入，涵蓋定向捨入至有限值的溢位及捨入至正規數的微小結果。測試涵蓋正負號、NaN 載荷、全部捨入/FTZ/黏滯狀態、打包通道聚合、XMM 別名、完整 CPU/RAM 狀態、精確來源寬度、對齊優先級、頁面錯誤及觀察者取消/重試。兩個權限層級的 KVM/WHP 案例均為必測。

`X64PackedFloatTests.cpp` 使用獨立的 `X64PackedFloatCases.def` 編碼、有號 `APFloat` 預期值及原生指令對照。測試涵蓋全部輸入對、整數邊界、精度中點、捨入模式、黏滯狀態與 FTZ，並在兩個權限層級檢查暫存器別名、所有 XMM 組合、完整 CPU/RAM、每種 m64 跨頁位置、精確頁尾、對齊優先級及觀察者/錯誤重試。全部 KVM/WHP 案例均為必測。

`X64PackedFloatIntegerTests.cpp` 結合獨立的 `X64PackedFloatIntegerCases.def` 編碼、共用 `X64FloatIntegerCases.def` 輸入、`APFloat`/`APSInt` 及原生指令。43 個原始輸入的全部組合涵蓋 signed32 邊界、相鄰捨入中點、NaN、無窮及次正規數；獨立通道矩陣分別變化精確、非精確、無效及次正規輸入。測試涵蓋全部捨入/FTZ/黏滯設定、XMM 別名、完整 CPU/RAM、對齊頁尾、對齊優先級與觀察者/錯誤重試。兩個權限層級的 KVM/WHP 均為必測。

`DAZBackends` 為比較、謂詞、純量整數/浮點、封裝整數/浮點及精度轉換矩陣增加啟用 DAZ 的涵蓋。`X64DAZTestSupport.h` 使用獨立的 `APFloat` 輸入正規化，並在執行原生對照指令前檢查宿主的 `MXCSR_MASK`。測試涵蓋帶符號零、次正規數、NaN、混合通道、全部捨入模式、FTZ 與黏滯狀態，同時檢查來源位元組、無關暫存器、FLAGS 及完整 RAM 保持不變。暫存器、別名及頁面邊界運算元保留原有的存取觀察檢查。KVM/WHP 要求兩個特權層級的全部 DAZ 案例及 17 個原始宿主指令對照案例均通過；可攜式執行中不支援的宿主會明確略過。原有停用 DAZ 的案例與逾時限制保持不變。

`X64AlignmentTests.cpp` 驗證已准入 aligned SSE 指令的未對齊運算元在資料觀察器、權限檢查或裝置回呼之前回報可恢復或終止性的 `#GP(0)`。故障保留完整公開 x64 暫存器內容、PC 與 RAM；位址寬度回繞先於 FS/GS 基底相加，修復位址後重試原指令。直接 KVM/WHP 機器測試獨立驗證硬體邊界。Windows ring3 已派送明確分類的 `operand_alignment` 故障；其他原因的 `#GP` 仍不支援。

`X64SIMDExceptionTests.cpp` 繞過 checked 准入層，在兩個特權層級驗證 KVM/WHP 的原生 `#XM` 傳遞。`X64SIMDExceptionCases.def` 中八個原始案例涵蓋六類例外，包括精確的次正規結果及無界指數下精度精確的溢位。暫存器與 RAM 形式發生例外時，除規定的 MXCSR 狀態外，完整 GPR、XMM、x87、FLAGS、FS/GS 與客體記憶體皆保持不變。屏蔽例外後重試原指令；保留黏滯狀態並修復運算元，驗證舊旗標不會再次觸發例外。 公共 checked 與驅動契約也執行這些原始故障及重試案例。`WindowsSIMDExecutionTests.cpp` 執行真實原生例外、客體 VEH/VCH 指令，以及跳過、遮罩後重試或修復運算元後繼續，分別檢查處理器入口控制狀態與保存的上下文。啟動反例會拒絕缺失例外、錯誤向量及目的暫存器遭修改的結果，不發布能力。

`check_windows_simd.py` 根據 `WindowsSIMDCases.def` 與純量案例清單建置獨立的原創 Windows x64 程式。6,144 組觀察涵蓋暫存器/RAM 運算元、全部例外遮罩組合、清零或全部設置的黏滯狀態，以及跳過、遮罩後重試、修復運算元且保持遮罩位元不變後重試三條路徑。組合語言入口分別記錄 VEH/VCH 的即時 MXCSR、x87 控制狀態與保存的 `CONTEXT`。測試在還原主機狀態前檢查精確故障 PC、狀態保持、修復後的上下文與重試結果；CI 保留原始記錄與原始碼雜湊。`--build-only` 僅證明編譯成功。這些觀察不啟用 checked 模式下未遮罩的 SIMD，也不代表 ARM64 原生執行。

`WindowsSIMDStatusCases.def` 固定了原生 Windows 上觀察到的全部 63 種非空有效狀態組合。`WindowsSIMDMappingTests.cpp` 檢查精確代碼與參數、拒絕不一致的故障及無效控制值，並透過注入故障邊界檢查例外記錄、CONTEXT 中的兩份控制狀態與遮罩例外後的繼續執行。Windows CI 中的原創程式獨立驗證這些固定結果。注入測試不證明 Unicorn 能產生該例外，也不啟用 checked 模式下未遮罩的 SIMD。

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
```

不可用後端會明確略過。交叉編譯與 Unicorn ARM64 不構成原生 KVM/WHP 證據。

## 驅動程式模擬檢查

同時啟用 `NEVERD_ENABLE_DRIVER_EMULATION=ON` 與 `BUILD_TESTING=ON`，即可建置專項執行套件及共享 C API／CLI 檢查：

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

fixture 涵蓋客體初始化、成功與失敗傳回、不支援的行為、記憶體錯誤、嚴格情境解析、有界執行，以及經過 create、傳輸、cleanup、close 和 unload 的同步緩衝／直接 I/O、READ/WRITE、獨立檔案生命週期、MDL 權限、動態匯出、客體可變參數及結構化 CPU 錯誤。使用 [`emulate-driver` CLI](driver-emulation.md) 驗證 JSON 與處理程序結束碼。生產建置可在 `BUILD_TESTING=OFF` 時啟用此功能；`libneverd` 不得依賴僅供測試使用的 Unicorn 設定。

補充測試涵蓋驅動獨立擁有的非分頁池 MDL、描述符與緩衝區的獨立生命週期、登錄查詢配置與短緩衝區、控制代碼權限、刪除與洩漏，以及無輸出 IOCTL 的完整 64 位元 `information_hex`。真實範例驗收亦涵蓋 Zero 的同步直接讀寫與統計查詢。

後端測試驗證完整 CPU 內容（暫存器、旗標、SIMD、FPU、CR8）、共用記憶體及跨後端／故障內容拒絕。編譯後的 `driver_dispatcher.c` 範例實際執行 DPC 與工作項目回呼，涵蓋計時器邊界、通知／同步事件與計時器、原因 `Executive` 的非警示 `KernelMode` 等待、逾時／延遲、多個阻塞堆疊、設定後重設仍保留喚醒、回呼參數及非法 IRQL／生命週期。工作項目測試繼續涵蓋待處理／完成、佇列、停滯與共用預算。這些案例證明所述子集，不代表完整 Windows 非同步支援。

`DriverThreadPriorityTests.cpp` 使用原創編譯驅動程式 `driver_thread_priority.c`，在明確指定的 Unicorn／KVM／WHP driver 與 checked 契約下驗證排隊及阻塞執行緒的優先順序修改、時間片內事件／計時器喚醒、同級輪轉、DISPATCH_LEVEL 屏蔽與低優先順序飢餓時的計時器推進。成對計數迴圈證明搶佔後保留準確的剩餘時間片。模型測試涵蓋帶符號 ABI、失敗不改變狀態、已結束物件參照、巢狀身分及獨立回呼堆疊重用。原生案例納入 `NativeDriverTests.def` 強制清單；本機不可用的後端明確略過。

`DriverMutexThreadTests.cpp` 執行 `driver_seh_mutex.def` 中四種原創 WDK 模式：在 SEH 篩選器中遞迴取得、篩選器或異常 finally 取得後保留所有權，以及篩選器阻塞並在另一系統執行緒釋放 mutex 後恢復。Unicorn／KVM／WHP 的 driver 與 checked 契約涵蓋一般／有效 CFG 映像、偏好／重定位位址及協作式／1／17 指令時間片。模型測試亦驗證巢狀堆疊退役後的 APC 停用、錯誤執行緒釋放及最外層返回檢查；KVM／WHP 案例納入 `NativeDriverTests.def` 強制清單。

`KernelWaitSetTests.cpp` 在不依賴 Unicorn 時執行十六項模型測試：部分 `WaitAll`、首個就緒 `WaitAny`、索引快照、逾時清理、後續非法物件／儲存、64 物件邊界、IRQL、保留已退出執行緒及兩個同步計時器。`DriverMultipleWaitTests.cpp` 執行 `driver_wdm_multiple_wait.c` 與 `DriverMultipleWaitCases.def` 的七種原創 WDK 模式，涵蓋 Unicorn/KVM/WHP、兩種驅動契約、一般／CFG 映像、重定位及協作式／1／17 指令時間片。30 項模型／原生結果納入 `NativeDriverTests.def` 強制驗收。 回歸也涵蓋成功或逾時後的重複完成、擷取狀態被更動，以及延遲等待的重複完成。

`KernelMultipleWait.DispatcherScalarParametersIgnoreUpperRegisterBits` 檢查高位元污染、有號邊界、溢位及物件狀態不變性。`DriverMultipleWaitCases.def` 的裸尾呼叫包裝器讓 `driver_wdm_multiple_wait.c` 經由真正的 WDK 匯入執行相同的合法 ABI 呼叫，並涵蓋啟用 CFG、重定位與按指令搶佔。

`driver_context_limits.c`: API 的 IRQL 上限來自 `KernelAPIIRQL.def`，參數相關限制由所屬模型檢查。DPC 不能呼叫登錄 API，也不能配置、釋放或存取分頁集區；Unicode `DbgPrint` 轉換要求 `PASSIVE_LEVEL`，支援的 ANSI 輸出與非分頁操作仍可在 `DISPATCH_LEVEL` 使用。回呼堆疊有明確邊界，越界堆疊指標不能進入另一阻塞工作項目的堆疊。裝置擴充中的已啟動計時器會阻止裝置提早回收。這些檢查並未開放一般 IRQL 切換。

`KernelDeviceStackTests.cpp` 檢查獨立的擁有者／附加關係、頂端選擇、失敗原子性、堆疊容量、不透明欄位、開啟控制代碼計數、解除附加／刪除時的工作項目及請求保留，以及檔案身分與派送頂端的區別。原創 `driver_wdm_stack.c` 使用真正 WDK 標頭與內嵌 Copy/Skip/SetCompletion；一般／啟用 CFG 映像由選用的 `NEVERD_WDM_STACK_FIXTURE`／`NEVERD_WDM_STACK_CFG_FIXTURE` 設定。`DriverWDMStackTests.cpp` 涵蓋重新定位、實際下層狀態、完成順序和旗標、延遲 pending 傳播、工作項目／DPC、等待、`STATUS_MORE_PROCESSING_REQUIRED`、直接 MDL 保留、巢狀完成及格式錯誤的游標／控制值。`DriverScenarioPublicTests.cpp` 涵蓋 C API／CLI 轉送與 C API 保留／巢狀完成，包括已設定的 CFG 映像。缺少產物會明確略過；Linux 證據僅證明同驅動程式堆疊子集，不代表 PDO／PnP／電源支援。 `KernelIRPStackTests.cpp` 檢查計數游標、完整內嵌 Copy 前綴、已消耗位置清零、狀態／pending 傳播、MPR 與巢狀完成、續接擁有者檢查及保留路徑。真正 READ/WRITE 與檔案生命週期也使用內嵌 Copy 驗證。

`DriverPnpScenarioTests.cpp` 檢查 JSON／原生預檢一致、明確初始事實、ID／數量限制、欄位互斥、最終匯流排狀態與可空觀測報告。`KernelPnpDeviceTests.cpp`、`KernelPnpRequestTests.cpp` 與 `KernelPnpCompletionTests.cpp` 檢查提供者擁有權、AddDevice 成功／失敗／洩漏、初始 IRP、檔案准入、生命週期回復、延遲完成、MPR／巢狀／等待續接及失敗原子性。原創真正 WDK 範例 `driver_wdm_pnp.c` 使用選用的 `NEVERD_WDM_PNP_FIXTURE`／`NEVERD_WDM_PNP_CFG_FIXTURE`。`DriverWDMPnpTests.cpp` 驗證一般／啟用 CFG 且重新定位的 AddDevice、檔案 I/O、有序移除、延遲啟動／移除、啟動／query 失敗與乾淨／洩漏的 AddDevice 失敗。缺少產物時明確略過。執行證據僅來自 Linux，只證明所述無資源 PnP 子集。 `DriverScenarioPublicTests.cpp` 另透過 C API 與 CLI 驗證一般／啟用 CFG 映像的七要求延遲 PnP 報告。

V9 schema 測試往返驗證八種次要功能名稱，並與生命週期完成共用最終狀態校驗；QueryStop 0x119 在載入映像前拒絕。擴展模型及真正範例檢查 query-stop 回復、cancel-stop、停止／重啟、突然移除、精確成功失敗邊界、停止／待移除狀態的軟體 I/O、突然移除後的客體拒絕、裝置身分及混合 AddDevice 結果。`DriverScenarioPublicTests.cpp` 透過 C API 與 CLI，在一般／啟用 CFG 範例上執行 16 要求的停止／重啟／突然移除序列，保留成功軟體 IOCTL 位元組、客體拒絕的 IOCTL 及最終 cleanup/close/remove。公開執行為循序：保留 IRP 若無目前可用生產者，無法等待後續情境要求來啟動或清理裝置。Remove 排空要求是設定邊界，不是通用 Windows I/O 准入策略。證據仍僅來自 Linux。

`KernelRemoveLocksTests.cpp` 檢查獨立鎖／裝置身分、NULL／重複 Tag、retail／DBG 大小、立即／延遲排空、失敗取得義務、失敗原子性、容量及退役。`KernelRemoveLockBridgeTests.cpp` 檢查附加前初始化、延伸區範圍、不透明儲存、IRQL 和修改前拒絕不安全 Delete／Detach。真正 `driver_wdm_remove_lock.c` 的 retail／DBG、普通／active-CFG 四種範例以 `NEVERD_WDM_REMOVE_LOCK_FIXTURE`、`NEVERD_WDM_REMOVE_LOCK_CFG_FIXTURE`、`NEVERD_WDM_REMOVE_LOCK_DBG_FIXTURE`、`NEVERD_WDM_REMOVE_LOCK_DBG_CFG_FIXTURE` 指定。`DriverWDMRemoveLockTests.cpp` 涵蓋封包退役後釋放、鎖排空後匯流排才完成、最後 release 先於回呼傳回喚醒、工作項目等待及乾淨 AddDevice 失敗。C API／CLI 使用既有 PnP 情境，保留匯流排接收／完成與最終拆除觀測。缺少產物明確略過；Linux 證據不代表完整 Driver Verifier 或一般並行排空。

`DriverResourceScenarioTests.cpp` 檢查明確 JSON／C++ 事實、整數寬度、數量、實體／暫存器重疊、對齊、ID、空暫存器組及設定序列化。`KernelMMIOTests.cpp`、`KernelMMIOFailureTests.cpp`、`KernelResourceBridgeTests.cpp` 和 `UnicornMMIOTests.cpp` 涵蓋暫存器組／映射所有權、別名、資源世代、緊密排列清單的壽命、提供者時序、重新啟動持久性、意外移除／電源可存取性、精確 CPU／API 交易及失敗原子性。原創且以真正 WDK 建置的 `driver_wdm_resources.c` 使用 `NEVERD_WDM_RESOURCE_FIXTURE`／`NEVERD_WDM_RESOURCE_CFG_FIXTURE`；`DriverWDMResourceTests.cpp` 執行真正純量與 REP 存取函式、普通／有效 CFG 重定位、子範圍別名、頁尾映射、STOP／重新啟動及非法存取。C API／CLI 測試在載入映像前拒絕非法事實，並執行相同 14 個要求的重新啟動情境，驗證持久 IOCTL 輸出與精確 map／unmap 次數。共用 [driver-register-bank-scenario.json](../examples/driver-register-bank-scenario.json) 需要此樣本的暫存器／IOCTL 協定。缺少產物時明確跳過，證據僅來自 Linux；不會操作主機實體記憶體或一般裝置後端。

`DriverInterruptScenarioTests.cpp` 涵蓋明確原始／轉譯描述元、混合及僅中斷配置、嚴格事件欄位／數量、來源身分與獨立 BOOLEAN 觀測。`KernelInterruptsTests.cpp`、`KernelInterruptBridgeTests.cpp` 與 `SchedulerInterruptTests.cpp` 涵蓋獨佔配置完整比對、不透明權杖、世代／連線擷取、事件壽命、選定 Ex 欄位的精確配置、同一把鎖／IRQL 恢復、回呼所有權、同時刻 ISR 優先順序，以及變更前的容量失敗。`KernelFrameworkRequestTests.cpp` 檢查純取消預覽及批次權杖容量，不發布呼叫或消耗參考。原創且以真正 WDK 建置的 `driver_wdm_interrupts.c` 使用 `NEVERD_WDM_INTERRUPT_FIXTURE`／`NEVERD_WDM_INTERRUPT_CFG_FIXTURE`；`DriverWDMInterruptTests.cpp` 執行普通／有效 CFG 重定位、傳統十一引數 ABI、Ex 1／2／4、真正 ISR→DPC 完成、AL 低位元組 FALSE、同步／手動鎖、獨立 PDO、重新啟動世代與非法硬體事實。C API／CLI 測試在載入映像前拒絕非法宣告，並執行七要求的 [driver-interrupt-scenario.json](../examples/driver-interrupt-scenario.json)，檢查 pending IOCTL 位元組及獨立遞送觀測。缺少映像時明確跳過；證據仍僅限 Linux，不代表共用／電位觸發／MSI 中斷或指令級搶占支援。

`DriverDMAScenarioTests.cpp` 驗證明確能力、邏輯域、位元組／數量／時間上限、嚴格方向與分離的設定／觀測。`KernelPhysicalMemoryTests.cpp` 與 `BackendBackingTests.cpp` 檢查共用頁面的配置邊界、固定參考、CPU 權限不變、MMIO／重入排除及整段失敗原子性；`KernelRequestMDLTests.cpp` 檢查唯讀 PFN 與已建立描述元別名是否使用同一實體身分。`KernelDMATests.cpp`、`KernelDMABridgeTests.cpp` 與 `SchedulerDMATests.cpp` 涵蓋真正 RAM 位元組、adapter 繫結表呼叫、直接／排隊 FIFO 所有權、獨立回呼／映射壽命、頁面片段、錯誤方向、釋放預檢、獨立 PDO 域及世代／電源失敗。原創真正 WDK 樣本 `driver_wdm_dma.c` 使用 `NEVERD_WDM_DMA_FIXTURE`／`NEVERD_WDM_DMA_CFG_FIXTURE`；`DriverWDMDMATests.cpp` 與 C API／CLI 測試執行真正 adapter 指標、common／SG 儲存及分開設定的 DMA／中斷事件。共用 [driver-dma-scenario.json](../examples/driver-dma-scenario.json) 要求該樣本協定。缺少產物時明確跳過；執行證據僅限 Linux，不代表真正主機 DMA、PCI 或一般裝置引擎支援。 `pluginsdk/python/tests/test_driver_dma_integration.py` 透過既有擁有回傳 JSON 的繫結，使用 `NEVERD_TEST_LIBNEVERD`／`NEVERD_TEST_WDM_DMA_FIXTURE`／`NEVERD_TEST_WDM_DMA_CFG_FIXTURE` 驗證資料位元組、回呼順序與失敗觀測。

`KernelSEHTests.cpp` 驗證不修改狀態的展開計畫、範圍順序、非揮發性通用暫存器還原、有界堆疊及明確不支援的中繼資料；`KernelExceptionTests.cpp` 驗證精確的 API 參數數目、低 32 位元狀態、具型別例外、IRQL 限制與模型/CPU 狀態不變。以真正 WDK 和 `/GS-` 建置的 `driver_wdm_seh.c` 使用選用的 `NEVERD_WDM_SEH_FIXTURE`／`NEVERD_WDM_SEH_CFG_FIXTURE`；`DriverWDMSEHTests.cpp` 執行一般、啟用 CFG 及重定位映像，涵蓋直接與輔助函式引發例外、巢狀處理常式、處理常式再次引發例外、真正的篩選函式、展開 finally、搜尋順序、穩定例外記錄、支援的 CPU 故障續接及完整 CPU 狀態還原；巢狀篩選函式與衝突 finally 使用關聯邏輯堆疊，其他 CPU 故障仍明確拒絕。C API/CLI 執行 [driver-seh-scenario.json](../examples/driver-seh-scenario.json)，驗證 API 結果為 null 且真正客體處理常式輸出訊息。`pluginsdk/python/tests/test_driver_seh_integration.py` 使用 `NEVERD_TEST_LIBNEVERD`、`NEVERD_TEST_WDM_SEH_FIXTURE` 及 `NEVERD_TEST_WDM_SEH_CFG_FIXTURE`。外部映像缺少時明確跳過；證據仍限 Linux，不能據此宣稱使用者緩衝區或一般 SEH 支援。

`KernelDMAChannelTests.cpp`、`KernelDMAChannelBridgeTests.cpp` 與共用 `SchedulerDMATests.cpp` 檢查混合配置 FIFO、回傳寬度、純准入／釋放預檢、register 重用、連續頁面片段、整次操作 flush、CurrentIrp 快照及封包／MDL／裝置壽命。原創真正 WDK 樣本 `driver_wdm_dma_channel.c` 使用選用路徑 `NEVERD_WDM_DMA_CHANNEL_FIXTURE`／`NEVERD_WDM_DMA_CHANNEL_CFG_FIXTURE`；`DriverWDMDMAChannelTests.cpp` 執行 normal／active-CFG／重定位驅動程式，涵蓋真正 MapTransfer／FlushAdapterBuffers、共用 common／SG／channel 配額、明確裝置交易、IRQ／DPC 完成、連續操作、兩個 PDO 及失敗案例。C API／CLI 執行七筆要求的 [driver-dma-channel-scenario.json](../examples/driver-dma-channel-scenario.json)，包含一次跨越兩個映射片段的交易。`pluginsdk/python/tests/test_driver_dma_channel_integration.py` 以 `NEVERD_TEST_LIBNEVERD`、`NEVERD_TEST_WDM_DMA_CHANNEL_FIXTURE`、`NEVERD_TEST_WDM_DMA_CHANNEL_CFG_FIXTURE` 使用相同公開 JSON 介面。缺少產物時明確跳過；Linux 證據不代表系統 DMA 控制器或任意 HAL 映射／flush 模式的支援。

`DriverPowerScenarioTests.cpp` 驗證必填電源事實、JSON／原生一致性、不透明32位元 context、回應 FIFO 限制及獨立子報告。`KernelPowerRequestTests.cpp` 與 `KernelPowerCompletionTests.cpp` 檢查封包配置、路徑旗標、生命週期與裝置通知區別、FIFO 配對、最終回呼所有權、MPR、等待及釋放邊界。真正 WDK 原始範例 `driver_wdm_power.c` 使用選用的 `NEVERD_WDM_POWER_FIXTURE`／`NEVERD_WDM_POWER_CFG_FIXTURE`；`DriverWDMPowerTests.cpp` 涵蓋普通／active-CFG 重新定位、直接及巢狀 Query/Set、獨立延遲完成、S0 先於 D0、跨等待五參數回呼快照、工作項目來源子要求、空回呼、query 拒絕、獨立 PDO 初值／FIFO 和缺失事實錯誤。`DriverScenarioPublicTests.cpp` 新增格式錯誤預檢及 C API／CLI 的六情境要求／三子要求睡眠喚醒序列。缺少真正產物明確略過；執行證據僅來自 Linux，只證明文件中的可分頁無資源電源子集。

`KernelUsbIdleTests.cpp` 驗證協定所有權、精確回呼／D2 身分、借用及首個完成原因；`KernelUsbIdleBridgeTests.cpp`／`KernelUsbIdleReceiptTests.cpp` 涵蓋真正 IRP、非法准入、排隊取消、組合容量及巢狀收到／完成時序，`DriverUsbIdleScenarioTests.cpp` 檢查原生／JSON 一致與報告證據。真正的 `driver_wdm_usb_idle.c` 使用 `NEVERD_WDM_USB_IDLE_FIXTURE`／`NEVERD_WDM_USB_IDLE_CFG_FIXTURE`；`DriverWdmUsbIdleTests.cpp` 涵蓋 idle、取消、D0／D3、真正喚醒、重送重啟、獨立／組合成員及直達 PDO／FDO 轉送和配置方堆疊。`DriverWdmUsbIdlePublicTests.cpp` 經 C API／CLI、一般／active-CFG、慣用／重定位執行 [USB 情境](../examples/driver-wdm-usb-idle-scenario.json)。缺少產物明確略過，證據仍僅限 Linux，不代表 KMDF USB 選擇性暫停已實作。

`KernelFrameworkUsbIdleTests.cpp`、`KernelFrameworkUsbIdleStorageTests.cpp`、`KernelFrameworkUsbIdleBridgeTests.cpp` 驗證策略、真正儲存與型別化排程。真正的 `driver_kmdf_usb_idle.c` 不自行發出 USB idle 封包。`DriverKMDFUsbIdleTests.cpp` 涵蓋無許可、受管 I/O 的延遲 D2／D0、回呼前／中 StopIdle、arm 失敗、明確 Maximum 能力、遠端喚醒及組合成員。`DriverKMDFUsbIdlePublicTests.cpp` 經 C API／CLI、一般／active-CFG、慣用／重定位執行 [KMDF USB 情境](../examples/driver-kmdf-usb-idle-scenario.json)，使用 `NEVERD_KMDF_USB_IDLE_FIXTURE`／`NEVERD_KMDF_USB_IDLE_CFG_FIXTURE`。缺少產物明確略過，執行證據僅限 Linux。 模型測試也驗證：喚醒 arm 回呼成功後配置耗盡，仍執行真實 disarm 回呼、取消 WAIT_WAKE，且不消耗 D2 回應。

`DriverKMDFUsbPoFxTests.cpp` 涵蓋首次 SystemManaged／WithHint 設定、獨立 PoFx／USB 許可、D0 取消、延遲 D2／D0 與真正 worker 延遲 F0 確認、活動及 StopIdle、READ 前喚醒恢復、arm 失敗、移除與重啟。`DriverKMDFUsbPoFxPublicTests.cpp` 以 C API／CLI、兩種服務模式、普通／active-CFG、首選／重定位執行 [USB PoFx 情境](../examples/driver-kmdf-usb-pofx-scenario.json)。`DriverKMDFUsbIdleTests.cpp` 與公開測試保留轉送回歸並驗證直接 READ 於 D0Entry 後投遞。`KernelFrameworkRequestTests.cpp` 檢查對應、caller-context 所有權、手動／停止佇列及 IRQL。配置失敗與獨立門控由模型橋測試證明，真正樣本不耗盡 arena。缺少外部產物明確略過，證據限 Linux。 `KernelFrameworkUsbPoFxBridge.RemovalPowerUpFailureAcknowledgesRequiredWithoutReleasingIdleWait` 另涵蓋 RemovePending 期間真正 D0Entry 失敗：精確 Required 確認與 quiesce 允許失敗 IRP／硬體清理，不觸發 F0／ActiveCondition；不代表一般在場裝置 SET_POWER 失敗或自主意外移除。

`KernelPowerCompletionTests.cpp`, `KernelProviderWaitWakeTests.cpp`, `KernelWdmWakeEventTests.cpp`, `DriverWdmWaitWakeTests.cpp`: [原生 WAIT_WAKE 情境](../examples/driver-wdm-wait-wake-scenario.json) 使用真正 WDK `driver_wdm_wait_wake.c`，透過 `NEVERD_WDM_WAIT_WAKE_FIXTURE`／`NEVERD_WDM_WAIT_WAKE_CFG_FIXTURE` 執行。測試涵蓋 START 中提交、回呼參數、喚醒不自動 D0、重送、取消、MPR、DPC 取消後工作執行緒提交 D0、精確事件捕捉和獨立提供方。一般／active-CFG 及慣用／重定位位址的執行證據僅來自 Linux；缺少檔案明確略過。

`KernelPowerCompletionTests.cpp` 涵蓋 APC／DPC 准入、容量耗盡的原子重試、僅提供方同步／延遲有／無回呼、捕捉路徑及 MPR。真正的 `DriverWdmWaitWakeTests.cpp` 檢查 DPC 取消回呼直接要求 D0、獨立 APC／DPC Query/Set、IRQL／CR8 不變、呼叫傳回早於 PASSIVE 派送及完成，以及提升 IRQL 的 WAIT_WAKE 仍被拒絕。[提升 IRQL 情境](../examples/driver-wdm-elevated-power-scenario.json) 經 `DriverWdmWaitWakePublicTests.cpp` 涵蓋 C API／CLI、一般／active-CFG 及慣用／重定位；執行證據仍僅限 Linux。

`DriverGuardTests.cpp` 與四個原創 `driver_guard.c` 變體涵蓋啟用／未啟用的 CFG、重新定位、檢查／分派 ABI 及格式錯誤的目標。`KernelFrameworkTests.cpp`、`KernelFrameworkControlTests.cpp`、`KernelFrameworkQueueTests.cpp` 和 `KernelFrameworkRequestTests.cpp` 涵蓋繫結、失敗時可復原的裝置建立、佇列路由、緩衝區邏輯長度，以及清理順序與 IRP／內容生命週期。原創 `driver_kmdf_lifecycle.c` 與 `driver_kmdf_control.c` 可選用真實 WDK 1.33 標頭編譯，並透過真正的 `FxDriverEntry` 程式庫連結。將 CMake 快取路徑 `NEVERD_KMDF_FIXTURE` / `NEVERD_KMDF_CFG_FIXTURE` 指向生命週期映像，將 `NEVERD_KMDF_CONTROL_FIXTURE` / `NEVERD_KMDF_CONTROL_CFG_FIXTURE` 指向一般／啟用 CFG 的控制裝置映像。缺少外部產物時會明確略過。`DriverKMDFLifecycleTests.cpp`、`DriverKMDFControlTests.cpp` 及 `DriverScenarioPublicTests.cpp` 中的 C API／CLI 案例涵蓋實際回呼、緩衝／直接 I/O、工作項目完成待處理要求、失敗狀態、卸載及重新定位後的 CFG 執行。驗證證據仍僅限於 Linux，不代表完整 KMDF 或 PnP／電源管理支援。

舊版取消測試將 API 接續保留至取消、巢狀清理與最終銷毀結束；對於已取消的請求，Ex 仍傳回取消狀態而不遞送回呼。`KernelFrameworkRequestAccessorTests.cpp` 與 `KernelRequestMDLTests.cpp` 涵蓋共用的 64 位元 Information、完成時長度驗證、來源佇列／IRP 識別、NULL WDF 檔案控制代碼、保留控制代碼的 getter 結果、緩衝 MDL 快取與首個方向的 ByteCount、直接描述元識別與延後對映、完成時回收，以及拒絕繞過 WDF 完成流程。真實控制裝置 fixture 的 L、M、D、C 模式在一般／啟用 CFG 映像中分別執行舊版取消、緩衝 MDL／資訊、直接 READ／WRITE MDL 和完成後的存取。

取消測試涵蓋僅允許傳輸要求設定的虛擬期限及報告欄位、完成優先與已取消路徑、標記／解除標記結果、排入佇列與已遞送回呼的完成權限、回呼等待及內部參考生命週期。排程器測試獨立驗證 DPC／取消／工作項目順序、容量、識別隔離和暫停／還原。WDM 取消仍明確回報模型錯誤。


## 測試配置

[物件檢查器測試](object-inspector.md#qualification)核對磁碟座標，驗證匯出的副本，並檢查 CLI、C API、工作程序與 Qt 的結果是否一致。

`findAndEditInWorkbench` 驗證搜尋欄位、就地編輯和取消輸入，`rightClickEditsThePointedRow` 驗證編輯的是按下滑鼠右鍵的那一列。`objectInspectorRestoresTheCurrentProject` 驗證在開啟檔案前或開啟過程中還原版面配置時，檢查器都能顯示目前的專案。`objectInspectorFollowsScriptReplacement` 檢查切換指令碼後更新、關閉後清空。

`add_neverd_unittest` 建立一個 GoogleTest 可執行檔，並為每個發現的案例指定
與該可執行目標同名的 CTest 標籤。

| 原始碼區域 | 目標與 CTest 標籤 | 涵蓋內容 |
|------------|-------------------|----------|
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | 跨平台子行程呼叫、引號、重新導向與結束碼 |
| `unittests/libc` | `NeverDLibCTests` | 已知 libc 名稱與分類 |
| `unittests/safety` | `NeverDSafetyTests`、`NeverDSafetyIntegrationTests` | 匯目錄、身分優先序、參數預過濾、拷貝越界獵取、堆積生命週期稽核，以及強制執行的 PE/ELF/Mach-O × x86-64/AArch64 六單元矩陣 |
| `unittests/loader` | `NeverDRawISATests` | 二進位檔案：從位元組識別指令集（資料、測試程式自身程式碼、偏移兩位元組的程式碼、各家族 32 位元與 64 位元編碼、以零開頭的檔案）以及 Cortex-M 向量表。`scripts/validate_isa_model.py --engine build/bin/libneverd.so` 依雜湊下載模型從未見過的 180 個真實程式與函式庫進行檢查；它需要網路，不屬於 CTest |
| `unittests/loader/CortexMLoadTests.cpp` | `NeverDCortexMLoadTests` | Cortex-M 映像：M 架構設定的 ELF 映像，其建置屬性使所有指令皆為 Thumb；以向量表開頭的二進位檔無需選項即可載入，依其自身位址所指向的字串與呼叫目標決定載入位置，為每個處理常式命名，並把常值與位址表中的程式碼位址交給函式探索 |
| `unittests/loader/PEDispatchTableTests.cpp` | `NeverDPEDispatchTableTests` | 未最佳化 i386 程式碼經由的跳躍表：先把分支目標載入暫存器、下一道指令再經該暫存器跳躍（索引讀取或先加上表基底再讀取），表項因此被標為分派的分支，不會成為獨立的函式 |
| `unittests/lift` | `NeverDLiftTests` | Decoder/lifter LowIR 形狀、IR 階段、loader、重定位、格式 fixture、反編譯與代表性 patch 流程 |
| `unittests/lift/core/MedConstantDivisionTests.cpp` | `NeverDMedConstantDivisionTests` | 常數除法：證明乘以倒數再加移位與符號修正，對每個被除數都等於 C 的商或餘數；以 LLVM 對每個 8 位元與 16 位元除數產生的序列檢驗，並對相近的錯誤常數窮舉驗證；以及該證明改寫或必須保留的 x86-64 與 RISC-V 程式碼的 MedIR 形態 |
| `unittests/semantic` 中的大多數檔案 | `NeverDSemanticTests` | 指令、ABI、控制流、C 運算式與 lift/recompile 差分語意 |
| `unittests/evm` | `NeverDEVMOpcodeTests`、`NeverDEVMBytecodeTests`、`NeverDEVMLoaderTests`、`NeverDEVMABITests`、`NeverDEVMAnalyzerTests`、`NeverDEVMDecoderPropertyTests`、`NeverDEVMProxyTests`、`NeverDEVMCallTests`、`NeverDEVMSemanticTests`、`NeverDEVMEmitterTests`、`NeverDEVMIntegrationTests` | 硬分叉 metadata、輸入正規化、ABI/signature 歧義、CFG/SSA/復原、窮舉 decoder boundary 與惡意輸入、proxy/call 事實、interpreter 語意、LLVM/C/Solidity 差分執行及公共 API routing |
| `unittests/sbf` | `NeverDSBFMetadataTests`、`NeverDSBFProgramImageTests`、`NeverDSBFLoaderTests`、`NeverDSBFAnalyzerTests`、`NeverDSBFVerifierTests`、`NeverDSBFISAConformanceTests`、`NeverDSBFAgaveConformanceTests`、`NeverDSBFSemanticTests`、`NeverDSBFEmitterTests`、`NeverDSBFLLVMEmitterTests`、`NeverDSBFLLVMDifferentialTests`、`NeverDSBFSourceDifferentialTests`、`NeverDSBFMalformedCorpusTests`、`NeverDSBFUpstreamConformanceTests`、`NeverDSBFExternalOracleTests`、`NeverDSBFSolanaModelTests`、`NeverDSBFIntegrationTests` | v0-v4 中繼資料與 ELF 配置、嚴格 verifier/loader 行為、23 個固定 ELF 成品、獨立 official oracle、完整 opcode 可用性、惡意輸入、CFG/還原及已執行的 LLVM/C/Rust 差分 |
| `PatchFullSubstRTTests.cpp` | `NeverDPatchFullTests` | 四 ISA×三物件格式的重寫/混淆等價性 |
| `unittests/semantic` 中的聚焦轉換檔案 | `NeverDSwitchXformTests`、`NeverDIndCallXformTests`、`NeverDCFGLoopXformTests`、`NeverDTwoTableXformTests`、`NeverDAvxUpperXformTests` | 從大型語意二進位拆出的快速重新連結探針 |
| `unittests/corpus`（submodule） | `NeverDWindowsEHCorpusTests`、`NeverDRustEHCorpusTests`、`NeverDGoEHCorpusTests`、`NeverDCxxItaniumEHCorpusTests`、`NeverDObjCEHCorpusTests`、`NeverDAdaDEHCorpusTests` | 從 545 個釘住的真實二進位讀出的例外與執行期 metadata，每一個都在 manifest 裡宣告了其復原必須達到的下限 |

註冊的事實來源是
[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt)、
[`unittests/lift/CMakeLists.txt`](../../unittests/lift/CMakeLists.txt) 與
[`unittests/semantic/CMakeLists.txt`](../../unittests/semantic/CMakeLists.txt)、
[`unittests/evm/CMakeLists.txt`](../../unittests/evm/CMakeLists.txt) 與
[`unittests/sbf/CMakeLists.txt`](../../unittests/sbf/CMakeLists.txt) 和
[`unittests/safety/CMakeLists.txt`](../../unittests/safety/CMakeLists.txt)。

### 釘住的二進位 corpus

其他每個測試套件都自己建置被測對象，corpus 不是：它是一個 submodule，裝的是真實
工具鏈在本儲存庫搆不到的主機上、為搆不到的目標產出的二進位，每一個都按摘要釘住，
旁邊的 manifest 宣告了它的復原必須達到的下限。要回答「NeverD 從一個 `-O2`
stripped 的 `armv7` 共用程式庫裡到底讀出了什麼」這類問題，只有這裡給得出答案而不
是論斷。

這些套件只在 configure 被告知去找它們時才建置，所以這個開關就是它們是否受測的全部：

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

`check-neverd-corpus` 跑全部產線；`check-neverd-windows-eh-corpus`、
`check-neverd-rust-eh-corpus`、`check-neverd-go-eh-corpus`、
`check-neverd-cxx-itanium-eh-corpus`、`check-neverd-objc-eh-corpus` 與 `check-neverd-ada-d-eh-corpus` 各跑一條。三個
CI 主機都帶著這個開關配置並跑全部六條產線：位元組到處都一樣，但讀位元組的東西不一
樣，在一台主機上跑通不能說明另外兩台。`scripts/audit_ci_test_inventory.py` 會拒絕缺
少六個標籤中任何一個的清單——建置悄悄不再讀 corpus 是一種沒有任何測試能捕捉的迴歸，
因為消失的正是那個測試。

EVM 操作碼稽核每次都會以 `git fetch --depth=1 --force` 強制取得官方預設分支的 remote
`HEAD`：`https://github.com/ethereum/go-ethereum.git`。腳本解析並回報剛取得的精確
SHA，再於 detached 暫存 worktree 中探測該物件。每次執行都使用名稱不可預測的 private
temporary bare repository，在 detached worktree 的整個生命週期持有官方 fetch 的 authority
ref 與精確 SHA，最後一併銷毀 repository 和 worktree。不使用 shared persistent Git
repository 或 cache。本機與
CI 皆不讀取 `local_docs`、既有原始碼 checkout 或 submodule。固定 submodule 反而會在最需
偵測即時漂移時過期：

```bash
python3 scripts/audit_evm_opcode_metadata.py
```

public CLI 唯一接受的 option 是 `--manifest-output`，不提供 remote/ref/toolchain override。輸出
manifest 的封閉契約為 `schema 3`。

每個 Git command 都會先清空全部繼承的 `GIT_*`（包含 `GIT_CONFIG_*`），再只裝入經過
稽核的設定。`GIT_CONFIG_NOSYSTEM` 與 `GIT_CONFIG_GLOBAL` 停用 system/global
configuration；`GIT_ATTR_NOSYSTEM` 與按 command 設定的 `core.attributesFile` 停用
system/global attributes，`core.hooksPath` 停用 hooks。非預期的 private-repository configuration、graft、
`objects/info/alternates` 或 `refs/replace` 都會使驗證失敗；`GIT_NO_REPLACE_OBJECTS` 會停用
replacement lookup。

CI 僅在 `dev` push、pull request、手動啟動和每日排程中執行此線上稽核。Go probe 反射
`params.Rules` 匯出的全部 bool 欄位，對每個對應 fork 呼叫公開的
`LookupInstructionSet(params.Rules)`，並掃描全部 256 個 byte slot。
`EVMUpstreamOpcodePolicy.def` 管理命名 alias 與 typed 的歷史/未排程 EOF 排除項，並驗證
overlap/inactive invariant；正交的 `EVMUpstreamSemanticsPolicy.def` 管理封閉 Rules
清單、fork mapping、base-stack 例外與 EIP-8024 dynamic opcode family 宣告。封閉 manifest 檢查
精確 revision、fork activation、byte/name、`base_min_stack` 和 `net_stack_delta`，拒絕
未知或重複欄位、rule、fork、名稱與 byte。slot allocation 只依
`operation.undefined`；`HasCost` 只用於 cost cross-check，因為 defined zero-cost operation
也會回傳 false。每個 `defined && !HasCost` slot 都必須從宣告的 fork 起與
`EVM_GETH_ACTIVE_WITHOUT_COST` 精確相符。undefined 卻有 cost、未 review 卻 defined，或 marker
消失都會封閉失敗。CI 失敗時會上傳精確 revision、manifest 與
log artifact。parser 與 drift diagnostic 有獨立 Python unit coverage：

`EVMUpstreamSemanticsPolicy.def` 用唯一一筆 `EVM_GETH_RULE_FIELD` 將每個匯出的 boolean
`params.Rules` field 歸入 `MappedForkSelector`、`NoOpcodeAllocation` 或
`ExcludedSelectorExpectedError`。probe 每次只啟用一個 field 並呼叫 `LookupInstructionSet`；前
兩類必須沒有 error，第三類必須報錯，回傳的完整 256-slot opcode/stack fingerprint 均必須等於
`ExpectedFork`。目前 `IsEIP155`、`IsEIP2929`、`IsEIP4762` 與 `IsPetersburg` 是 Frontier
fingerprint 的 no-allocation fields；`IsUBT` 必須報錯並呈現 Cancun fingerprint。

EIP-8024 dynamic opcode family 的 membership 與 activation 由
`EVMUpstreamSemanticsPolicy.def` 宣告；`EVMEIP8024Immediates.def` 仍是 single/pair 各 byte
immediate semantics 的唯一 authority，其 inventory 都明確分類全部 256 個 byte。production 直接
查表；live audit 用 `go -overlay` 向 `core/vm` 虛擬注入 wrapper，取得真正的 private
`operation.execute` handler，並針對每個 active table/family 執行 `DUPN`、`SWAPN` 與
`EXCHANGE` 的 `3x256` candidates 加 `3 missing-operand cases`。測試核對 acceptance、PC
delta、marker 推導的 operand/stack mutation、valid case 的精確 underflow，以及缺 operand 時的
`0x00`；Python 對照同一 `.def`，不重述公式。

`EVM_HARDFORK_LATEST` 只有一個 canonical target；封閉的 `EVMUpstreamForkAliases.def` 將 Prague
映射至 Pectra，將 Osaka 與 BPO1 至 BPO5 映射至 Fusaka，而
Paris/Shanghai/Cancun/Amsterdam/Bogota 映射至自身。未知名稱封閉失敗。單次 audit 記錄的
`audit_unix_time` 同時驅動 `MainnetChainConfig.LatestFork(time)`（必須等於 NeverD latest）與
`LatestFork(max uint64)` 的 alias/已 probe canonical fork 檢查。probe 列舉真實的
`canonical fork jump tables` 與 `mainnet active/scheduled jump tables`，逐 table 完整比較，並
明確記錄 dynamic family 或 fork 的 `inactive` 狀態。僅取得部分 table、family 或 probe 的
`partial` result 不會被接受，而會封閉失敗。manifest 固定
`authority=official-fresh-fetch`、官方 URL、要求的 `HEAD` 與 SHA；public
CLI 沒有 remote/ref/toolchain bypass，probe 使用 `GOTOOLCHAIN=local`。

Go request/response 與 Python controller 會在配置惡意 metadata 前執行
`input/collection/string hard limits`，超限 input、array 或 string 均封閉失敗。兩者還會獨立執行
`bounded diagnostic output`：過長 display 包含 full-content `digest` 與
`explicit truncated marker`。每條 command 都有 bounded child output 與共用 deadline；timeout
或 output-limit 違規會終止整個 `process group` 及其後代 process tree，並排空 pipe。所有
`.def parser` 都會拒絕 unparsed、unknown、duplicate、missing、out-of-range entry 並封閉失敗。

目前 schema-3 live receipt 記錄 `schema_version=3`、`audit_unix_time=1787534659`、
`authority=official-fresh-fetch`、`remote=https://github.com/ethereum/go-ethereum.git`、
`ref=HEAD`、revision `02b73d4ea7181464175e0a6cbecc0a3a2655a562`、本機 `Go 1.24.0`、
`stack_limit=1024` 與 `diagnostics=[]`。它涵蓋 `21 fork tables` 與 `20 Rules probes`，分類為
`15 mapped/4 no-op/1 expected-error`。兩筆 `mainnet active/scheduled` record 都回報
`upstream BPO2`，由封閉 mapping 對應至 `NeverD Fusaka`。EIP-8024 有 `23 table targets`，其中
只有 `Amsterdam/Bogota` 為 active，產生 `1536 candidate executions` 與
`6 missing-operand cases`。`three handler symbols` 在兩個 active target 間一致。Python audit 為
`67/67`，`C++ Opcode 10/10`。macOS 真實執行在 `sandbox-exec` 下成功，最後的 `go run` 保持
offline；Linux workflow 強制 `bubblewrap`。

所有 Go stage——`go env`、`go mod init`、`go mod edit`、`go mod tidy`、
`go mod download` 與 `go run`——都必須通過 `capability-root` filesystem sandbox。其 read
capability 僅包含 private probe、fresh geth、已驗證的 `resolved GOROOT` 與精確所需的 system
runtime root；只有隔離的 environment root 可寫。network 僅授予需要它的 dependency stage，
final run 保持 offline。test 會在 `host HOME/workspace` 放置 sentinel，要求存取遭拒，且任何
output 都不得含有其內容。Linux 驗證同構的 `bubblewrap` policy，且不使用 `/` broad bind。

```bash
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

目前 CMake 註冊的 11 個 EVM 測試 target 為：

```text
NeverDEVMOpcodeTests
NeverDEVMBytecodeTests
NeverDEVMLoaderTests
NeverDEVMABITests
NeverDEVMAnalyzerTests
NeverDEVMDecoderPropertyTests
NeverDEVMProxyTests
NeverDEVMCallTests
NeverDEVMSemanticTests
NeverDEVMEmitterTests
NeverDEVMIntegrationTests
```

`NeverDEVMDecoderPropertyTests` 會在每個改變 decoder 的 fork 上窮舉所有雙位元組輸入，
比較完整 decode 與精確 `JUMPDEST` boundary，並以長度受限的確定性惡意輸入覆蓋所有 fork。

修改 EVM control flow 時，先執行 fixed-point 與 height-domain contract：

```bash
cmake --build build --target NeverDEVMAnalyzerTests --parallel 4
build/bin/NeverDEVMAnalyzerTests \
  --gtest_filter='EVMAnalyzer.StackHeightDomain*:EVMAnalyzer.WholeProgram*'
```

這些案例涵蓋跨基本塊 internal return、有限 multi-target merge、loop convergence、
deterministic edge ordering、path-sensitive whole-stack lane、correlation preservation、
unknown jump、exact invalid target，以及包含 `MaxAbstractInstructionTransfers` 的
fail-loud budget。strict 僅在已證明 `Reachable` 的 lane 拒絕 unknown 或 fork-inactive
opcode；`MayReachable` 只保留 CFG candidate，不能產生確定語意。接著應執行全部 11 個 EVM 測試
target 與線上 upstream audit；CFG 修改仍可能影響 emitter 與 integration。

修改 MedIR/HighIR dataflow 時，另需執行 constant-phi、selector、typed-operand、
malformed-graph 與 deep-chain contract：

```bash
build/bin/NeverDEVMAnalyzerTests \
  --gtest_filter='EVMAnalyzer.MediumIR*:EVMAnalyzer.HighIR*:EVMAnalyzer.*Selector*:EVMAnalyzer.*MedIR*:EVMAnalyzer.RecoversStorageAndEventFactsFromTypedOperands:EVMAnalyzer.RecoversComputedCalldataArgumentOffset:EVMAnalyzer.*Return*:EVMAnalyzer.*Receive*'
```

這些案例驗證相同與衝突的 cyclic phi、不相鄰及跨基本塊的 selector expression、等式兩種
operand order、exact ABI width check、typed storage/event/calldata operand、只由 root lane
沿 dispatcher mismatch edge 復原 selector/receive/fallback、共享 selector 的 standard
ambiguity、逐標準 `KnownFunctionVariantInfo` 選擇，以及僅在所有已證明可達的成功終態
return shape 一致時輸出 return list。亦涵蓋 malformed MedIR 的 deterministic handling
與深層 iterative producer walk。

## fixture 如何產生

### Lift 與格式 fixture

`unittests/lift/CMakeLists.txt` 在建置期間跨目標編譯 C 與組合語言原始碼。Clang
target triple 產生 x86-64、i386、AArch64、ARM32 ELF 物件、PE/COFF 物件與
已連結映像，以及 PIC/no-PIC Mach-O i386 物件。存在 LLD 時，選定物件還會連結為
patch 測試所需的可執行檔。`NeverDLiftTests` 依賴 `lift-test-objects` 目標，
因此正常建置該測試二進位會更新產生的 fixture。

多數 lift 測試使用 `NeverDLiftFixture.h` 呼叫建置出的 `neverd` CLI，並檢查
LowIR、MedIR、HighIR、LLVM IR、產生的 C 或重寫後的二進位。聚焦手動實驗可用
`NEVERD` 環境變數覆寫 CLI 路徑；一般 CTest 執行使用 CMake 內嵌的可執行檔。

### 記憶體安全 fixture

`unittests/safety/fixtures/binaries` 檢入了 x86-64 與 AArch64 的 PE、ELF、
Mach-O 映像，以及各格式對應的 PDB 或 dSYM 伴生檔，每個映像還附帶一份連結器
MAP。MAP 是被 strip 的建置唯一還會留下的身分資訊，因此每個單元還會明確指定
MAP 再分析一次，用來釘住在既無型別也無原始碼行號時結論還能說什麼。
`NeverDSafetyIntegrationTests` 在每台主機上執行全部六個單元；任何必需映像或
伴生檔缺失都會在設定階段失敗，測試不存在依宿主工具鏈跳過的路徑。

六個等價二進位來自同一個原始檔。`make` 只重建宿主原生 smoke fixture；完整
矩陣用：

```bash
make -C unittests/safety/fixtures matrix
```

完整重建需要 Clang 的 Linux／Windows 交叉目標、LLD COFF 工具、兩個 Darwin
架構與 `dsymutil`。規則會重新映射除錯路徑並關閉 CodeView 命令列記錄，避免
檢入的伴生檔捕捉開發者工作區絕對路徑。

### Windows 例外重建

修改 Windows 表格驅動例外時，既要測試表示層，也要對已連結 PE 執行 patch 測試。
下列聚焦 lift-suite 篩選器涵蓋正規化 unwind/SEH/C++ 模型、損壞輸入處理、
例外 CFG 邊、HighIR、LLVM WinEH 產生、例外目錄替換，以及 Guard CF/EH
continuation 重建：

```bash
cmake --build build --target NeverDLiftTests --parallel 4
build/bin/NeverDLiftTests \
  --gtest_filter='COFFException*:*PatchCOFF_X64.ReconstructsGuardedSEHAndContinuationTable:*PatchCOFF_X64.ReconstructsNativeFH3StateGraph:*PatchCOFF_X64.RejectsInteriorExceptionDirectoryPadding:*PatchCOFF_X64.RebuildsSortedExceptionDirectoryInAppendedSection'
```

受保護的 x64 組合語言 fixture 需要 Clang Windows target 與 `lld-link`；其 CMake
連結使用 `/guard:cf` 與 `/guard:ehcont`。因缺少交叉連結器而 skip，不能作為
final-image 路徑的有效證據。整合案例通過後，才證明重寫後的 PE 可以重新載入，
且 runtime-function、unwind、load-config、Guard CF 與 Guard EH continuation
表維持排序、由檔案承載，並只指向可執行目標。

已連結的 FH3 fixture 獨立涵蓋原生 C++ closure：固定狀態表、HighC 註解、
personality 保留、產生的 catch 目標，以及重新載入後的 IP-to-state 圖。

分析/原生支援矩陣與 fail-closed patch 契約請見
[Windows 例外重建](windows-exception-reconstruction.md)。

### 語言例外模型

除 Windows 表模型以外的一切都集中在一個聚焦 target 中。
`NeverDLanguageEHTests` 涵蓋 DWARF 框架鏈、Itanium 語言特定資料區、ARM EHABI、
Darwin compact unwind、Go 執行期框架中繼資料、Rust panic 機制，以及三種
Objective-C 執行期：

```bash
cmake --build build --target NeverDLanguageEHTests --parallel 4
build/bin/NeverDLanguageEHTests --gtest_filter='ObjC*'
```

本套件中的表是逐位元組手工組裝而非編譯出來的，因為其中大多數要驗證的組合
沒有任何單一工具鏈會同時產出。Objective-C 是最典型的例子：三種執行期都發出
Itanium LSDA，差別只在型別表槽位裡放什麼——而這個差別是徹底的，不是程度問題。
Apple 的槽位指向 `objc_typeinfo`，其前兩個欄位刻意模仿 `std::type_info`；
GNUstep 的 Objective-C++ 槽位指向真正的 `std::type_info` 子類別；GNU 執行期的
槽位根本不是指標，而是類別名字串本身。把一種執行期的約定套到另一種的表上
不會報錯，只會報出一個從別的東西中間讀出來的類別名——所以在讀任何槽位之前，
先由框架的 personality 確定執行期。

同一套件還釘住兩個容易混為一談、但混淆即錯誤的區分。`@catch(id)` 與
`@catch(...)` 是不同的處理器——前者接收任意 Objective-C 物件，並放外來例外
從旁邊繼續傳播——而每種執行期對兩者的拼寫都不同，所以把兩者都報成 catch-all
的解碼器，等於給那些本會飛過去的例外安上了處理器。另外，setjmp/longjmp 的
call-site 表索引的是呼叫點序號而不是位址，因此沒能認出某個 SJLJ personality
的讀取器不會報錯，而是會憑空造出程式從未指定過的保護區間和 landing pad。

認出這種形式，和拒絕解碼它，是兩回事。一條 SJLJ 條目是一對 ULEB128 值——
一個派發選擇子和一個動作偏移——而這個動作偏移在此處的含義與位址形式中完全
一致，所以動作鏈、catch 型別、例外規格，全都能從一張根本不指名任何程式碼的
表裡讀出來。唯一讀不出的是每條條目守護的區間，因為說明它的是函式自己對
call-site 槽位的寫入，而不是表裡的任何東西。該套件還釘住了此處唯一不可信的
那個位元組：GCC 把 call-site 編碼寫成 `DW_EH_PE_uleb128`，LLVM 寫成
`DW_EH_PE_udata4`，兩者隨後都照樣發射 ULEB128，而沒有任何 personality 會去
讀它——所以解碼器也不許讀。

personality 身分同樣在這裡釘住，因為它決定了上面每張表該怎麼讀。GNAT 用
GCC 給每個前端的那三種拼法命名自己的常式——`_v0`、`_sj0`、`_seh0`——並且在
Windows 上註冊一個符號卻轉發到另一個，所以這四種拼法都必須落到 Ada 上。D
則是鏡像的情形：三個編譯器，同一個常式的三個名字，背後是同一套表。

### Unicorn 差分往返

語意 fixture 測試行為而非文字形狀：

1. 撰寫小型 C/組合語言案例，或建構 LLVM IR。
2. 使用 Clang/LLVM 為要求的目標編譯。
3. 在 Unicorn 中執行原始機器碼，並擷取預期回傳值或 fixture 定義的其他狀態。
4. 透過 NeverD 載入並提升，發射 LLVM IR，再把結果編譯回機器碼。
5. 以相同 ABI、輸入、記憶體配置與 CPU 模型執行重新產生的程式碼。
6. 比較可觀察結果。

主要實作位於
[`SemanticRoundTripFixture.h`](../../unittests/semantic/SemanticRoundTripFixture.h)。
patch-full fixture 使用 `Codegen::compileForRewrite`（與 patch 操作相同的重寫
backend），接著在完整 4×3 ISA/格式網格中比較基準與轉換後程式碼。

確定性的 NeverD 語意失敗應成為失敗測試。略過只適用於明確的外部能力邊界，並應
閱讀 skip 原因：缺少跨目標 linker 的綠色摘要不能證明該格式路徑實際執行。

### EVM 差分後端

EVM interpreter test 提供確定性 256 位元 oracle。emitter suite 直接編譯執行生成
LLVM，以 Clang lower 生成 C23 並在同一 host harness 執行；安裝 `solc`、`anvil`、
`cast` 與 `jq` 後，亦將 generated Solidity harness 部署至本機 Anvil。測試比較
status、storage 與 instruction trace count。獨立 raw-bytecode corpus 直接於 Anvil
native EVM 執行 pre-Fusaka scalar ALU、calldata/memory copy、重疊 `MCOPY`、Keccak
與 return data。

interpreter 在任何 opcode-specific side effect 前執行 typed stack preflight；
`EVMForkSemantics.def` 規定 byte `0x44` 在 Paris 前是 `DIFFICULTY`、自 Paris 起是
`PREVRANDAO`。`REVERT`、fault、step limit 與 resource exhaustion 均回滾 transaction
state；allocation failure 標為 `ExecutionFaultKind::ResourceExhausted`，若連 entry
snapshot 都無法建立，`HasPersistentStateSnapshot` 為 false，結果不可 commit。

### EVM public boundary 與 budget regression

public API test 會分別變造 canonical
`Code`/`Fork`/`Instructions`/`JumpDestinations`，以及每個 LowIR table、range、ID、lane 與
edge reference。`execute` 必須在 instruction lookup 前回傳 `llvm::Error`；
`lowerToMedIR` 必須在建立 index 或按輸入規模配置輸出前，拒絕完整結構非法或超 budget 的
LowIR。`lowerToMedIR` test 亦強制 option validation、resource validation、structure validation
的順序，並要求它們先於逐 field `canonical decode replay` 與
`lowerCanonicalLowToMedIR`。public HighIR recovery 會 replay 驗證外部 LowIR/MedIR；僅
`analyze` 可對自己持有的 canonical IR 使用 `lowerCanonicalLowToMedIR` 與
`recoverCanonicalHighIR`，既避免 recursive/duplicate replay，亦持續強制所有 HighIR
option/resource budget。interpreter 隨後對 `EVMInterpreterLimits.def` 宣告的所有上限進行 exact-boundary 與
+1 test：`MaxSteps` 保持專用 `StepLimit`；`MaxMemoryBytes`、`MaxTraceEntries`、
`MaxLogEntries`、aggregate `MaxLogDataBytes` 與 runtime `MaxPersistentStateEntries` 耗盡
皆回傳 `ResourceExhausted` 並 rollback transaction effect。初始 aggregate
`MaxHostReturnDataBytes` 或 persistent state 過大是 API error。test 亦覆蓋 return-data
`ArrayRef` view 與排序表 `lower_bound` lookup，不需複製 buffer 或建立 PC map。初始
`MaxCalldataBytes`、橫跨 `BlockHashes`/`Balances`/`CodeHashes`/`ExternalCode`/`BlobHashes` 的
aggregate `MaxHostEnvironmentEntries`，以及 aggregate `MaxExternalCodeBytes` 同樣是 API error。
`const execute preflight` 會在複製 environment、snapshot 或 result 前拒絕它們。

獨立的 LowIR boundary test 覆蓋 aggregate diagnostic limit `MaxLowDiagnostics` 與
`MaxLowDiagnosticBytes`，驗證 linear decode/CFG construction 按 exact count/final bytes 預先
計費並拒絕零上限。
HighIR safety test 覆蓋按 lane 排序的 `Any/Exact/Excluded` domain、equality
match/exclusion、raw `XOR(selector, constant)` 的 false-edge match 與 true-edge mismatch、
zero word/calldata size/call value 的逐 edge 精化，以及 unknown condition 的 fail-closed 行為。
測試另含 `EQ` 與 `raw XOR` 兩類 back-jump regression，確保 `arguments`、`mutability`、
`return shape`、`region` 不受另一個 function 污染。
exact-boundary 與 -1 test 覆蓋 `EVMAnalysisLimits.def` 中的
`MaxHighDispatchCandidates`、aggregate
`MaxHighRecoveredArguments`、
`MaxHighDiagnostics`、`MaxHighDiagnosticBytes`、`MaxHighReferenceVisits`、
`MaxHighMemoryTransferCells` 與 `MaxHighMemoryValueVisits`；所有 output diagnostic（包含固定
malformed diagnostic）都必須在配置前計入 count 與最終 bytes。LowIR 與 HighIR diagnostic
budget 會獨立測試；建立 default root CFG region 時必須在 reserve 或複製 block-PC 清單前計入
`MaxHighRegionBlockReferences`。
外部 CALL/CREATE 結果會作為 nondeterministic host outcome 探索兩條精確 CFG edge，因此保留
ERC-1167 fallback 復原；無法讀取的 selector 條件仍是 Unknown，不能製造 fallback 或 function
fact。

control-flow test 從 `EVMLowFaultKinds.def` 取得 `InvalidJumpDestination`，並用於
`end-of-code JUMPI`：target 無效且 condition 確定為 true 時沒有 successful tail，屬於 definite
fault；condition 確定為 false 時成功；condition 未知時保留可能成功的 false path，不把整條 lane
標為 definite fault。

ABI test 在 exact limit 與 +1 驗證 `EVMABIParserLimits.def` 的 grammar boundary，以及
`EVMABITableLimits.def` 的 public table cardinality/text boundary；亦拒絕非法
kind/standard/evidence enum、錯配 metadata、noncanonical signature/return list、錯誤標為
independent 的 shared selector、dangling/duplicate variant，以及非 word width 的 event-topic
`APInt`，再進入 indexed selector 或 sorted topic lookup。

`NeverDEVMOpcodeTests` 亦約束 metadata architecture：每個已配置 opcode 於 byte encoding
與 typed value 間 roundtrip，測試 family helper boundary 和 hardfork alias，完整 stack
contract 與 host argument maximum 保持推導而不在 backend 重複。

### Solana SBF 差分後端

SBF 中繼資料測試會驗證每個版本特性、操作碼衝突邊界、Murmur3 syscall hash、重定位、ELF machine、暫存器和 VM 位址常數。Loader fixture 不依賴 vendored 二進位，直接產生舊式 v0-v2 section 配置和無 section 的嚴格 v3/v4 program-header 配置。

`NeverDSBFISAConformanceTests` 依 v0-v4 的每個版本，將每一種 byte encoding
與獨立稽核的 typed manifest 比對。`NeverDSBFExternalOracleTests` 接著把 activation
與 boundary 決策和另外建置的官方 Anza 程序比較。
`NeverDSBFUpstreamConformanceTests` 為固定 Anza revision 中的全部 23 個 ELF
指定明確結果。

`NeverDSBFSemanticTests` 直接執行已驗證的指令位元組而不取用 MedIR，因此修改或破壞正規化 IR 不會讓來源 oracle 與後端意外達成一致。涵蓋範圍包括非單調的 v2 語意、記憶體、syscall、內部呼叫框架、fault、trace 和資源限制。LLVM module 會被驗證；產生的 C 以 warnings-as-errors 編譯，Rust 使用 `-D warnings`。公共 API 測試從產生的嚴格 SBF ELF 出發，走過所有 IR 階段、反組譯、CFG、中繼資料、LLVM、C 與 Rust。

## 一次性目標

自訂目標會建置相依，再以主機 CPU 推導的平行度執行 CTest：

| CMake 目標 | 選擇範圍 |
|------------|----------|
| `check-neverd` | 所有已註冊測試 |
| `check-neverd-semantic` | 僅 `NeverDSemanticTests` |
| `check-neverd-sbf` | 所有 `NeverDSBF*Tests` 目標/案例 |
| `check-neverd-patch-full` | 僅 `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | 僅 `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | 僅 `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | 僅 `NeverDTwoTableXformTests` |

```bash
cmake --build build-release --target check-neverd
cmake --build build-release --target check-neverd-semantic
cmake --build build-release --target check-neverd-sbf
```

`NeverDIndCallXformTests` 與 `NeverDAvxUpperXformTests` 目前沒有
`check-neverd-*` 便利目標；請依下文先建置，再以標籤選擇。
`check-neverd-semantic` 也不包含個別的轉換或 patch-full 二進位；完整彙總應使用
`check-neverd`。

## 增量 CTest 工作流程

先建置所屬可執行檔，再選擇其標籤。這可避免重新連結無關的大型語意目標。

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

# 所有聚焦的 EVM 目標/案例
cmake --build build-release --target \
  NeverDEVMOpcodeTests NeverDEVMBytecodeTests NeverDEVMLoaderTests \
  NeverDEVMABITests NeverDEVMAnalyzerTests NeverDEVMDecoderPropertyTests \
  NeverDEVMProxyTests NeverDEVMCallTests NeverDEVMSemanticTests \
  NeverDEVMEmitterTests \
  NeverDEVMIntegrationTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4

# 所有聚焦的 Solana SBF 目標/案例
cmake --build build-release --target check-neverd-sbf --parallel 4
```

使用 GoogleTest 衍生的 CTest 名稱執行單一迴歸：

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

常用選擇器：

| 命令 | 用途 |
|------|------|
| `ctest --test-dir build-release -N` | 列出已發現案例而不執行 |
| `ctest --test-dir build-release -L '<regex>'` | 選擇測試二進位標籤 |
| `ctest --test-dir build-release -R '<regex>'` | 選擇案例名稱 |
| `ctest --test-dir build-release --output-on-failure` | 只為失敗顯示診斷 |
| `ctest --test-dir build-release --stop-on-failure` | 第一個失敗後停止 |
| `ctest --test-dir build-release --parallel 4` | 最多平行執行四個案例 |

GoogleTest 發現使用 `DISCOVERY_MODE PRE_TEST`，因此 CTest 列舉前必須存在對應測試
二進位。每案例 timeout 與獨立發現 timeout 定義在 `cmake/AddNeverD.cmake`，
只有存在量測到的重型案例時才應放寬。

## 哪些測試應隨程式碼變更？

| 變更區域 | 從這裡開始 | 接著考慮 |
|----------|------------|----------|
| 架構 lifter 或 decode | `NeverDLiftTests` 中的命名案例 | 對應 ISA 語意往返 |
| LowIR CFG、函式偵測、跳躍表 | Lift CFG/switch 案例 | `NeverDSwitchXformTests`、`NeverDCFGLoopXformTests` 或 `NeverDTwoTableXformTests` |
| MedIR、ABI、旗標、型別、SSA | MedIR/呼叫慣例 lift 案例 | 跨 ISA 的 `NeverDSemanticTests` 案例 |
| HighIR 或結構化 C | HighIR/decompile 案例 | `NeverDCFGLoopXformTests` 與產生 C 編譯檢查 |
| PE/ELF/Mach-O loader 或輸入重定位 | 對應的 `unittests/lift` 格式 fixture | 該單元格的全階段載入/反編譯測試 |
| 重寫 codegen 或輸出重定位 | `RewriteCodegenRTTests` 案例 | `NeverDPatchFullTests` 與存在時的已連結 patch fixture |
| patch 使用的 LLVM IR 轉換 | 聚焦轉換二進位 | `NeverDPatchFullTests` 組合 pass 網格 |
| C API 或 CLI | 直接 SDK/query 測試與 `unittests/semantic/CLIEndToEndTests.cpp` | 相關 pipeline/格式套件 |
| EVM loader、opcode、IR 或 backend | 最小的所屬 `NeverDEVM*Tests` 目標 | 所有 EVM 目標，以及產生 C/Solidity 的編譯檢查 |
| SBF loader、ISA、IR 或後端 | 最小的所屬 `NeverDSBF*Tests` 目標 | 所有 SBF 目標，以及產生 C/Rust 的編譯檢查 |
| Libc 辨識 | `NeverDLibCTests` | 行為變更時的語意 call/ABI 案例 |
| 堆積生命週期稽核或拷貝越界獵取 | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` 的全部六個單元 |
| 行程執行或 quoting | `NeverDTestProcessTests` | 每個支援主機上的一個受影響 CLI/語意案例 |

測試應在最低穩定邊界表達契約。LowIR 形狀測試適合歸因至 lifter；若兩種看似
合理的 IR 形狀可能行為不同，則必須使用語意往返。若小型 opcode、CFG 或可觀察狀態
斷言已足夠，應避免儲存整個函式的 golden dump。

## 與 CI 的關係

CI 在 Linux、macOS 和 Windows 上以 Release 開啟測試建置，先稽核發現的測試清單，
再套用平台特定標籤排除。設定定義於 `.github/workflows/ci.yml` 與
`scripts/audit_ci_test_inventory.py`。每個矩陣主機都必須包含 `NeverDSafetyTests`
與 `NeverDSafetyIntegrationTests`，而且每次都讀取同一組已檢入的 PE、ELF、Mach-O × x86-64、AArch64 fixture。由於沒有單一矩陣 shard 代表所有昂貴套件，當機器具備全部跨目標工具時，本機 `check-neverd` 仍是最清楚的完整合併前訊號。

## 目前 Solana SBF 一致性與 sanitizer profile

本節的目前清單取代上方較短的 SBF 清單。source differential suite 除 clang 外還
需要 `rustc`；compiler skip 代表 coverage 缺失。完整 aggregate 包含
`NeverDSBFProgramImageTests`、`NeverDSBFMalformedCorpusTests`、
`NeverDSBFISAConformanceTests`、`NeverDSBFUpstreamConformanceTests`、
`NeverDSBFLLVMDifferentialTests`、`NeverDSBFSourceDifferentialTests`，以及 metadata、
loader、analyzer、semantic、emitter、integration target。integrated profile 記錄
命名 target 與結果，不固定快速變動的匯總 case 數。

sanitizer profile 分開建置於 `build-sbf-asan-ubsan`。按 revision 鎖定的 prebuilt
package 已包含必要的 fork-only header，因此 integration 也在同一個 fail-fast
ASan/UBSan profile 中執行。

```bash
cmake --build build-sbf-asan-ubsan --parallel 4 --target \
  NeverDSBFMetadataTests NeverDSBFProgramImageTests NeverDSBFLoaderTests \
  NeverDSBFAnalyzerTests NeverDSBFISAConformanceTests \
  NeverDSBFVerifierTests NeverDSBFAgaveConformanceTests \
  NeverDSBFSemanticTests NeverDSBFEmitterTests NeverDSBFLLVMEmitterTests \
  NeverDSBFLLVMDifferentialTests NeverDSBFSourceDifferentialTests \
  NeverDSBFMalformedCorpusTests NeverDSBFUpstreamConformanceTests \
  NeverDSBFSolanaModelTests NeverDSBFIntegrationTests

ASAN_OPTIONS=abort_on_error=1:detect_leaks=0:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
NEVERD_SBPF_ROOT=/path/to/sbpf \
NEVERD_AGAVE_CONFORMANCE_ROOT=/path/to/firedancer-test-vectors \
NEVERD_AGAVE_CONFORMANCE_REVISION=68bb4af40235562e8852fa23d5727e49c2a0b862 \
ctest --test-dir build-sbf-asan-ubsan --output-on-failure --parallel 4 \
  -L '^NeverDSBF'
```

### 固定的 SBF 證據快照（2026-08-24）

gate 將 Anza `sbpf` 固定於
`2510663bb8d894e8e3094be351e4bb4b604f1f84`、Agave 固定於
`ef210d67f2fabeee1730498188fa78854260c679`、Solana SDK 固定於
`122f32e571ce39face4beffaccea733e37c207fd`。官方 ELF manifest 全部 23/23 通過；
`NeverDSBFExternalOracleTests` 經 `SBFOfficialOracleProtocol.def` 與
`SBFOfficialVerifierCases.def` 與 `SBFOfficialExecutionConstants.def` 對照
1,411 個 opcode/verifier boundary case。
`SBFOfficialELFMutations.def` 是畸形 ELF 的 table-driven contract；總數仍會演進，
因此不固定。
另有獨立的 `41-case strict ELF differential`，將完整 strict-v3 mutation matrix 送入
官方 `verify-elf-batch` 與 NeverD；這 41 個 case 不計入 1,411 總數。
`NeverDSBFAgaveConformanceTests` 驗證 Firedancer test-vectors 的
`68bb4af40235562e8852fa23d5727e49c2a0b862`，比對全部 1,955 `sol_compat_elf_loader_v1` 個 loader fixture
（接受 1,399、拒絕 556），並針對每個接受的 ELF 比較 `entry_pc`、`text_off`、`text_cnt`、
`rodata_hash` 與 `calldests_hash`。此 gate 不執行後續 instruction verifier。

額外的官方執行矩陣分開統計：恰有 508 個 active `(Version,Opcode)` case，另有
58 個 boundary case，共 566 個 exact execution case。它既不取代、也不計入
1,411 個 verifier probe 或 `41-case strict ELF differential`。
Linux Release CI 使用 `--print-pinned-revision`、`--print-test-vectors-revision` 與
`--print-toolchain`，並匯出 `NEVERD_SBPF_ORACLE` 和
`NEVERD_AGAVE_CONFORMANCE_ROOT`，因此兩個 external gate 都強制執行；一般本機執行
未提供明確 oracle/corpus env 時仍會發現 case，但允許 skip。

`SBF_RUNTIME_VERSION` 讓 `RuntimeVersionPolicy::ChainProfile` 依歷史 cluster/slot
計算：官方 feature account activation 使最大 ISA 由 V0 依序推進至 V1、V2、V3；
目前仍為 V3。明確 v4 使用 `RuntimeVersionPolicy::UpstreamToolchain` 做 offline 分析。
目前 10 MiB 上限精確為
`10'485'760` byte；65,536 僅是歷史 provenance/test。`SBFFaultCodes.def` 固定
execution fault 的穩定值；`SBFSourceStatuses.def` 獨立擁有 generated-source ABI。

10,000 規模 fixture 守護 worklist、function ownership 與 multi-latch，不固定特定機器
的耗時。cluster/account/slot row 支援 `RPC activation audit`，一般測試仍保持
deterministic 與 offline。

## Android 類別清單效能

在量測 `neverd mobile INPUT --list-classes` 前，以 Release 建置 `NeverDMobileTests` 並執行其標籤。
讀取器測試涵蓋稀疏中繼資料、Unicode、無效參照、不支援的方法本體、校驗和及預算；
封存測試區分完整擷取與選定內容查詢。CLI 測試檢查前綴篩選、JSON 範圍、既有輸出保護及 multidex 失敗原子性。

獨立的樣本／量測工具在接受計時樣本前，會驗證每個程序的完整描述符清單：

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

每次執行使用新的輸出目錄。`--generate-only` 只寫入樣本和 manifest，不計時。
`--workload` 為選用的 `--peer-command 'tool {input} {prefix}'` 選擇共用輸入類型；
輸入準備不計入命令時間。報告保留雜湊、命令、所有新程序樣本、暖快取假設，以及在具有 GNU time
的 Linux 上的最大子程序 RSS。該 RSS 不是多程序工具的合計尖峰。合成 APK 是查詢容器，不是可安裝的應用程式。
清單速度不能證明參照搜尋速度或 Java 還原品質。

混合核心 CPU 上，將量測工具及其繼承的子程序綁定至同一個允許的 CPU（例如 Linux 的
`taskset -c 4 python3 ...`），避免混合效能核心與效率核心。報告會記錄繼承的 CPU 親和性。

## Android 程式碼參照效能

參照查詢與還原讀取器共用指令邊界和程式碼驗證。修改此邊界後應執行行動測試套件。
讀取器測試涵蓋運算元池種類、比對模式、方法歸屬與共用程式碼、看似參照的 payload／立即值、
格式錯誤輸入及資源限制。共用除錯資料流須依每個所屬本體的框架、範圍和參數檢查。
儲存上限測試應同時保留大型成員清單及密集分支本體；持久索引和暫時容器擴充的生命週期不同。
另須檢查重新排序和重疊項目、寬度相同但原型不相容的共用程式碼、未對齊輸入儲存，以及跨越搜尋區塊邊界的子字串。
私有解碼資料的效能變更必須保留完整的具所有權還原模型及參照出現多重集合，包括不支援還原中繼資料時的失敗行為。
請區分獨立產生的預期結果與真實輸入上的跨工具一致性。

獨立參照量測工具在產生指令時記錄預期出現位置。每次量測都檢查完整方法身分、以 code unit
計算的 PC、opcode、目標身分、UTF-16 單位和重複次數，並檢查獨立預期的 NeverD 覆蓋計數及 `code_scan_complete`：

```sh
NEVERD_REFERENCE_TEST_BINARY="$PWD/build-release/bin/neverd" \
  python3 -m unittest scripts.tests.test_benchmark_mobile_references -v
python3 scripts/benchmark_mobile_references.py \
  --output-dir /tmp/neverd-reference-benchmark \
  --class-count 500 --methods-per-class 64 --matching-methods 2 \
  --dex-count 3 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

使用 `--kind` 和 `--workload` 選擇案例。`--extra-strings 65536` 測試實際的 32 位元字串索引。
預設啟用 payload 誘餌；`--no-payload-lookalikes` 保留相同配置和真實參照，只替換誘餌 payload 值，
供共同輸入比較使用。正確性和計時結果都要保留。若查詢回傳假的 payload 參照或漏掉真實參照，驗證失敗且計時不被接受。

選用的 `--peer-command` 接受含 `{input}`、`{kind}` 和 `{query}` 的 argv 範本。
若其他工具語義不同，須明確調整查詢語法並比較完整出現多重集合。報告保留其宣告的驗證範圍，不宣稱完整程式碼掃描。
清單基準的全新目錄、CPU 親和性、新程序、暖快取及 RSS 限定同樣適用。
除非 `NEVERD_REFERENCE_TEST_BINARY` 指向已建置的可執行檔，否則選用 CLI 單元測試會略過；請報告該略過情況。

## 行動 SDK 匯出證據

手動工作流程 `Mobile SDK Export Evidence` 針對固定的 Xcode SDK 執行 `collect_mobile_ios_sdk_declarations.py --exports-only`。它原樣保留 iOS 實機與模擬器 SDK 的 Foundation、CoreFoundation、UIKit 連結器映射，並記錄目標、SDK 版本、SDK 設定雜湊、檔案大小及 SHA-256。一般宣告收集器也會保留這些映射。檔案缺失、為空、超出大小限制或位於 SDK 外部時，收集失敗，並保留已完成的證據。連結器映射提供符號匯出證據，不能證明呼叫 ABI 或方法復原成功。

## 行動端 Swift String ABI 證據

手動工作流程 `Mobile Swift String ABI Evidence` 使用 Xcode 26.5，為 arm64 iOS 裝置與模擬器編譯固定的 Swift 相等、排序比較探針及 C `swiftcall` 探針。`collect_mobile_swift_string_abi.py` 保存原始碼、LLVM IR、組合語言、編譯器身分、SDK 設定與 `libswiftCore.tbd` 及其雜湊。兩種語言都必須顯示精確比較匯入採用五個參數並傳回 `i1`；C 必須將該結果明確擴充為一位元組。目標或簽章不符、命令失敗及逾時均保留部分證據並令採集失敗。這些編譯器證據不會安裝執行階段宣告，也不證明方法已還原。可在無 SDK 環境執行 `python3 -m unittest scripts.tests.test_mobile_swift_string_abi` 驗證採集器。

## 模組化 MBA 簡化

`SymSimplifyFinite.*` 涵蓋 8 至 512 位元的完整兩值域片段、共用用途下的收益計算、所有支援且可能產生 poison 的註記、獨立 volatile 讀取與 freeze、明確的 undef/poison、深層迭代走訪、預算及混淆標記。原始與簡化後的 IR 在 O0/O2 下執行，針對所有位元組輸入和隨機全寬輸入與獨立判定程式比較。轉譯物件測試要求不同有限值預算具有不同快取識別。

合併值域測試涵蓋 8–512 位元巢狀選擇、菱形 PHI 與複製循環；衝突回邊、未定義條件、無來源分量、獨立 PHI/freeze 觀測及帶標記產生節點的保留；以及精確的節點、邊與工作量邊界。O0/O2 執行 oracle 窮盡所有位元組輸入對，並改變完整位寬的運算元，驗證選擇、匯合及有界狀態循環。

兩值測試亦涵蓋 8–512 位元巢狀合取遮罩、運算元交換、OR/undef 拒絕、有界深層發現、獨立工作計費與混淆標記策略，以及首次改寫的精確預算邊界。執行 oracle 窮盡所有位元組輸入對，並改變無關的 64 位元資料，在 O0/O2 對照原始與化簡 IR。

`SymSimplifyPredicates.*` 窮舉四位元偏移、符號和輸入，檢查布林區間組合與不連續集合，並在 O0/O2 執行獨立的位元組及全寬 oracle。涵蓋 poison 註記、合流點隱藏的未定義輸入、獨立讀取/freeze、保留的迴圈 PHI、共享用途收益、累計預算、高扇出、遞迴上限和混淆標記。轉譯物件測試要求兩種快取鍵都區分條件分析預算。

`SymExpr.*` 以四位元輸入與遮罩的窮舉檢查非低位常數窗口，並涵蓋寬承載、巢狀結構操作、已知與未知位元組混合重組及算術進位反例。預算回歸將寬節點放在遞迴邊界，並拒絕複製超出預算的寬常數。未知窗口必須維持符號形式，且不得擴展運算式 DAG。 `SymState.*` 也在兩種位元組序下區分純量推導常數與區域字面常數，確保不增加 DAG 節點、不改變完整儲存值。

`SymMBAWitness.*` 在不變的工作預算下檢查反相輸入的 96/128 次乘積，窮舉低六位進位輸入，並涵蓋直到 257 位元的字、相鄰奇偶擾動和預算拒絕。具體非零反例只停止無效的零化搜尋，不能授權替換。使用 `--family complemented-carry-product --count 108` 產生 432 個 48–256 次樣本，包含反相輸入、因子倒序和相鄰奇偶擾動。保留所有舊樣本，作為效能與輸出成本對照。CLI 與 GUI worker 的原始碼測試透過全部六條原始碼路徑，在 O0/O2 下執行兩份 96 次反例樣本。

`SymMBAResiduePowers.*` 檢查模冪週期、偶數輸入、小指數、乘數的獨立奇偶性，以及精確和少一的資源預算。測試使用直到 257 位元的完整字乘積，並對原生位元寬度進行獨立求解器證明。`--family residue-power --count 81` 增加 324 個 16–512 次樣本，包含週期邊界的相鄰值和單因子擾動；受預算或規模限制的拒絕仍保留為結果。CLI 與真實 worker 還透過全部六條原始碼路徑，在 O0/O2 下執行帶獨立乘數的 16/64 次乘積組。

`SymReadability.*` 涵蓋減法與補數的表示、結合律運算成本、單位元及寬字面值、共用樹飽和、有預算的候選選擇，以及關閉取樣後的三位元窮舉等價性。`SymMBASample.*` 對照 AP 求值器檢查窄值與任意精度驗證，涵蓋所有運算子、確定性賦值及未使用的寬輸入。跨評分版本比較候選品質時，須用相同指標重算兩側輸出；SDK 的版本化大小計數僅供診斷。

## ARM32 與堆疊框架轉送測試矩陣

```sh
cmake --build build-release --target NeverDSymbolicTests \
  NeverDSymSimplifyGuardTests NeverDLiftTests NeverDMBASourceTests \
  NeverDHighCStoreForwardingTests NeverDMetadataJSONTests --parallel 4
build-release/bin/NeverDSymbolicTests
build-release/bin/NeverDSymSimplifyGuardTests
build-release/bin/NeverDLiftTests \
  --gtest_filter='HighSymSimplify.*:HighFrameStoreForwarding.*:ELFARM32ModeTest.*'
build-release/bin/NeverDHighCStoreForwardingTests
build-release/bin/NeverDMBASourceTests
build-release/bin/NeverDMetadataJSONTests --gtest_filter='ELFARM32ModeCAPITest.*'
```

堆疊框架溢出測試矩陣透過兩套 C 後端涵蓋 x86-32（ELF/COFF/Mach-O）、ARM32（ARM 與 Thumb ELF）及 AArch64（ELF/COFF/Mach-O）。重複的私有框架讀取必須化簡為加減法，並在兩種最佳化等級正確執行位元組配對、跨字邊界配對及確定性亂數字。Clang AST 檢查完整函式中的殘留 MBA 運算，同時區分合法位址表示式。HighFrameStoreForwarding 涵蓋精確存取寬度、區域變數變更、記憶體寫入、前綴別名、部分重疊、有序記憶體、錯誤或循環圖及呈現展開預算；窄位取補回歸於語義化簡後執行。HighCStoreForwarding 在四種架構保留轉送值所依賴的定義存活，包括浮點重新解讀及額外直接使用。SymSimplifyGuard 檢查載入身分與順序、volatile/atomic 狀態及 poison 邊界。ELFARM32ModeTest 驗證 ARM/Thumb 選擇、位址正規化、純對映符號物件、混合模式中繼資料保留及同一位址矛盾證據的拒絕。ELFARM32ModeCAPITest 在同一 SDK 工作階段以混合中繼資料取代 Thumb 映像，確認反組譯、HighC、LLVMC 的明確錯誤，再重新載入 Thumb 驗證解碼器復原。InstructionMode 涵蓋對應的解碼、程式碼指標、直接分支與程式碼產生邊界。缺少跨目標 Clang 應標記為略過，不能當作格式通過的證據。

`NeverDHighControlFlowTests` 中的 `HighBoundPrivateFrameCopies.*` 檢查呼叫 ABI 綁定後經非逃逸私有框架槽傳播的副本，涵蓋分支、堆疊槽重用及不同條件脈絡的一致性。x64 與 AArch64 產生的 C 在 `-O0`、`-O2` 下啟用未定義行為陷阱，並與獨立算術結果比較。反例要求在框架位址逸出、呼叫 ABI 未知、框架別名缺失或不一致、入口參數被重新指派、存取重疊、有序或原子記憶體、格式錯誤的陳述式、循環及預算耗盡時保留原函式。一般值轉換不能標記為 PHI 複製。

`NeverDHighControlFlowTests` 中的 `HighIntegerSignedness.*` 檢查一個後期 pass：它依每個暫存器或暫時區域變數多數用途的需要，把它宣告為有號或無號。回繞算術、邏輯移位與無號比較傾向無號；有號比較、有號除法、算術移位與符號延伸傾向有號；任何一處非整數用途都會讓該變數保持原型別。產生的 C 在 `-O0` 與 `-O2` 下搭配未定義行為陷阱執行，並與獨立的參考算術比對，其中包括對已變為無號的區域變數做有號比較的情形。

`NeverDHighControlFlowTests` 中的 `HighValueForward.*` 檢查 HighC 寫出器何時可以把只用一次的值折疊進它的使用處。迴圈條件會保留一個其變數在迴圈中被賦值的值，因為同一個名字可能代表多個 SSA 值；重新讀取的堆疊槽在對該槽的寫入之後仍保持原值，而在對其他槽的寫入之後可以折疊。來源變數在使用前被重新賦值時，副本保持原值。每種情形都在 `-O0` 與 `-O2` 下搭配未定義行為陷阱執行。

`NeverDHighControlFlowTests` 中的 `HighCIntegerConversion.*` 檢查 HighC 寫出器交給 C 完成的整數轉換。運算元內部的轉換若保留了外層轉換所保留的位元組，就不再單獨輸出強制轉型；對已宣告整數區域變數的賦值與 return 採用隱式轉換，字面值寫成轉換後的值，而指標保留顯式轉換。記憶體寫入與賦值一樣轉換，傳給有型別的更寬參數的零擴充引數保留其擴充。每種情形都在 `-O0` 與 `-O2` 下搭配未定義行為陷阱執行，並與參考運算比較。

原始碼投影也會在清理後重新驗證變參物件清單：允許空的指令位址錨點，但拒絕隱藏效果或控制轉移。同步清理允許同一已儲存接收者的單層 `int64_t` 或 `uint64_t` 檢視；窄化、浮點轉換、位址運算和重新賦值仍會被拒絕。Foundation 物件集合及正常、例外解鎖軌跡均在 `-O0` 與 `-O2` 下執行驗證。

## x64 原生同步例外

checked x64 的 `DIV`/`IDIV` 使用處理器結果與 `#DE`。KVM 透過私有 supervisor IDT/IST 接收例外，WHP 使用明確的例外攔截位圖；原始上下文與可用錯誤碼和傳輸錯誤分開保留。OS 模型先消費可恢復事件，再安裝明確的繼續執行上下文。Windows 驅動將零除與商溢位映射為 `STATUS_INTEGER_DIVIDE_BY_ZERO`，執行實際 SEH filter、`__finally` 與重試。`NeverDX64ExceptionTests` 可停用 Unicorn 建置，`DriverWDMCPUException` 驗證原始 WDK 用例；缺少 ARM64 主機時明確跳過。

## 分階段提交 RAM 效果

`RAMTransaction` 在物理執行租約內，只保存一條指令明確宣告之寫入範圍的物理聯集。結果觀察器執行前恢復原始 RAM；取消、後端傳輸錯誤和觀察器例外不會發布部分 RAM 或暫存器。CPU 例外在 RAM 回復後保留架構例外狀態。ARM64 的單次與成對寫入共用此記憶體權威層。x64 支援 8/16/32/64 位元 `XCHG`、`XADD`、`CMPXCHG`，LOCK 或隱式鎖定形式要求自然對齊。`NeverDRAMTransactionTests` 將結果與獨立宿主 CPU 對照，並驗證回復、別名和權限；不可用的平台明確跳過。裝置交易與平行 SMP 仍不在此契約內；CPU 快照不會撤銷已提交的 RAM。

`CMPXCHG8B` 與 `CMPXCHG16B` 在 KVM、WHP 和 checked Unicorn 的驅動及使用者模式中執行原始指令。比較成功或失敗都需要讀寫權限，故障按寫入存取分類。`CMPXCHG16B` 在存取記憶體前檢查 16 位元組對齊，不滿足時回報 `#GP(0)`。兩次結果觀察屬於同一 RAM 交易；任一次停止或擲出例外，都不會發布暫存器或記憶體變更。未加鎖的 `CMPXCHG8B` 可以跨頁，加鎖操作仍要求自然對齊。`X64WideAtomicTests.cpp` 對照主機原始執行結果和直接原生故障，並檢查別名、前綴、定址、修復重試及取消。原創 Windows 驅動及 ring3 PE 範例涵蓋兩種寬度，WDK 範例也執行 `_InterlockedCompareExchange128`。CPU 模型必須支援 `CMPXCHG16B`。

## 完整 x87 狀態

`NeverDEmulationArch` 獨立負責 ISA、頁表及 FP 狀態佈局，原生與 Unicorn 傳輸共用此層。x64 上下文保存 x87 控制、狀態、TOP、實體標籤、操作碼、指令／資料指標及八個 80 位元暫存器。`FP0`–`FP7` 使用 `RegisterValue`，純量存取拒絕截斷；`FPTag` 是實體非空位圖。`NeverDX64FPTests` 涵蓋全部 TOP、精確運算的主機 FXSAVE/FXRSTOR 對照與上下文還原。這不新增 checked x87 指令，也不證明全部捨入語義；缺少原生主機時明確略過。

`driver-strict` 支援匹配 Linux x64 主機的 KVM 與 Windows x64 主機的 WHP；`auto` 選取對應原生傳輸，跨 ISA 執行選取 Unicorn。明確指定 Unicorn 及原有 V1 API 保留可移植軟體設定。原生執行在進入 CPU 前檢查規範位址和指令效果；硬體不可用時明確失敗且不回退。不支援的指令與 OS 行為仍明確報錯。Windows x64 原生 CI 在停用 Unicorn 的設定下通過全部 359 項必測檢查：131 項 CPU 檢查、26 個內建映像與 46 個 WDK 映像及 40 個情境組合在首選和重定位位址產生的 224 項驅動程式結果，以及 4 項 SEH 邊界檢查 ([`9d4c130c`](https://github.com/NeverSight/NeverD/actions/runs/36981864458)). 原生 ARM64 實機證據仍待補充，這不表示相容任意驅動程式或 Android/Darwin 環境。

上述原生驗證涵蓋已宣告的驅動程式進入點及已發佈情境。下文的逐功能回歸以及 C API／CLI／Python 檢查，除非明確記錄 Windows 執行結果，其證據範圍仍限於 Linux；原生樣例集通過不代表每一種測試變體均已在 Windows 驗證。

使用 `executionCapabilities(Contract, ISA, Backend)` 查詢所選後端的能力設定。`NativeLegacyX64` 描述原生 x64 驅動程式執行；`NeverDNativeDriverTests` 驗證原有驅動程式集，也可在停用 Unicorn 的組建中執行。

現有 CI 工作流程在通用測試設定前執行完整模擬測試目錄，並在 `emulation-focused` 儲存探索清單、JUnit 結果和 CTest 日誌。其他模組的失敗不會阻止這組測試執行。硬體不可用及選用驅動程式範例缺失仍明確記錄為略過；軟體執行或編譯通過不能作為原生執行證據。

在 Linux 上，`NeverDUnicornDeadlineTests` 透過受控 pthread 排程，讓實際計時執行緒在客體入口前完成。測試涵蓋 x64、ARM32 和 ARM64，要求入口前取消不產生客體效果，並驗證下一次執行使用獨立預算。測試呼叫公開引擎 API，不修改引擎私有狀態。

`NeverDX64ExceptionTests` 中的 `X64StateTransition` 在原生 CPU 上執行獨立 RAM 讀取和 CR8 讀取，交替改變 TLS 基址與權限級，在重複除法例外後恢復，並在取消進入後更改 TLS。修改原生狀態傳輸時，應執行所屬 CTest 標籤，同時涵蓋別名重新映射、CPU 上下文、FP 狀態和原始驅動結果對比。KVM/WHP 不可用仍明確跳過。


`NeverDKvmRunTests` 無需 `/dev/kvm` 即可驗證 `KvmRunControl` 借用的傳輸回呼。`StateTransfersUseTheEntryThreadAndPrepareOnceAcrossRetries` 檢查準備、讀取和被攔截的主機進入使用同一執行緒，且中斷重試期間只準備一次。其他案例涵蓋準備失敗而不進入、讀取失敗、準備期間停止及活動進入被取消；隨後重新執行，確認不會重用舊回呼。驗證仍應包含真實取消、RAM 回滾、例外和原有驅動程式測試。 `SequentialEntriesReuseWorkerWithoutRetainingPriorTransfers` 驗證同一期限內的多次進入重用該執行緒，每輪傳輸只執行一次，並保持先前狀態封包不變。

`KvmHandoffPolicy` 將每次輪詢等待限制為 8 μs，連續兩次未命中後改用阻塞等待，並在 256 次交接後重試。呼叫執行緒和工作執行緒分別自適應；呼叫執行緒同時遵守原始期限與停止標記。原子就緒標記只提示排程：資料包、回呼生命週期和取消確認仍由互斥鎖管理。`NeverDKvmRunTests` 檢查無效輪詢的上限、恢復、對端延遲變化及資料包重用前的取消確認。

KVM x64/ARM64 透過 `KvmRunControl` 在同一專用 vCPU 工作執行緒準備狀態、進入 `KVM_RUN` 並讀取狀態。`EINTR` 重試僅準備一次；取消進入或讀取失敗不能發布。`KvmAArch64Machine.cpp` 在該執行緒執行位址轉換維護與完整純量、向量傳遞，共用一次單步期限。呼叫執行緒僅在確認完成後提交；ISA 解碼、RAM 交易、OS 策略和觀察器仍屬於呼叫執行緒。ARM64 原生執行仍缺少實機證據。

`ReusesCapturedStateAndInstallsHostChangesAcrossFaultsAndStops` 在主機修改通用暫存器、首尾 XMM 暫存器、MXCSR 和 x87 控制字後，驗證連續執行及真實 CPU 寫入。停止進入後的實際 `FXSAVE64` 位元組驗證全部實體 80 位元暫存器、TOP、標籤、操作碼和指標；重複除法例外也會使重用失效。這些機器邊界測試不向 checked 設定開放額外的 x87 指令。

`NeverDKvmStateTransferTests` 在真實 KVM 執行後注入暫存器或 XSAVE 讀取失敗，再以未變更的輸入重試。獨立的整數和封裝位元組結果證明失敗的讀取不會重用已前進的原生狀態。只有該測試程式包裝 `ioctl`；原生主機不可用時明確略過。

`NeverDKvmStateTransferTests` 也在實際 KVM 上涵蓋 `KVM_CAP_SYNC_REGS` 缺失、個別支援、組合支援及能力查詢失敗。`SynchronizedCapturesRemoveOnlySupportedReadIoctls` 統計實際讀取呼叫並核對連續單步後的完整 CPU 狀態；`CancelledWarmEntryRequiresFreshSpecialStateOnRetry` 要求取消後重新讀取特殊暫存器。擷取失敗、整數/SIMD 重試、推測 RAM 回復與例外優先順序使用相同能力矩陣；原生覆蓋不可用時明確略過。

Checked ARM64 使用統一的完整狀態提交邊界。`Registers.def` 定義 39 個純量欄位及 32 個 128 位元向量暫存器；`captureAArch64State` 暫存所有讀取、套用宣告位寬與 NZCV 正規化，最後一次提交。Unicorn、KVM、WHP 和 HVF 傳遞相同清單，包括 TPIDR_EL0、TPIDRRO_EL0、TPIDR_EL1、FPCR 和 FPSR。原生介面透過 CPACR_EL1 啟用 FP/SIMD。任何純量或向量讀取失敗、進入取消，皆保留完整呼叫方狀態。

ARM64 KVM/WHP/HVF 初始化執行私有 `AArch64MachineProbe.def` 程式：NOP、向正無窮捨入的 FP32 加法及雙通道 SIMD 加法。每步比較全部 39 個純量欄位與 32 個向量，包括 TLS、NZCV、目的暫存器高位清零及保留和累積的 FPCR/FPSR 狀態。自檢只使用特權級監控儲存，共享一個總截止時間。自檢僅證明有界初始化。Linux ARM64 KVM 與 Windows ARM64 WHP 的工作負載驗證仍待完成；macOS 原生結果記錄於 [HVF 指南](macos-hvf.md)。 程式亦包含金鑰停用時的 A/B 返回位址簽署與驗證，以及非防護頁面的四種 BTI 指令。

自檢還執行兩次 `MRS CTR_EL0`，以及 `DC CVAU`、`DSB ISH`、`IC IVAU` 和 `ISB`，核對快取幾何資訊穩定及完整狀態。Checked EL0/EL1 接納原始指令、所有具名基線 DSB 選項及 ISB SY。CTR 來自選定虛擬 CPU，不同傳輸可以不同。快取目標必須在目前權限下指向可讀普通 RAM，允許非對齊位址和別名；其他目標明確報未支援。維護操作不產生資料讀寫觀察事件。投影保證指令執行的一致性，不模擬私有快取內容或平行硬體 SMP。`NeverDAArch64CacheTests` 檢查完整狀態、唯讀頁尾、拒絕項、停止、上下文、預算，以及透過跨頁 RW/RX 別名更新 guest 程式碼；不可用的 KVM/WHP 主機明確跳過。

x64 KVM/WHP/HVF 原生初始化在私有 supervisor 頁面執行 `X64MachineProbe.def`。單一時限涵蓋 NOP、朝正無窮捨入的 FP32 加法、雙通道 SIMD 加法、FS/GS 載入及 CS/SS/CR8 讀取；每一步比較完整的純量、XMM、實體 x87 和控制狀態。x64 與 ARM64 自檢都必須取得實體記憶體的獨占執行租約。`MemoryProjection` 統一保存快取身分（ISA、位址空間、映射世代、權限及監控變體）和各 ISA 已提交的頁表根歷史。建構器在改寫私有位元組前使快取失效；失敗的重建不能重用部分寫入的頁表，呼叫者也不能傳入過期頁表根。自檢僅證明有界初始化。Linux ARM64 KVM 與 Windows ARM64 WHP 的工作負載驗證仍待完成；macOS 原生結果記錄於 [HVF 指南](macos-hvf.md)。

共用 XSAVE 解碼器區分標準格式與壓縮格式的 SSE 初始狀態。XSTATE_BV[1] 清零時，兩種格式都初始化 XMM 暫存器；標準格式仍讀取並驗證 MXCSR，壓縮格式才初始化 MXCSR。`X64XsaveCases.def` 提供獨立的資料配置和原創主機 XRSTOR 程式。`X64XsaveTests.cpp` 檢查拒絕狀態的原子性，並以真實主機執行對照兩種格式，同時保留呼叫端 FP/SSE 狀態。主機架構或所需指令功能不可用時，對照測試明確略過。

`X64FPState.def` 宣告壓縮 AVX、AVX-512、CET_U/CET_S 和 AMX 傳輸配置，包括元件的 64 位元組對齊。存在的擴充資料必須符合架構的全零初始狀態；缺席元件資料與對齊填補不定義狀態。偏移由配置位元決定，未知配置、非初始資料或錯誤長度會在發布前失敗。`CompactedOffsetsFollowLayoutRatherThanPresentBits`、`WideLayoutIgnoresAbsentComponentsAndAlignmentPadding`、`InitialCETComponentsDoNotHideFPState` 和 `InitialWideComponentsDoNotHideFPState` 涵蓋 872 及 10752 位元組 WHP 封包。這項傳輸支援不准入上述擴充指令。

`WhpXsaveRegisters.def` 使用具名 x87/SSE 控制暫存器補充完整 XSAVE 資料封包。最後操作碼及指令/資料位址會明確寫入並從主機讀回；可補齊封包中的零值欄位，但非零中繼資料衝突或共用控制欄位不一致時，會在發布狀態前失敗。`NamedMetadataRestoresOmittedPacketFields` 驗證欄位缺失情境，並保留完整 FP 資料。

原生 `FOP/FIP/FDP` 遵循主機 x87 儲存、還原規則。沒有未遮罩的待處理例外時，AMD 可能清零這些欄位；快照保留實際觀測值。`X64MachineProbe.def` 與精確 NOP/上下文測試使用一致的待處理例外狀態，確保每個欄位有效並逐項比對，不遮蔽差異。主機行程 FXRSTOR64/FXSAVE64 參考程式涵蓋兩種狀態；後端不會以輸入中繼資料取代主機結果。

`NativeGuestRAMDistinguishesEntryFromCaptureLoss` 比對客體實際執行 FXSAVE64 寫入 RAM 的完整 FP/SSE 狀態與主機 XSAVE 讀回。兩種 API 都測試直接安裝與客體內 FXRSTOR64，分別使用預設指標儲存特性及明確選擇的主機支援設定，以區分進入、客體執行和擷取邊界。測試不修補傳回值；不一致仍然失敗。 邊界矩陣亦涵蓋未遮罩的待處理 x87 例外，並記錄主機行程直接執行 FXRSTOR64/FXSAVE64 的參考結果和處理器廠商，以區分條件式指標儲存語義與 WHP 狀態傳輸行為。

共用的 `encodeX64XsaveState` / `decodeX64XsaveState` 編解碼層擁有標準及壓縮 FP/SSE 封包、實體 TOP 輪轉、缺失元件的初始狀態和原子驗證。WHP 使用完整 XSAVE API，優先選擇 `WHvGetVirtualProcessorState` / `WHvSetVirtualProcessorState`，舊 XSAVE API 作為相容路徑。個別的舊 x87 暫存器介面不能取代完整封包。非初始擴充元件、格式錯誤的標頭、非法控制位元和截斷擷取明確失敗。WHP 映射錯誤保留 HRESULT、GPA 和大小供診斷。

`CheckedX64Instructions.def` 透過既有 CPU 後端准入 8/16/32/64 位元無號 `MUL` 和 `CBW/CWDE/CDQE/CWD/CDQ/CQO`。`NeverDX64IntegerTests` 使用獨立的 `X64IntegerCases.def` 編碼和預期值，在兩種特權級驗證部分暫存器保留、32 位元零擴展、乘積高低兩部分、已定義的 CF/OF 結果及符號擴展不改變旗標。一般 RAM 乘法保留完整存取範圍的權限檢查和讀取觀察回呼；故障或觀察回呼停止會保留隱式輸出暫存器及 PC。裝置運算元仍不支援。這些案例也在 checked Unicorn 上執行；不可用的原生後端明確略過。

`X64Integer.BitScan*` 使用獨立編碼及純量位元索引 oracle，涵蓋位元寬度、零輸入、暫存器重疊、已定義旗標、跨頁 RAM、觀察器停止、記憶體錯誤和非法 LOCK／裝置運算元。零來源值的目的暫存器和未定義旗標不採用可攜值假設。七項案例在兩個特權層級執行，KVM/WHP 原生驗收要求對應主機的全部十四項通過；不可用平台明確略過。

`X64BitInstructions.def` 支援 16/32/64 位元暫存器及一般 RAM 的 `BT/BTS/BTR/BTC`。暫存器位元索引依運算元寬度解讀為有號數並選取完整資料字；立即數索引限制於基底位址的資料字內。位址寬度截斷先於 FS/GS 基底位址相加。CF 與寫入值由處理器提供；`RAMTransaction` 在觀察回呼接受前保留私有執行結果。完整範圍權限檢查涵蓋獨立頁面配置與別名。停止、回呼失敗或頁面權限不足均保留原始 CPU 與 RAM。LOCK 僅支援自然對齊的記憶體修改形式；MMIO 與硬體平行 SMP 仍不支援。`X64BitStringTests.cpp` 使用獨立編碼與 x64 本機實際執行對照，檢查負索引、寬度截斷、跨頁存取、取消及非法 LOCK 形式。參見 [Intel 指令參考](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)。

`X64StringInstructions.def` 統一管理一般 RAM 上 8/16/32/64 位元的 `MOVS/STOS/LODS`；`CLD/STD` 只改變方向旗標。每個 REP 元素在觀察回呼前驗證整個運算元，並於一個可恢復邊界提交。後續錯誤保留先前完成的元素；取消或回呼例外不改變目前元素。FS/GS 僅作用於來源位址，且在位址寬度截斷之後相加。AL/AX 載入保留高位元，EAX 載入零擴展。32 位元位址模式的零次 REP 要求計數高位元為零，MOVS/STOS 還要求參與的位址暫存器高位元為零，否則不同真實 CPU 實作會產生不同結果。MOVS/STOS/LODS 的 REPNE 形式與 STOS/LODS 裝置運算元仍不支援。`X64StringTransferTests.cpp` 用獨立的主機指令對照寬度、方向、重疊和零次數，並分別檢查權限、別名、回繞、錯誤與恢復。原創 WDK 資源驅動程式透過 `driver_resource_strings.def` 執行四種寬度的 STOS/LODS。

`X64StringInstructions.def` 也統一管理一般 RAM 上 8/16/32/64 位元的 `CMPS/SCAS` 與 `REPE/REPNE`。每個元素在觀察回呼前驗證全部讀取運算元，更新六個算術旗標，並於首次符合終止條件時退出。資料錯誤會恢復本次連續 REP 執行開始時的旗標，同時保留已完成的指標與計數更新；公開介面恢復執行時，以已發布的 CPU 狀態重新開始。停止與觀察回呼例外不改變目前元素，提前終止也不會讀取下一個元素。FS/GS 僅影響 CMPS 來源位址；SCAS 保留累加器與未使用的來源暫存器。裝置運算元及有歧義的 32 位元零次數高位元狀態仍不支援。`X64StringComparisonTests.cpp` 以獨立主機指令對照旗標、方向、別名、回繞、權限與恢復，並透過 Linux x64 訊號測試讀取實際錯誤時的暫存器。原創 WDK 資源驅動程式透過 `driver_resource_strings.def` 執行四種寬度的兩類條件重複形式。參見 [Intel 指令參考](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)。 Linux 原生驗證涵蓋首元素執行前後發生的故障，並區分 Intel 還原入口 flags 與 Hyper-V 下 AMD EPYC 7763 保留最後一次比較 flags 的行為（[原生觀測](https://github.com/NeverSight/NeverD/actions/runs/37202522130)）；未知 CPU 廠商會明確失敗。所有後端的 checked 來賓仍統一還原入口 flags。

存活的 WHP CPU 共用一個原生分割區；最終關閉與重新建立由同一登錄表鎖序列化。`WhpResourceCache.h` 重用協作式 VP 0；切換邏輯 CPU 前先銷毀該 VP 並撤銷其映射。平行 CPU 保留獨立 VP 與私有 GPA 區間。暫存器、XSAVE 與取消請求均指向各自的 VP。x64 保留主機預設 XSAVE 功能集，並透過 `WHvGetPartitionProperty` 驗證實際分割區設定。預設排程仍為協作式。

`NeverDX64FPTests` 檢查全部 79 個啟動狀態損壞位置，並在原生傳輸上執行獨立組譯的 `X64ProbeCases.def` 指令，驗證單一時限及客體 RAM 不變。`NeverDProjectionCacheTests` 涵蓋呼叫者切換、ISA 順序、頁表根歷史、權限/監控變體、映射世代、位址空間身分及失敗重建。`NeverDRunControlTests` 的 `WhpXsaveTests.cpp` 檢查新舊 API 封包、所有 TOP、大小邊界及失敗時狀態不變；記憶體協定測試不能取代 WHP 原生證據。不可用的原生傳輸明確略過。

XSAVE 驗證診斷區分長度查詢、本機資料準備和擷取資料解碼，並保留 API 名稱、傳回位元組數、容量及有限的標頭/控制欄位；獨立預期位於 `WhpHostFailureCases.def`，不輸出客體暫存器內容。`InvalidInputReportsPreparationWithoutHostMutation` 也驗證無效輸入不會呼叫主機或修改其資料。共用 ISA 編解碼器仍是唯一驗證入口。

WHP 在能力查詢、分割區/虛擬 CPU 初始化、暫存器/XSAVE 傳輸及執行中的主機呼叫失敗，均保留 HRESULT 和 `WhpProtocol.def` 中宣告的 API 名稱；能力查詢失敗仍傳回具型別的不可用結果。 `WhpHostFailureCases.def` 提供獨立錯誤預期，涵蓋與取消同時發生的主機失敗，以及新版/舊版 XSAVE 查詢、安裝和擷取失敗。 Windows 專項 CI 要求 210 項原生案例通過：16 項映射、2 項啟動、10 項 FP/上下文、7 項共用 CPU、8 項整數案例，以及 `NativeInstallRetainsFPStateBeforeAnyGuestExecution` 的兩種 API 變體。後兩項在執行客體程式碼前比對完整 FP/SSE 與獨立讀取的中繼資料。 缺少註冊、略過、停用或未執行都會使原生證據稽核失敗。 新增的 26 項檢查涵蓋 `X64BitStringTests.cpp` 在兩種特權層級下的全部案例。 Windows PE64 要求 67 項 WHP 程序案例與十一項獨立原生 Windows 對照案例。

`NeverDMemoryLifecycleTests` 獨立於 Unicorn 建置，也涵蓋僅啟用原生後端的組態。停用 Unicorn 時，專用的軟體投影/裝置案例明確略過；符合主機的共用 CPU 案例仍會註冊。`WhpMemoryTests.cpp` 使用 `WhpMemoryCases.def` 中的 16 個案例隔離原生記憶體 API：單頁/投影大小的後備記憶體、共用/獨立配置、未觸頁/已駐留位元組，以及存在/不存在第一個虛擬處理器。每個案例保留兩個存活的邏輯擁有者，反覆切換其映射分割區，銷毀非作用中擁有者，並驗證剩餘映射無需重建即可繼續使用。實際映射錯誤保留 HRESULT 並使測試失敗；這是記憶體 API 證據，不是指令執行證明。

`X64MachineProbe.def` 的啟動診斷列出失敗指令，以及所有不一致的純量、TLS、特權級、x87 控制欄位、實體 FP 通道和 XMM 字，並保留預期值及觀測值。`DiagnosticIdentifiesStepFieldAndBothValues` 使用獨立的預期訊息驗證。狀態比較仍要求完全一致；診斷用來區分傳輸遺失與指令執行問題，失敗的原生探針仍判為失敗。

`WhpResourceTests.cpp` 涵蓋快取重用、替換前銷毀、失敗復原及截止時間/停止競爭。`LogicalCPUSwitchingRestoresPhysicalFPAndTLS` 在兩種權限模式下交替執行兩個存活機器，檢查獨立的實體 x87/XMM 和 FS/GS 狀態，並在銷毀同伴後恢復剩餘機器。Windows CI 要求兩種權限的 WHP 案例都執行通過。

`NEVERD_ENABLE_SEMANTIC_TESTS` 預設為 `ON`，控制 `unittests/semantic` 中的測試組及其彙總執行目標。建置不依賴 Unicorn 的原生 CPU 測試時，保留 `BUILD_TESTING=ON`，同時設定 `NEVERD_ENABLE_SEMANTIC_TESTS=OFF` 和 `NEVERD_EMULATION_BACKEND_UNICORN=OFF`。原生 KVM/WHP 測試仍可建置，包括具備對應 SDK 標頭的 Windows ARM64/MSVC 組態。在 Windows ARM64 上啟用 Unicorn 仍需 ARM64 LLVM-MinGW 工具鏈。這項建置解耦不等於 ARM64 原生執行驗證。

僅原生 CPU 的 CI 檢出初始化固定版本的 Capstone 原始碼，並使用經驗證的預建 LLVM 套件。設定 `NEVERD_ENABLE_SEMANTIC_TESTS=OFF` 且停用 Unicorn 後端後，CPU 測試目標的設定、建置和連結均不需要 Unicorn 原始碼，也不依賴簽章庫及外部語料。預設 CI 仍啟用完整語意測試組。

`ci.yml` 的手動模式 `native_cpu_only` 透過 `native_cpu_backend=whp` 選擇 Windows x64（預設），或透過 `native_cpu_backend=kvm` 選擇 Ubuntu x64。`NativeCPUTests.def` 共用 CPU／行程驗收要求，分別宣告後端專屬目標和案例。`run_native_cpu_ci.py --require-whp` 或 `--require-kvm` 驗證宿主，先建置全部目標再執行 CTest，並保留清單、JUnit、日誌和結果分類。即使 CTest 成功結束，缺少或略過必測案例仍會失敗。CI 停用 Unicorn；`--with-drivers` 要求所選後端執行相同的原址／重定位驅動程式範例。編譯和建立探測不能證明來賓執行或 ARM64 驗收。 Ubuntu 設定使用上游簽署的 Clang/LLD 21 套件；Clang 18/19 的 CR8 宣告與固定版本的 WDK 標頭衝突。 Linux 原生驗收使用 CMake 4.2.3。`NeverDNativeDriverTests` 明確設定 `NO_PRETTY_VALUES`，讓 CTest 保留已宣告的案例名稱，不依賴參數診斷輸出。

原生 CI 在建置前探測 `sccache --zero-stats`。探測失敗時會清空 C 與 C++ 編譯器啟動器，保留原有編譯器設定和全部必測清單。設定或編譯失敗仍會使工作失敗。

KVM 驗收要求真實且不主動退出的 vCPU 取消，以及 `KvmStateTransferCases.def` 中 48 項狀態傳輸結果，包括 ioctl 擷取和選用能力查詢失敗。其他同步暫存器模式在宿主支援時執行，否則明確略過。穩定的參數名稱不依賴 ioctl 數值或元組格式。協定測試補充原生執行證據，不能取代它。

`native-host-probe.yml` 在 Linux 與 Windows x64/ARM64 託管 runner 上執行獨立的 `probe_native_host.py`。`NativeHostProbe.def` 宣告能力查詢、VM/vCPU 建立及清理證據的順序。報告保留原始碼/二進位雜湊、原生宿主 ISA 及每一步宿主狀態碼。`setup_ready` 只證明初始化成功，不執行客體指令。缺少 API/裝置能力記為 `unavailable`；建置、初始化、清理、逾時或證據格式錯誤會使工作失敗。ARM64 託管環境的可用性須逐次觀察，此探測不構成 ARM64 工作負載驗收。 兩個 Linux 工作流程均透過 `prepare_kvm_ci.py`，只授予目前託管 runner 帳戶既有 KVM 字元裝置的存取權限，並記錄裝置身分及權限；腳本拒絕本機與自管機器，不會建立缺少的裝置。

`windows-alignment-oracle.yml` 透過 `check_windows_alignment.py` 和 `WindowsAlignmentCases.def` 收集 72 項原創 x64 Windows 例外觀測：九種對齊 SSE 形式分別涵蓋七種未對齊位址/權限情境，以及一個已對齊但頁面無法存取的對照。它保留例外代碼、參數、故障 PC、儲存的上下文、原始輸出及原始碼/二進位雜湊，並驗證輸入與 RAM 未改變。這些觀測僅建立 OS 行為依據，不代表 KVM/WHP 執行驗收，也不新增 SEH 支援。

在 `native_cpu_only=true` 時，設定 `native_driver_tests=true` 可啟用不依賴 Unicorn 的 `NeverDNativeDriverTests`。設定前，`build_wdk_driver_fixtures.py` 驗證微軟官方 WDK/SDK 10.0.26100.6584 套件的完整 SHA-256，並從原始程式碼重建 68 個一般、CFG 或 DBG 驅動程式映像。`WDKDriverFixtures.def` 統一定義套件身分、編譯與連結參數及範例繫結。未修改的微軟檔案與授權保留在本機建置或快取目錄；CI 僅上傳建置中繼資料與記錄。清單記錄工具版本、命令、原始碼與標頭摘要及輸出映像摘要。

`NativeDriverTests.def` 要求 `DriverBuiltinImages.def` 與 `DriverBackendParityCases.def` 中全部 135 個負載產生 270 項 WHP 結果：27 個內建映像、68 個 WDK 映像及 40 個要求情境，各涵蓋原始與重定位位址。完整必測清單為 `5085 CPU + 270 WHP + 32 SEH + 77 scheduling + 30 wait sets + 29 driver UNPACK + 6 clock reads + 4 image memory checks + 6 CPUID + 7 kernel snapshots + 10 pool captures + 4 DriverEntry caller checks + 126 driver environment checks + 116 driver API checks = 5802`。30 項等待集合檢查包含十六項可攜模型測試及十四項原創原生驅動測試。`run_native_cpu_ci.py --with-drivers` 在停用 Unicorn 時保留精確清單與 JUnit 證據；必要範例遺失或略過會使此選用驗收失敗，一般建置仍可不提供外部範例。固定位址映像保留預期的重定位拒絕。ARM64 原生客體執行仍未驗證。

真實 WDK 清單也建置 `driver_device_queries.c`、`driver_file_objects.c` 和 `driver_file_handles.c` 的一般及 CFG 版本。`DriverDeviceQueryTests.cpp` 與 `DriverFileObjectTests.cpp` 共用可攜呼叫端的斷言，在兩種契約、基址與排程策略下檢查保留參考後的刪除、失敗 CREATE、行程身分、最後控制代碼 CLEANUP 與延後 CLOSE。三組均為原生必測項；清單驗證獨立探索含 `NEVERD_WDK_FIXTURE` 的原始碼，避免漏建 WDK 版本。

`InterruptionRetainsPhaseCauseDeadlineAndLease` 在兩條不同啟動指令前注入逾時、停止及兩者同時發生的中斷，檢查精確階段診斷、訊息自行持有的生命週期、錯誤類型和原因位元、步驟間不變的統一截止時間及記憶體占用釋放。既有真實傳輸失敗與狀態不符仍分別處理。原生 x64 啟動驗證預算為 `5 s`；一般客體截止時間及單步寬限不變。

`WhpResourcePolicy.def` 為 WHP x64 和 ARM64 的資源建立設定獨立的 `30 s` 期限，再執行 ISA 自我檢查。同步主機設定完成後，發布資源前仍檢查該期限。指令自我檢查和一般客體執行保留各自的限制。`WhpResourceTests.cpp` 檢查初始化中斷的類型與原因診斷、取消後資源清理、主機錯誤優先順序及一般執行期限不變。

`X64PopFlagsTests.cpp` 檢查兩種權限及 `driver-strict`：全部 256 種允許的旗標輸入與兩種初態、九種編碼、全部 64 個輸入位元、唯讀和可執行別名、跨頁錯誤與修復、觀察器中止及失敗、裝置堆疊拒絕和後續原生指令邊界。`X64PopFlagsOracle` 在 x64 主機獨立執行原始指令，核驗 CPL3/IOPL0 和精確堆疊消耗。`driver_resource_flags.def` 使原 WDK 資源驅動透過兩種運算元寬度設定、清除並還原旗標。測試保留完整整數、控制、x87、SSE 狀態，不代表支援客體 TF/NT/AC/ID 或已有 ARM64 原生執行證據。

`X64StatusFlagsTests.cpp` 檢查 `CLC/STC/CMC`、`LAHF/SAHF`、全部 256 個 AH 輸入及已接納的旗標組合、所有 REX 前綴、完整 CPU 狀態、記憶體不變性、觀察器停止或錯誤、儲存上下文和原生 ADC/儲存續行。無效 LOCK 編碼無副作用拒絕。獨立主機指令判據在驗證 CPUID 支援後檢查 24 組前綴。原有 WDK 資源驅動涵蓋全部五條指令，新增 22 項原生必測結果；不可用的主機或 ISA 組合明確跳過。 可攜式 Unicorn 設定執行相同的七項案例；相依項的直接測試涵蓋 16/32/64 位元 AH 與 LOCK 行為、明確指定的 REX 暫存器，以及長模式缺少特性時的拒絕。

`X64UserProcessorTests.cpp` 依據對 `X64UserProcessor.def` 的獨立解讀，檢查 `checked-user-x64-v1` 在 KVM、WHP 和 checked Unicorn 上呈現的處理器：帶預置 EAX 高位與 ECX 的十個 CPUID 葉、無記憶體存取時的完整暫存器狀態、帶 REX 前綴的 CPUID、在已知退休步數（含 REP 元素與已接管的服務指令）之後的 RDTSC，以及作為 NOP 的 RDSSPD/RDSSPQ。CPUID 上的 REP、運算元大小與區段前綴會在產生效果前被拒絕，監督態設定檔與原生 `driver-strict` 仍然拒絕 CPUID。x86-64 基線之外回報的每個特性所指的指令都必須在已發布的 `checked-user-x64-v1` 指令清單中被接納，而基線中的 x87 與 MMX 指令仍必須停止。無法使用的原生傳輸會明確略過。

`X64UserStateTests.cpp` 檢查 `checked-user-x64-v1` 在 KVM、WHP 與 checked Unicorn 上的 FXSAVE 與 FXRSTOR：儲存會寫出未執行過 x87 指令之狀態的 32 位元指標配置，運算碼與各指標為零，位元組 416–511 保持原樣；還原載入的映像能被之後的儲存原樣重現。未對齊的區域引發 #GP，跨入未對映頁的區域引發頁錯誤，兩者都發生在任何效果之前。還原會拒絕非零的運算碼、指令指標或資料選擇子，以及傳輸層無法精確遞送的未遮罩 SIMD 例外；MXCSR 保留位元引發 #GP。REP 與運算元大小前綴、FXSAVE64 以及監督態契約仍被拒絕。

`X64DoubleShiftTests.cpp` 涵蓋全部已接納的 imm8/CL 計數、重疊與擴充暫存器、已定義旗標、精確的跨頁 RAM 觀察、取消、權限/未映射/裝置故障、LOCK 與未定義計數拒絕、上下文及原生 ADC 續行。獨立主機判據檢查 5,184 次原始執行，12 個原有 WDK 驅動探針涵蓋暫存器與 RAM 形式。原生檢查新增 145 項必測結果。

`X64ScalarShiftTests.cpp` 檢查全部位元組計數、兩種進位輸入、零/全一及帶符號運算元、隱含單次形式、AH/SPL 與計數暫存器別名、完整 CPU 狀態、精確 RAM 範圍、觀察回呼回滾、故障及上下文續執行。獨立原生對照檢查 65,536 次執行。WDK 資源驅動加入 72 個原創探針。KVM/WHP 驗證關卡要求此指令族的 769 項結果通過。 只有遮罩後計數為零才保證保留全部旗標。非零計數的 `RCL/RCR` 完整進位環繞會保留運算元和 CF，但 OF 未定義；對照僅排除這個未定義位元。

`X64LoopTests.cpp` 涵蓋 21 種原創編碼、計數器環繞、4 GiB 以上的有號相對目標、完整 CPU/RAM 狀態保留、觀察回呼取消、跨獨立映射取指、目標取指錯誤與情境還原。指令位元組不完整時在執行前拒絕；目標取指失敗則保留已完成分支的計數器和 PC。WDK 資源驅動新增 12 個原創探針。KVM/WHP 在核心、使用者和驅動契約下必須通過本指令族的 379 項結果。 原始主機指令對照最多執行 1,008 個案例並回報次數。AMD 上採用 `66H` 的已跳躍分支會存取主機系統保留的低位址，因此這些形式在明確映射低位址的客體矩陣中執行。Intel、AMD 的目標寬度及 REX.W 優先級分別驗證。

`X64BranchTests.cpp` 檢查全部 16 種 Jcc 條件、相對 JMP、九組前綴、短/近形式、4 GiB 以上的有號相對目標、完整 CPU/RAM 狀態、觀察器停止與錯誤、跨頁解碼、目標取指錯誤和情境還原。獨立 Intel 宿主對照執行 9,792 條原始指令；AMD 低位址目標形式留在客體測試中。兩種解碼模型均測試完整和截斷位元組，原生探針也檢查失敗時不發布結果。四個原創 WDK 資源探針涵蓋驅動策略。KVM/WHP 驗收各增加 274 項必要結果。AMD 軟體模型涵蓋範圍不代表原生 AMD 或 ARM64 執行證據。

`X64StackTests.cpp` 以九類測試涵蓋 42 種編碼，檢查寬度、定址、完整狀態、觀察器順序、取消、權限、跨頁、實體別名、故障修復、裝置拒絕及情境還原。獨立宿主對照執行原始指令，六個 WDK 資源探針涵蓋驅動路徑。KVM/WHP 原生驗收各增加 1135 項必要結果。無法使用的後端在其原生強制驗收之外仍明確回報略過。

`X64FrameExitTests.cpp` 涵蓋 14 種 `LEAVE` 編碼、有效前綴順序、完整 RBP 定址、完整暫存器狀態、唯讀別名、跨頁框架錯誤與修復、權限、觀察器、無效位址、裝置拒絕及上下文重播。獨立主機對照執行 42 條原始指令，五個 WDK 資源探針驗證驅動程式執行。兩個原生驗收各增加 379 項必要結果。

`X64FrameEntryTests.cpp` 涵蓋 14 種編碼、巢狀與重疊、實體別名、僅寫入權限探測、跨頁故障與修復、觀察器取消、權限、前綴拒絕及上下文重播。獨立宿主對照執行 882 組成功指令，並在 Linux x64 上執行 84 組故障，逐位元組檢查堆疊與暫存器。兩項注入後端測試區分取消及失敗回復與架構故障提交。六個 WDK 資源探針執行原始驅動指令。原生驗收新增 508 項 KVM 與 507 項 WHP 必測結果。

`DriverSIMDSEHTests.cpp` 以四種受支援的處置及一次 x87 修改拒絕、兩種原生執行契約、一般/CFG WDK 映像及兩個載入位址執行八類原始 SSE 故障。十項後端專屬結果與三項純核心 SSE 記錄檢查均為必測。`driver_seh_simd.def` 統一定義樣例與模式；非同步展開表涵蓋故障輔助函式。微軟核心 10.0.26100.9549 提供獨立分類與還原依據：隔離執行了 107,744 組指令路徑分類及 8,192 組還原。這不代表已在完整 Windows 核心中執行驅動程式；ARM64 原生 KVM/WHP 仍未驗證。

C SEH 範圍仍使用左閉右開區間。合法的 `__C_specific_handler` 落點可能位於其保護區間內：[LLVM 20.1.8](https://github.com/llvm/llvm-project/blob/llvmorg-20.1.8/llvm/lib/CodeGen/AsmPrinter/WinException.cpp#L600-L608) 將 `EndLabel + 1` 寫為區間末端。Windows OS 模型保留原始端點，並獨立驗證目標可執行性、所屬函式及續接身分，重定位後亦然。`KernelSEHContinuationCases.def` 保留原始範例布局；`ScopeEndLabelMayOverlapTheHandlerLandingPad` 涵蓋常數處理常式與篩選函式。配套測試驗證末端排除，以及非法目標遭拒後派發狀態仍可重試。這些純模型檢查納入 `NeverDNativeDriverTests`，停用 Unicorn 時仍會執行。

目標展開同樣使用原始範圍末端：若處理常式目標仍在某個 `finally` 的保護區間內，便不會離開該範圍。`FinallyRespectsRawScopeEndAtHandlerTarget` 檢查邊界兩側，並在 Windows x64 上直接對照 `ntdll.dll!__C_specific_handler`。NeverD 不修補編譯器產生的區間。Clang 20/21 建置的原始範例在 `T`、`J` 模式下傳回客體失敗，因為偏移後的末端包含選定目標；Clang 23 建置會執行兩級清理。[LLVM 修改 #144745](https://github.com/llvm/llvm-project/pull/144745) 移除了舊的 `+1` 偏移。這類編譯器相關結果與後端故障分開記錄。

建置清單涵蓋全部原創 WDM/KMDF C 範例及可選 WDK CMake 路徑。每個公開的 `driver-*-scenario.json` 都在 `DriverBackendParityCases.def` 中具有一般與 CFG 案例；缺少原始碼、建置或情境繫結會使清單測試失敗。`Original` 清除情境中的載入位址覆寫並核對映像慣用基底，`Rebased` 核對宣告的重定位基底。驅動程式自有 IRP 情境會主動取消一個子要求，因此 `DriverNativeOutcomes.def` 在正常清理後仍保留其預期的整體失敗結果。

```bash
python3 scripts/build_wdk_driver_fixtures.py \
  --output build-driver-fixtures --cache build-driver-packages
cmake -S . -B build-native -G Ninja \
  -C build-driver-fixtures/fixtures.cmake \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=ON \
  -DNEVERD_ENABLE_SEMANTIC_TESTS=OFF \
  -DNEVERD_EMULATION_BACKEND_UNICORN=OFF
```

`NeverDAArch64StateTests` 驗證每個純量欄位、每個向量的兩個字、特權級改變、浮點指令未執行及傳輸錯誤診斷的保留。`NeverDAArch64FPTests` 在兩種特權級的真實傳輸上執行 `OriginalProgramChecksCompleteStateAndOneDeadline`，使用獨立組譯的 `AArch64ProbeCases.def` 原始指令。測試把這些與 PC 無關的指令遷到客體程式，保持監控頁僅供特權級存取。Unicorn 執行和原生後端的明確略過不能取代 ARM64 原生啟動證據。

`CheckedAArch64Instructions.def` 和 `AArch64InstructionEffects` 在 EL0/EL1 接納有界的基礎 FP32/FP64 算術、比較、移動與定寬 SIMD 運算。FPCR 支援四種捨入模式、FZ 和 DN；FPSR 保留累積狀態與 QC。不支援的控制位元及狀態位元在修改前拒絕。FP16 算術、SVE/SME、未遮罩例外、選用擴充及未列出的形式明確失敗。這些 CPU 能力不代表已支援 Windows ARM64 驅動程式載入或新增 OS 環境。

`AArch64InstructionEffects` 負責純量及 FP/SIMD 單次、成對 RAM 存取範圍，單一運算元最大 128 位元。共用位址空間在進入 CPU 前驗證每頁；`RAMTransaction` 僅提交完整宣告的實體寫入。128 位元寫入觀察器在生效前依序收到兩個 64 位元字。停止與故障保留 RAM、向量及位址寫回。Xn/Vn 編號重疊合法；位址回繞的成對存取被拒絕。`NeverDAArch64MemoryTests` 使用獨立的 `AArch64CrossPageCases.def` 與 `AArch64VectorMemoryCases.def` 編碼。

`NeverDAArch64StateTests` 在兩種特權級驗證完整狀態的全部 71 個讀取位置，包括位寬正規化、缺失讀取器與重試。`NeverDAArch64FPTests` 執行 `AArch64FPCases.def` 原始指令，驗證所有向量通道、打包運算、純量及向量浮點結果、四種捨入模式、FZ/DN、累積 FPSR、上下文狀態及擴充和控制位元拒絕。`NeverDAArch64MemoryTests` 涵蓋每個跨頁偏移、觀察器順序與停止、權限拒絕、別名及恢復後的向量輸入。`NeverDUnicornStateTransferTests` (`UnicornStateTransferCases.def`, `CapturesDeclaredWidthsWithoutStaleUpperBits`) 在真實執行後注入每個純量與向量讀取失敗。不可用的原生傳輸明確略過；測試與交叉編譯無法取代 ARM64 KVM/WHP 實機證據。

`NeverDAArch64MemoryTests` 在兩種權限層級下涵蓋 Unicorn、KVM、WHP 的 18 種純量及成對指令，檢查所有跨頁偏移、符號延伸與寬度結果、觀察器順序、第二頁權限不足或缺失、明確消費故障後重試、重複實體別名，以及別名替換後的上下文還原。修改前已重現合法跨頁載入遭拒的情況。無法使用的後端明確跳過；Unicorn 驗證及交叉編譯不能取代 ARM64 KVM/WHP 實機證據。

`NeverDDriverGuardMetadataTests` (`DriverGuardCases.def`) 檢查零旗標的未啟用 CFG 中繼資料、兩種載入位址下不變的回退指標、無效指標槽/目標及缺失重定位。執行案例明確選擇 Unicorn/KVM/WHP，並使用 `driver-strict` 和 `checked-x64-v1`；不可用的後端分別略過。`DriverPublicCLICases.def` 為 CLI 與相容的 v1 C API 比較選擇 `--backend unicorn`。原生後端與 `auto` 選擇保留獨立的公開介面涵蓋範圍，主機 API 不可用時不會靜默回退。

checked Unicorn 使用 `MachineRunControl`：ARM64 維護、客體執行與完整狀態回讀共用一次單步額度。`UC_HOOK_CODE` 在指令入口檢查借用的停止權杖和期限；同步引擎呼叫返回前解除 hook 借用，機器單步則保留控制直到發佈狀態。Unicorn 與 WHP 暫存完整 CPU 狀態，並在成功步驟發佈前檢查同一控制條件。WHP 在準備前只建立一次額度。已確認的 x64 CPU 例外優先於回讀期間到來的停止要求。回讀取消時，checked RAM 交易捨棄推測寫入；非受限軟體契約不變。 `MachineInterruptedError` 區分已確認取消與主機或回讀失敗。共用 checked CPU 返回 `Stopped` 或 `Deadline`，保留 CPU/RAM 並允許重試；真實故障即使伴隨停止要求也仍是 `BackendFailure`。

狀態回讀回歸： `NeverDUnicornStateTransferTests`, `NeverDUnicornMachineControlTests`: `StopDuringCaptureCannotPublishAndAllowsRetry`, `ExpiredCaptureCannotPublishAndAllowsRetry`, `CompletedStoreCannotPublishCancelledCapture`, `StopDuringCaptureCannotHideRealGuestException`. `UnicornPublicCapture.CancellationKeepsTypedExitStateAndRAMConsistent`; `NeverDKvmStateTransferTests`: `PublicCancellationRetainsStateRAMAndFailurePriority`.

`NeverDUnicornMachineControlTests` 在真實 x64 和 ARM64 引擎的兩種權限級執行 `UnicornMachineControlCases.def` 中的原始儲存指令。`RejectedEntryPreservesStateAndRAMAndAllowsRetry` 檢查單步前取消、實際客體入口處停止或期限到期、全部輸入狀態與 RAM 保持不變，以及隨後成功執行一次儲存。測試專用入口包裝不需要虛擬機監控器，也不構成 ARM64/WHP 原生執行證據。

`RunDeadline::invoke` 在 WHP 入口已停止或逾期時拒絕呼叫主機，取消期間保留真實主機結果，並在釋放借用的停止標記前確認中斷回呼結束。KVM 和 WHP 在持有執行租約的呼叫執行緒上驗證完整擷取的私有狀態，然後分類同時到達的停止或逾時。真實主機錯誤、擷取失敗以及經過認證的 x64 CPU 例外保持較高優先順序。一般成功狀態在取消檢查結束前保持私有；已確認的中斷捨棄推測性的 CPU/RAM 效果並允許重試。準備、原生執行和擷取共用一次單步寬限。這些控制提供協作式取消，不保證硬性實際時間上限。

`NeverDRunControlTests` 包含可攜式 `NativeEntryTests.cpp` 和 Windows 啟用 WHP 時的 `WhpEntryControlTests.cpp`。記憶體主機回呼驗證拒絕入口、重試、晚到取消、真實錯誤保留、完成結果優先順序和已確認的回呼生命週期，無需 Hyper-V。`NeverDKvmRunTests` 檢查呼叫執行緒完成、錯誤優先順序及重入拒絕。真實 `NeverDKvmStateTransferTests` 執行 `KvmStateTransferCases.def` 原始指令；`ActualCPUExceptionOutranksStopDuringCapture` 和 `PublicCPUExceptionOutranksStopDuringCapture` 在真實暫存器/XSAVE 讀取後停止，並保留除零例外、原始上下文、RAM 和明確恢復。Wine 上採用 Windows ABI 執行的可攜式測試僅提供執行緒及控制協定證據，不證明原生 WHP 執行。不可用的原生後端仍明確略過。

`NeverDInstructionFetchTests` 透過 Unicorn、KVM 與 WHP，在核心態與使用者態執行 x64/ARM64 checked 程式。`InstructionFetchCases.def` 涵蓋運算元形式切換、相對分支、客體與主機經程式碼別名寫入、上下文還原、權限撤銷、獨立頁面儲存、頁尾預讀、無效或截斷編碼及遞迴執行拒絕。Windows 原生 CI 要求所有 x64 WHP 案例通過。無法使用的主機/ISA 組合明確略過；可攜式 ARM64 執行不構成原生 ARM64 支援證據。

`RepeatedOperandsSurviveCodeWorkingSetEviction` 在執行較大的程式碼集前後，重複驗證運算元、記憶體掛鉤及相對分支。受檢執行僅在目前指令位元組一致時重用有容量上限且自行持有的 Capstone 中繼資料；每一步仍讀取目前位元組並檢查執行權限。快取命中保留完整運算元詳情及解碼器別名。

`WhpStateTransferTests.cpp` 對兩代 XSAVE API 注入暫存器傳輸，檢查精確變更組、完整擷取、填補忽略、部分失敗、取消、例外優先順序與分區重建。`ContinuedStepsReuseCapturedRegistersAndFP` 統計省略的安裝；`PartialTransferFailuresPreserveStateAndForceFullRetry` 要求完整恢復。這些是協定檢查，而非原生執行證據；既有原生 FP、狀態轉換、驅動及 ring3 測試仍屬必要驗證。

`CancelledDirectRunPublishesACompleteBoundary` 驗證 direct 執行確認取消後發佈的完整狀態。`FailedDirectCapturePreservesStateAndForcesFullRetry` 要求取消期間暫存器、XSAVE 或中繼資料擷取失敗時保留呼叫方狀態，隨後完整重試；兩代 API 都不得發佈部分暫存器前綴。

`WhpStateTransferCases.def` 也涵蓋合併後 32 個暫存器讀取中每個部分前綴失敗，以及全部七個中繼資料欄位衝突。兩代 XSAVE API 都必須保留呼叫端狀態並在重試時完整還原。同一套測試核對每步只有一次暫存器讀取，並從該讀取補齊 XSAVE 省略的中繼資料。

`windows-pe64-v1` 支援有界 Windows x64/ARM64 主控台程序，包括 PEB/TEB、靜態與動態 TLS、`DllMain`、具名 Win32 API 和明確的無環 DLL 圖。客體模組支援依名稱／序號匯入程式碼與資料、DIR64 重定位、轉送匯出及真實載入器串列身分。`LoadLibraryA`／`LoadLibraryW`、`FreeLibrary` 和 `GetProcAddress` 使用設定的模組目錄。CRT／GUI、ARM64 以堆疊框架為基礎的使用者態 SEH、執行緒及通用 Windows 應用程式相容性仍待完成；原生 ARM64 KVM/WHP 證據仍缺失。

輸入總位元組與映像總範圍各受 `memory_limit` 限制，執行期映射也計入映像預算。準備階段共用 65,536 筆紀錄、64 MiB 中繼資料讀取、名稱長度及整體截止時間；阻塞主機 I/O 無硬即時保證。原創 EXE→DLL→DLL 樣例驗證重定位指標、序號呼叫、共享資料、API 指標身分、`MEM_IMAGE`、載入器串列及 EXE TLS 掛接／分離。`NeverDWindowsProcessTests` 包含直接原生 Windows 對照，`NeverDPEProgramExportsTests` 驗證畸形資料與預算，`NeverDProcessPublicTests` 驗證 C ABI/CLI 目錄一致性。不可用後端明確略過。

`WindowsProcess.ClockServicesUseConsistentUnitsAndPreserveLastError` 執行原始 x64/ARM64 PE 中的 `QueryPerformanceFrequency`、單調計數器、FILETIME、回繞 tick 計數和相對延遲呼叫。`WindowsProcess.UnmodeledDelaysStopWithoutClaimingCompletion` 驗證警覺、正數絕對時間及 INT64_MIN 間隔在完成前遭拒絕。`NativeWindowsOracleRunsTheSameExecutable` 也在 Windows 上直接執行成功的時鐘情境；兩項客體回歸均納入停用 Unicorn 的 KVM/WHP 必測清單。 原始樣例明確污染 `BOOLEAN` 參數暫存器未使用的高位元，並以明確的 64 位元型別定義常數，防止 Windows ABI 截斷紀元值與 INT64_MIN。

`ARM64 native backend build` 使用固定版本的 LLVM 原始碼，在 `ubuntu-24.04-arm`（KVM）和 `windows-11-arm`（WHP）上停用 Unicorn 並編譯 `NeverDEmulationNative`。`audit_native_backend_build.py` 核對每個宣告的原生原始檔、啟用的後端定義、編譯命令、ARM64 ELF/COFF 物件及雜湊。`probe_native_host.py` 記錄主機初始化能力與資源清理；能力不可用會明確記錄，初始化錯誤會使工作失敗。這些工作驗證編譯與主機初始化，尚不構成客體執行證據。 `NeverDCapstoneCompilerOptions.inc` 將限定詞診斷選項限定於 Clang 的 C 編譯；GCC 與 MSVC 保留各自的警告規則。 `arm64-native-build.yml` 可單獨執行這些 ARM64 元件建構與初始化探測，不啟動完整 x64 CPU 驗收。 建構審計會先正規化原始碼與建構目錄，再比對路徑，包括 Windows 8.3 別名。 ARM64 元件工作會在建置稽核前明確啟用選定的 KVM 或 WHP 後端。

`WindowsTestExecution.def` 將 Unicorn ARM64 的 `WindowsExclusive` 對照設為 `RUN_SERIAL`。CTest 策略避免它與其他客體負載爭用資源，保留原有 60 s 客體截止時間及全部結果、暫存器、權限和原生摘要檢查。

`run_native_cpu_methods.py` 依據 `NativeMethodExecution.def` 驗證布林屬性 `RUN_SERIAL`，並在方法分組及跨次執行契約中保留該約束。各方法依序執行；子程序尚未結束時不會啟動下一項。未知屬性及遭修改的分片契約仍會使驗證失敗。

`WindowsProcessLifetime` 在相同 CPU 與執行預算下，依相依順序執行 DLL TLS 回呼及 `DllMain`，再執行 EXE TLS 與進入點。各模組具有獨立 TLS 索引與對齊區塊，從完成重定位和匯入繫結的映像複製，共用 64 KiB 空間。TLS 保留參數為零，啟動／程序結束的 `DllMain` 接收不透明非空值。明確程序結束依載入器串列的反向順序分離已完成初始化的 DLL，再執行 EXE TLS 結束回呼，即使 EXE 初始化尚未執行。啟動 `DllMain(FALSE)` 以 `0xc0000142` 結束，不發送分離通知。故障和預算耗盡不捏造清理。含客體 DLL 的 PE 進入點返回需要尚未支援的執行緒終止，因此明確停止。非零 `SizeOfZeroFill` 仍不支援；實際 TLS 範本中的零初始化位元組受支援。 無進入點 DLL 接收 TLS 掛接通知，但不接收程序分離通知。

`WindowsProcessExports` 為靜態匯入和 `GetProcAddress` 共用名稱／序號解析，涵蓋程式碼、資料、別名與鏈式轉送。 只有實際引用的啟動轉送會引入目錄模組及初始化相依；未使用的轉送不載入檔案。 匯出名稱區分大小寫；名稱缺失回傳 NULL／錯誤 127，直接查詢缺失序號（含空洞）回傳 NULL／錯誤 182，查詢參數為空指標回傳錯誤 87，成功保留 LastError。 未知模組控制代碼仍不支援。 有界 API 清單依精確提供者／名稱一次保留呼叫入口。 解析檢查每個映像的即時 PE 標頭與匯出中繼資料，拒絕修改或不可讀位元組，轉送鏈最多 64 項，並共用準備階段剩餘中繼資料額度及執行期限。 轉送到空洞時回傳目標映像基址並保留 LastError；轉送到零序號回傳錯誤 87。 回傳基址是資料位址，不授予映像標頭執行權限。 執行期轉送可載入設定目錄中的模組，並在回傳查詢結果前完成初始化。仍不支援即時改寫匯出表。

`WindowsProcessLoader` 從 `windows.modules` 載入 ASCII DLL 基底名稱，統一管理明確參考、共用相依與啟動模組保留。重複查詢轉送匯出不會增加額外參考。模組目錄槽位在重新載入時使用新的駐留世代。TLS 與 `DllMain` 在同一 CPU 上、暫停 API 的堆疊框架下方執行；還原暫存器保留客體記憶體寫入，並使用即時返回位址。動態附加／分離的保留指標為零。顯式載入期間的附加失敗在清理後回傳錯誤 1114，並保留已成功的獨立巢狀載入。卸載釋放映像映射與 TLS，重新載入恢復原始映像內容。模型之外對載入器串列或 TLS 指標的修改會明確失敗。失敗與重新載入皆不會重設檔案、映像及中繼資料工作額度。系統提供者以已映射 PE 的基址作為模組控制代碼。檔案系統搜尋、非 ASCII 路徑、`LoadLibraryEx` 旗標、循環匯入及正在初始化或卸載之同一模組的重入轉換仍不支援。

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` 共用 PEB 程序參數中的即時客體環境區塊。名稱限 ASCII 且忽略大小寫，值為 UTF-16。修改前驗證輸入、容量及可寫記憶體。快照不受後續修改影響，釋放時回收客體記憶體。模型的環境區塊上限為 64 KiB；字串與展開操作有明確邊界並檢查工作負載期限。未知指標歸屬、格式錯誤的環境區塊、ANSI 字碼頁及展開緩衝區重疊仍不支援。`WindowsEnvironmentTests.cpp` 在可用後端比較原創 x64/ARM64 範例，CI 必須執行獨立的原生 Windows 對照。

`WindowsProcessHeap` 統一管理程序堆積的配置、`HeapReAlloc`、釋放和大小查詢。調整大小保留原有有效資料；`HEAP_ZERO_MEMORY` 清零新增位元組，`HEAP_REALLOC_IN_PLACE_ONLY` 禁止搬移。重新配置失敗時保留舊區塊，傳回 NULL 並設定 `ERROR_NOT_ENOUGH_MEMORY`（8），與原生觀測一致。獨立頁記憶體使縮減和釋放能歸還容量，分階段擴充及有界複製檢查工作負載期限。自訂堆積、例外產生旗標、未知歸屬及無法存取的複製或清零範圍均明確停止。`WindowsHeapTests.cpp` 涵蓋兩種 ISA、強制搬移、預算重用及失敗原子性；CI 也在原生 Windows 上執行同一原創 EXE。 PE 批次案例採用測試框架共用的 120 秒 CTest 外層時限，每個客體工作負載仍有獨立的有限預算。堆積範例為每個程序保留 20 秒，讓 WHP 完成全部資料驗證。

`WindowsSystemModules` 為兩種 ISA 建立有界的 `ntdll.dll`、`kernelbase.dll` 與 `kernel32.dll` PE64 模型映像。ASCII `GetModuleHandleA` / `GetModuleHandleW`、`LoadLibraryA` / `LoadLibraryW` 和 `GetProcAddress` 共用映射基址；PEB/LDR 與 `MEM_IMAGE` 描述相同映像。靜態匯入、名稱查詢與客體 DLL 轉送使用相同 API 跳板及匯出解析器。提供者固定駐留，不執行客體初始化回呼，普通客體 DLL 全部卸載後不會阻止進入點傳回。標頭或匯出中繼資料改變會停止查詢。未知系統匯出名稱與非零系統序號查詢明確停止；已建模名稱的大小寫不符及空名稱傳回錯誤 127，空指標查詢傳回 87。產生的位元組與位址屬於模型策略，不重建特定 Windows DLL 配置、原生序號或跨提供者別名。`WindowsSystemTests.cpp` 對照原始 x64/ARM64 EXE 與原生 Windows，並獨立觀察八次初始執行緒傳回。

`WindowsSectionFixture.inc` 檢查兩個獨立映像檢視、控制代碼重用、關閉後的讀取、寫入後的檢視隔離、解除映射及原駐留模組的保留。負例涵蓋命名空間、存取權限、固定位址與位移。`WindowsThreadFixture.inc` 分別檢查親和性與隱藏狀態、精確長度及含雜值的參數高位元。原始樣本亦納入 Windows 原生對照；缺少 `KnownDlls` 命名空間的 Wine 無法驗證 section 情境。

`WindowsProcessExceptions` 在同一 CPU 與程序預算內實作 `AddVectoredExceptionHandler`、`RemoveVectoredExceptionHandler` 和 `RaiseException`。有序處理器可註冊或移除處理器、觸發巢狀例外、呼叫已建模 API、載入 DLL 及結束程序。x64/ARM64 資料存取例外與 x64 整數除法例外可在驗證客體對 `CONTEXT` 的修改後恢復；一般暫存器、SIMD 與受支援的浮點狀態會保留。軟體例外經模型提供者中的實際返回指令繼續執行。模型最多保留 128 個註冊項、巢狀 16 層。非法處置值、遭修改的例外指標、不支援的內容欄位及超限皆明確失敗。ARM64 以堆疊框架為基礎的 SEH／展開、偵錯器派送及執行／防護頁例外仍不支援。`WindowsExceptionTests.cpp` 將原創 EXE／DLL 情境與原生 Windows 比較；原生 ARM64 KVM/WHP 證據仍待補齊。 軟體例外記錄帶有 `EXCEPTION_SOFTWARE_ORIGINATE`（`0x80`），與呼叫者傳入的不可繼續旗標分別處理；原始 Windows 執行檔精確核對軟體例外和硬體例外的旗標值。

`WindowsProcessContext` 保留每個派送框架的來源。已支援的 x64 資料存取和除法故障在 `CONTEXT.EFlags` 中呈現 RF（`0x10000`）；`RaiseException`（包括軟體拋出的存取違規碼）保留目前上下文。來源資訊貫穿 VEH/VCH 和 SEH 搜尋／展開。合法繼續執行時還原不含 RF 的邏輯 CPU 旗標；客戶修改 RF 會在發布狀態前被拒絕。此受限設定不模擬指令中斷點或客戶控制的 RF。`WindowsExceptionTests.cpp` 檢查儲存記錄、還原，以及拒絕時 CPU／RAM 不變。

Windows ring3 依獨立原生觀測，將 checked x64 的 `operand_alignment` 故障映射為 `STATUS_ACCESS_VIOLATION`，參數為 `[read, UINT64_MAX]`，儲存指令亦相同。原因由 CPU 層提供，Windows 不憑向量 13 猜測或重新解碼指令。`WindowsAlignmentProcessTests.cpp` 執行原始 PE 指令，涵蓋 72 種故障情境及 9 次位址修復重試（`72 + 9`），檢查 PC、RF、XMM 與 RAM。未分類或欄位不一致的故障仍會拒絕。程序與驅動程式故障報告保留可空的 `cause` 及十六進位 `error_code`，區分缺失與零。此派送適用於 checked x64 使用者態執行契約。 每次故障或修復重試後，範例都會匯出完整的 4096 位元組頁面；宿主核對全部 81 份快照及實際完成計數，來賓時限保持不變。 原生程序及初始執行緒觀測使用 `CREATE_DEFAULT_ERROR_MODE`：GoogleTest 會啟用可繼承的 `SEM_NOALIGNMENTFAULTEXCEPT` 旗標，使 Windows 自動修復正在測量的故障。因此原生驗證使用系統預設行為，避免測試框架策略干擾結果。

`AddVectoredContinueHandler` 與 `RemoveVectoredContinueHandler` 管理獨立的有序串列，與例外處理器共用最多保留 128 個註冊項的限制。向量例外處理器接受繼續執行後，繼續處理器讀取同一份可修改的例外記錄與 `CONTEXT`；最終內容驗證在這些回呼完成後進行，包含巢狀例外與 DLL 通知。兩類處理器的控制代碼不可交叉移除。`WindowsContinuationTests.cpp` 將順序、提早結束派送、增刪、內容修復、巢狀派送、載入器回呼及程序結束的原創 EXE 案例與原生 Windows 比較。已測 Windows x64 向量處理路徑允許在設定 `EXCEPTION_NONCONTINUABLE` 時繼續執行；這不代表以堆疊框架為基礎的 SEH 行為。原生 ARM64 執行仍未驗證。

`RtlCaptureContext` 已透過 `kernel32.dll` 和 `ntdll.dll` 支援 x64、ARM64。共用的 `WindowsProcessContext` 與 `IntegerABI` 保存呼叫者 PC/SP，不修改 CPU 狀態或 LastError。原生 Windows 觀察確認 x64 旗標為 `0x10000f`，未涉及的 home／除錯／向量儲存保持原樣，x87 位址欄位保留傳統的低 32 位元；ARM64 從 LR 保存 PC，並清零記錄中的 X0/LR。暫存器、SIMD 與浮點控制來自客體；x64 選擇子和 MXCSR 能力遮罩遵循設定的客體 CPU。無效、未對齊或部分無法存取的目標記錄在寫入前明確失敗。`WindowsContextTests.cpp` 涵蓋靜態匯入、提供者查詢、VEH 回呼、跨頁輸出及失敗原子性。`scripts/check_windows_context.py` 在原生 Windows x64、ARM64 上執行原創程式，並另外驗證非空 x87 狀態。這些 ARM64 API 觀察不代表原生 KVM/WHP 執行驗證。內容還原、堆疊回溯和動態函式表仍待實作。 `WindowsProcessServices.def` 宣告精確的模組限制：模型在 `kernelbase.dll` 中查詢此符號時傳回 `ERROR_PROC_NOT_FOUND`（127），與原生觀察一致，不憑空新增匯出。 [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` 使用 `os/windows/exception/` 中共用的 `X64SEH`（`NeverDEmulationWindowsException`，無需啟用驅動環境），處理 x64 `__C_specific_handler` 和 UNWIND_INFO V1。VEH 搜尋結束後支援篩選器、finally 回呼、非區域處理器跳轉、巢狀／衝突展開與重定位 EXE/DLL 堆疊框架，保留非揮發 GPR/XMM 狀態。篩選器選擇繼續執行時，VCH 使用同一份 `CONTEXT`。`WindowsSEHTests.cpp` 將 23 個原創情境與原生 Windows 比較；KVM/WHP/Unicorn 共用這些語意。派送在程序預算內重新驗證映像世代、標頭、展開／範圍位元組、語言處理器程式碼區域及 IAT 繫結。中繼資料遭修改或保留的映像被卸載時明確失敗。ARM64 框架式 SEH、C++ EH、動態函式表、通用 RtlUnwind/NtContinue、跨載入器／VEH／VCH 回呼邊界展開仍不支援。

當記錄包含 `EXCEPTION_NONCONTINUABLE` 而 x64 篩選器傳回 `EXCEPTION_CONTINUE_EXECUTION` 時，系統使用新上下文派送 `STATUS_NONCONTINUABLE_EXCEPTION`（`0xc0000025`，旗標 `0x81`，關聯記錄指標為空）。先重新執行 VEH，再從保留的邏輯堆疊重新搜尋，在相同深度與執行預算內保留 finally 順序及 EXE/DLL 框架身分。23 個原生情境包含 21 個成功執行及兩個終止情境：即使還原原始 `CONTEXT`，VEH/VCH 接受繼續這個二次例外後，它仍未處理。模型將此結果回報為執行期失敗。軟體例外位址等於儲存的 PC；內部派送器位址及暫存器配置由模型定義。 [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

`WindowsDynamicTests.cpp` 使用原始 x64/ARM64 DLL 與 EXE，比對獨立原生 Windows 觀測，涵蓋參考計數、共用相依、巢狀載入、附加失敗清理、轉送查詢、程序退出、無入口 DLL 及重新載入時的 TLS 初始化。額外回歸拒絕遭修改的載入器中繼資料與失效程式碼指標，保持累計準備額度，並確保中斷 API 的結果仍未完成。Windows CI 強制執行原生對照與 WHP 案例；交叉編譯及 Unicorn ARM64 不代表原生 ARM64 執行驗證。

`GetProcAddress` 轉發鏈任一位置缺少程式庫皆傳回錯誤 127；顯式 `LoadLibrary` 載入目錄中缺少的模組傳回 126。原生對照與各可用後端均斷言全部 41 個已宣告載入情境；Windows 上每種 DLL 變體都重複 16 次驗證全部卸載後從入口返回。 `GetProcAddress` 轉發目標初始化失敗也在清理後回傳 127。行程分離回呼保留退出呼叫端的堆疊內容。

`WindowsExportTests.cpp` 使用原始 x64/ARM64 DLL 與 EXE，驗證轉送的程式碼／資料／序號呼叫、別名、初始化查詢、重定位、大小寫敏感的缺失項、LastError、循環與非駐留目標、無效指標，以及成功查詢後的中繼資料修改。同一 EXE 有獨立原生 Windows 對照；原生 CI 強制執行 WHP 案例。C ABI／CLI 測試比對完整報告。原生 ARM64 硬體證據仍待補齊。 具有及不具有匯出表的 EXE 變體涵蓋兩種相依圖、PEB 串列順序、結束通知順序，以及名稱／序號／空指標的錯誤碼。

`WindowsLifetimeTests.cpp` 將固定通知序列與獨立原生 Windows 程序及 KVM/WHP/Unicorn 執行比對，涵蓋正常結束、進入點返回、兩個 DLL 初始化失敗、四處提早結束及無進入點 DLL。另驗證回呼故障、共用預算、重定位 TLS 欄位及 TLS 總容量。原生進入點返回探針保留初始執行緒控制代碼，重複64 次核對執行緒結束碼及精確執行緒／程序通知序列。觀察後終止其餘子程序執行緒，不將程序結束碼視為進入點返回值。

`NeverDUnpackTests`、`NeverDUnpackExecutionTests` 和 `NeverDUnpackPublicTests` 涵蓋加殼映像的還原；參見[脫殼](unpack.md)。`UnpackGeneratedTests.cpp` 用測試自己加殼的程式，在 x86-64 和 ARM64 上檢查入口規則。`X64ReturnPrefixTests.cpp` 在每種傳輸上檢查雙位元組近返回，並確認其它帶前綴的返回仍被拒絕。`WindowsDeferredTests.cpp` 檢查不透明入口與已停止行程的觀察；`ExecutionSessionTests.cpp` 檢查執行監視。 `DirectX64Tests.cpp` 另驗證部分頁監視、跨頁取指、恢復後僅執行一次、服務邊界、非法指令和逾時狀態。

`DirectX64.UnobservedStoresInvalidatePhysicalWriteWitnesses` 檢查未設定寫入監視時的改值、同值及還原原值寫入。直接執行保守地使舊的實體寫入歷史失效；無效指令和逾時退出亦然。停止後可建立新歷史，執行監視及已提交寫入通知維持原有行為。

`LiveHeapReferencesCannotPublishAnOrdinaryRecoveredImage`、`ExplicitSnapshotsKeepExternalHeapDependenciesVisible` 與 `ReleasedHeapStateDoesNotBlockRecovery` 在可用的逐指令與直接執行後端上比較獨立編譯的啟動及入口行為。`HeapReferencesInCapturedTLSCannotBeDiscarded` 涵蓋僅存在於 TLS 的相依性。公開介面測試要求拒絕時保留既有輸出檔案，並驗證 C API 與 CLI 的明確快照一致。位址匹配是保守證據，不是原生執行證明。

`DirectServiceBindingsRequireAnExplicitSnapshot` 涵蓋首次在擷取入口前後使用直接服務編號的情況；C API 與 CLI 也驗證拒絕時保留既有輸出。

`PrivateHeapDestructionReleasesOnlyOwnedBlocks` 驗證移動後的配置所有權、跨堆積拒絕、失效控制代碼及存活堆積容量的重用。

`UnpackLibraryTests.cpp` 在測試內替獨立 x64/ARM64 DLL 加殼，檢查相依順序、一般及產生的 TLS 回呼、附加失敗清理、輸入/宿主身分、自身檔案存取、匯出名稱/序號/資料/轉送器及無自身匯入。原生 Windows 透過獨立 EXE 載入原始和重建 DLL，並呼叫宣告的匯出；受檢與直接 WHP 案例均為必測。`CompletedGeneratedTLSCallsRequireTheAttachABI` 拒絕變更入口或參數；`GeneratedCallsNeedTheirReturnedStackAtTheContinuation` 拒絕錯誤返回堆疊。這些驗證涵蓋脫殼行為，不涉及去虛擬化。

`ExportObserver` 也觀察駐留來賓相依的可執行匯出；建模提供者仍透過服務分派觀察。輸入映像自身匯出被排除。模組變更會更新觀察點，每次修復仍須由即時匯出身分授權。發現紀錄不超過宣告的匯入上限。DLL 夾具同時要求修復系統 API 與來賓相依的跳板，並透過原生載入驗證不殘留模擬位址。

`WrappedEntriesRequireExplicitTransferEvidence` 涵蓋 DLL 包裝器透過更深的堆疊呼叫復原入口。預設結果仍為 `no_entry`；透過 `transfer` 選取該已觀察呼叫後，可重建可載入 DLL。僅憑深層呼叫無法區分入口與初始化器。

`WindowsDeferred.EarlierTLSCallbackMayGenerateALaterCallback` 要求獨立的 `.gentls` 區段具有 `IMAGE_SCN_CNT_UNINITIALIZED_DATA` 旗標，大小與宣告的緩衝區範圍完全一致，原始資料長度與指標皆為零。`WindowsDeferredCases.def` 統一定義儲存與組合語言，普通 `.data` 保持獨立。產生回呼與產生入口兩種情境皆保留 x64/ARM64 的嚴格拒絕及延後執行檢查。

`ExtendedRegistersLoadOrdinaryImportsAgain` 以受檢及直接 x64 執行驗證緊湊與帶填充的 R8-R15 導入載入。低暫存器案例涵蓋前置 REX 形狀位元組與僅含 CALL 的位址輔助常式；填充呼叫會跳過 CALL 後的任意位元組。`ImportCallHelpersCannotDiscardPersistentEffects` 要求持久副作用仍可觀察。`PERebuildTests.cpp` 拒絕缺少起點、結果證據及重疊起點，並保留六至八位元組視窗的精確 API 返回位址。

`OpaqueExportCallsAreRepairedBeforeTheExplicitStop` 還原純呼叫而不繞過未知 API。`ExportObservationIncludesTheOpaqueBoundary` 涵蓋靜態、動態與序號導出，保持執行和服務日誌不變。`OpaqueExportObservationPreservesAnUnreadableReturn` 要求缺少的返回資訊保持缺少。

`ExportIdentitySurvivesRebindingAndLateResolution` 改變不透明匯出的繫結順序，並在入口之後解析匯出。checked/direct x64 案例要求正確的 API 身分，並保留明確的 unsupported-service 停止。

Windows 虛擬記憶體新增 `VirtualAlloc`、`VirtualFree`、`VirtualProtect`、`VirtualQuery` 及目前行程的 `FlushInstructionCache`。OS 層管理保留區域，`AddressSpace` 統一管理已認可頁面、權限和實體儲存。測試涵蓋動態程式碼改寫、存取錯誤和記憶體額度回收。

`WriteProcessMemory` 對不超過 4 KiB 的目前處理程序寫入，遵循 x64/ARM64 原生實測的已認可頁面語意。它保留各區域的權限、已複製前綴、位元組數和 LastError，包括 `ERROR_NOACCESS`、`ERROR_PARTIAL_COPY` 以及 RX 前綴寫入後傳回成功的情況。`WindowsMemoryWriteTests.cpp` 檢查全部 25 種權限組合；`check_windows_memory_write.py` 在原生 Windows CI 上驗證同一份原創可執行檔。未認可的目標區域仍明確不受支援。

`NeverDEmulationWindowsProcess` → `os/windows/process/`; `NeverDWindowsProcessTests` + `NeverDProcessPublicTests`: [windows-pe64-v1](process-emulation.md#windows-pe64-profile).

外部寫入分離回歸涵蓋精確及不足預算、部分字、大小端、未觸及記憶體的身分、完整仿射槽邊界、晚到前驅覆寫與預設失效。公開 C API／CLI 檢查 v6 版面相容性和無效域。HighC、LLVMC 輸出均於 O0／O2 檢查回傳值、記憶體、堆疊與保留狀態；這些測試不等於原生等價證書。

有限分派迴歸涵蓋暫存器與框架內階段、兩種位元組序、確實可達的非法分支、後到前驅、耗盡的內層條件及相鄰探索預算。目標次數測試涵蓋算術關聯、巢狀迴圈、解碼模式、循序落入計數、總工作上限及舊旗標優先權。CLI 在 O0/O2 下執行兩種 C 路徑與原始碼 ABI；C/Python v8 測試檢查配置、非法欄位及未來尾部忽略規則。 迴歸亦驗證：大型無關有限選擇器之後的原生條件仍有可用探索預算，且最後一次允許的細化優先用於已提出的產生者候選。

`NeverDLLVMCPhiTests` 在 O0/O2 下執行獨立及交叉相依的迴圈更新，涵蓋零次迴圈、迭代邊界和隨機全位寬初值。可讀性斷言要求獨立更新不產生快照區域變數，複合交換只保留必要快照。既有分支、switch、移動分支體及交換迴圈案例繼續驗證實際選取的邊與同時指定語意。

`LLVMCInternalExitRegions` 新增5個獨立測試，涵蓋兩種退出極性、零次迴圈、退出邊和回邊的平行交換、迴圈頭/內部退出的四種巢狀組合，以及迴圈頭/本體/回邊區塊的觀察順序。共用目標出口和提前繼續路徑驗證可執行回退；有效迴圈之後遇到不支援區域時，不得發布部分結構化結果。整個模組與單函式輸出須一致且不修改 LLVM。原始 LLVM 和產生的 C 在 O0/O2 下與獨立無號 oracle 比對，共294,912次呼叫，C 啟用未定義行為陷阱。

`NeverDLLVMCPhiTests` 也驗證共同迴圈出口的不同後繼 PHI 對、有序觀察呼叫、輸出記憶體及呼叫者 IR 不變。整模組與指定函式的 C 都在 O0/O2 下對照獨立參考實作執行。不同退出判斷與額外分支前驅涵蓋保守處理。

`NeverDLLVMCPhiTests` 使用獨立 O0/O2 oracle 檢查多回邊迴圈運算合併、觀察呼叫順序、修改記憶體的呼叫前之值快照、窄位寬回繞及符號擴展。涵蓋整個模組與單一函式輸出且呼叫端 IR 不變，以及輸入衝突、共用根、poison 標註、未定義運算元、變數位移、受限制 intrinsic、例外函式及預算不足時完整拒絕。只有所有輸入運算一致才可合併旋轉呼叫。

`NeverDLLVMCPhiTests` 也在 O0/O2 下執行結構化純量區域：區塊順序打亂的巢狀迴圈、菱形分支、零次迭代、窄整數回繞、迴圈頭觀測呼叫、PHI 交換、存活的外層變數、共用步進值及漏斗位移端點。測試檢查來源 IR 不變、合併後僅三個區域變數，以及多出口、不可約與過大圖形的可執行回退。這些案例為獨立合成；原始碼輸出本身不構成原生復原證明。

`NeverDLLVMCValueTests` 在 O0/O2 下，將具型別的純量迴圈 C 與直接獨立編譯的 LLVM 對照執行，並為產生的 C 啟用未定義行為陷阱。邊界值及確定性全位元寬度輸入涵蓋窄整數乘法、位移前回繞、擴寬乘法與右移、寬整數截斷成布林值、有號比較與擴展、優先順序、條件運算式、布林運算、不支援操作的回退及深運算式的實體化。測試也檢查呼叫端 IR 不變，以及冗餘轉型已移除。

`NeverDLLVMCPhiTests` 與 `NeverDLLVMCValueTests` 涵蓋位元組計數器遞增遞減回繞、合併後的退出值、迴圈外的內聯使用、存活外層變數及 PHI 快照。獨立 O0/O2 檢查啟用未定義行為陷阱，驗證複合加法、反向減法拒絕、窄乘法及布林遮罩。巢狀區域測試要求計數器在迴圈內宣告、結果變數保持獨立，且不修改來源 LLVM。 可執行命名回歸讓外部函式與首次產生的結果變數及計數器同名，驗證呼叫與觀察副作用都被保留。

`NeverDLLVMCValueTests` 檢查加減和位元運算中兩種單位元分支位置、未變的基底值、內聯舊值依賴、已具體化的條件快照、窄整數真假判斷、非單位元分支及共用選擇值。產生的 C 在 O0/O2 下與獨立編譯的 LLVM 對照執行，並啟用未定義行為陷阱。`NeverDLLVMCPhiTests` 也檢查平行舊值快照，以及必須留在共用作用域的分支初值。呼叫端 IR 保持不變。

`NeverDUnicornDecodeTests` 檢查 AVX-512/APX CPU 模型的 EVEX 暫存器保留位，以及 ROUND 記憶體異常優先級、狀態保留和恢復。獨立 Linux x64 主機程式確認了傳統編碼的對齊異常和純量/VEX 編碼的分頁異常。這些引擎測試不擴展 checked 指令准入，也不代表 APX 原生執行證據。

## ARM64 CPU 效能測量

使用 Release CPU 建置；明確指定 HVF 需要原生 ARM64 macOS，軟體對比需啟用 Unicorn。工具驗證每個結果，啟動單獨計時；雙 CPU 切換包含中間 API 呼叫與檢查，其餘執行負載不含設定與驗證。

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

重新建置前保存基準執行檔，使用 Python 3.11+ 交替測量。保留編譯設定、原始碼標籤、二進位摘要及所有樣本，測量期間不要並行編譯或測試。

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

入口計數為獨立診斷，會增加開銷，包含啟動探針；計數執行的耗時不得混入效能結果。局部負載不代表完整 OS 或跨架構效能。

[重現方法](../testing.md#reproduce-checked-arm64-cpu-measurements) · [HVF](macos-hvf.md)

`NeverDLLVMPrivateFrameTests` 涵蓋重疊寫入、所有入口路徑及迴圈回邊、保留的數值位址、外部輸出別名、未初始化／有序／未知記憶體、中繼資料，以及精確／少一單位預算下的原子拒絕。獨立 O0/O2 oracle 啟用未定義行為陷阱，比較完整回傳值、外部物件及框架位元組。編譯涵蓋 x86-64、AArch64、大端 AArch64 與 ARM32，不表示已支援這些架構的原生恢復。修改共用位址／副作用工具時，同時重跑 `NeverDByteMemoryForwardingTests`。

```sh
cmake --build build-release --target NeverDLLVMPrivateFrameTests NeverDByteMemoryForwardingTests --parallel 4
build-release/bin/NeverDLLVMPrivateFrameTests
build-release/bin/NeverDByteMemoryForwardingTests
```

`NeverDByteCellScalarizationTests` 涵蓋重疊字、兩條入口路徑與兩條回邊、寬及非二次冪位元寬度存取、兩種位元組序、儲存值選擇與 poison 義務保留、部分 poison 覆寫、完整使用圖拒絕，以及跨物件的精確/不足預算。一般 Thin/Deep 管線必須消除殘留陣列。獨立 O0/O2 oracle 對 8,192 個輸入的三個版本比較全部 24 個輸出位元組、周圍哨兵及回傳值，共 49,152 次呼叫，啟用未定義行為陷阱。x86-64、AArch64、大端 AArch64 與 ARM32 編譯檢查和原生執行涵蓋範圍分別記錄。修改共用記憶體契約時，應連同位元組轉送與私有框架測試一起執行此目標。

```sh
cmake --build build-release --target NeverDByteCellScalarizationTests --parallel 4
build-release/bin/NeverDByteCellScalarizationTests
```

`AndroidMutexTests.cpp` 使用獨立 O0/O2、一般/APS2/RELR 夾具測試三種 mutex、多等待者、喚醒後重新競爭、遞迴最終釋放、errno、原始事件、失效記憶體、死結及累計指令限制。相同案例於 Unicorn 與可用的 KVM/WHP/HVF 執行；不可用後端明確略過，不宣稱 Android 實機或平行 SMP 等價。

`HighControlFlowSemantics.DeepStableContainersPreserveEveryReturnPath` 使用獨立直譯器檢查 48 層區塊、迴圈、switch 和例外本體的進入及略過路徑，並以寬鬆的執行時間上限捕捉重複遞迴遍歷。這是結構化 HighIR 覆蓋；全映像方法恢復仍須獨立完成清單與相依性檢查。

`SwiftOnceSources.EarlyReturnsKeepExactObjCOnceThunkProofs` 涵蓋 ARM64/x64 中合併或分離 retain 呼叫的 thunk。`EarlyOnceCopyReturnsRequireTheSameCompleteTail` 拒絕變更儲存、缺少或重新排序 retain、有序載入、變更返回值及外部入口。`IgnoredNestedReturnCopiesDoNotObserveOnceContext` 檢查 void 回呼的兩條可行退出路徑，並在投影後重新驗證原始碼控制流程。

`HighControlFlowSemantics.ReturnTailCopyKeepsTheOuterLabelOwner` 使用獨立解譯器，比較同一位址在巢狀區塊中再次出現時進入與略過該區塊的路徑。`ReturnTailCopyIncludesTheFirstChildOfItsLabel` 保留合法的父陳述式與第一個子陳述式共用位址的情況及其指派。這些針對性檢查不能取代完整方法與原生相依性比較。

`JumpTailCopyKeepsTheOuterLabelOwner` 檢查跳轉尾部的相同歸屬規則。

`EarlyStringGetterReturnsKeepOnlyInertOnceAnchors` 檢查提前返回與 once 呼叫之間的空指令錨點，並拒絕其間的呼叫或儲存。

`SwiftOnceSources.ObjCThunkRootsShareTheNestedCallbackProof` 檢查共用根節點證明，並在葉節點開始觀察上下文後拒絕舊計畫。

`SourceABI.SwiftPointActionRequiresTwoDoublesAndContext` / `ObjCCallHints.CoreGraphicsPointActionsKeepSwiftFloatingCarriers` 涵蓋兩種架構，並拒絕變更提供者、弱匯入、衝突儲存及過期 ABI 載體。`HighCSourceCalls.SwiftCoreGraphicsPointActionsKeepCoordinatesContextAndOrder` 在 O0/O2 下執行產生的 C，以獨立 Swift 載體驗證函式檢查座標位元模式（含帶符號零、次正規數與 NaN）、接收者身分、呼叫順序和保護值。這些檢查證明呼叫 ABI，不代表上層方法已完整恢復。

`NativeSourceHints.CGContextCGRectMethodKeepsOrdinaryAndSwiftContextInputs` 驗證完整方法樹與精確載體，包括私有成員及拒絕的簽章。`SwiftFieldReceiver.CGRectMethodSelfKeepsItsLogicalParameterIdentity` 與 `CGRectMethodRejectsChangedEntryAndReceiverParameter` 涵蓋管線與發布重播，拒絕 self 索引、入口或參數型別的變更。編譯器記錄涵蓋四種 macOS/Mac Catalyst 目標；此入口宣告仍僅支援 arm64。 `HighCSourceCalls.SwiftCGRectMethodKeepsContextReceiverAndAllCoordinateBits` 在 O0/O2 下將產生的 C 與獨立 Swift 純量載體參考實作對照，驗證四個座標的完整位元模式、不同的 context/self 指標、單次呼叫與儲存保護。

`NeverDLowInstructionBoundaryTests` 可獨立執行 LowIR 指令來源測試，無須建置聚合提升測試的全部夾具。`BackwardSharedReturnEpilogueKeepsReturnAndCallerFrame` 驗證對齊 ADD 與後索引 LDP 堆疊釋放，包括由呼叫端恢復連結暫存器的情形；原始 RET X30 與共用入口仍獨立保留。`BackwardSharedReturnEpilogueRejectsChangedReturnAndOwnership` 拒絕其他返回暫存器、BR X30、缺失或未對齊的釋放、窄恢復、內部入口、修正、可寫或歧義映射、可重定位輸入及其他格式。解碼共用尾部不能證明原生 ABI：缺失呼叫端儲存或配置仍會使既有框架證明失敗。

`NeverDOwnInteriorCallTests` 涵蓋 x86 與 x86-64 函式直接 call 自身 unwind 範圍內標籤的情況，分別在 Microsoft x64 `.pdata` 條目、System V x86-64 DWARF FDE 與 i386 DWARF FDE 下測試。只為壓入返回位址而做的 call 會提升為壓堆疊加跳轉，x86-64 直線與迴圈兩種情形產生的 C 在 `-O0` 與 `-O2` 下以 AddressSanitizer 與未定義行為陷阱執行。返回時恰好彈出該 call 自身返回位址的目標仍是一般呼叫；切換堆疊之後的返回或低於入口堆疊指標的返回會被拒絕。從 i386 註冊鏈還原的範圍不能界定函式本體，因此其中的 call 仍是 call。

將目標判定為一般子程序前，返回位址槽檢查會拒絕重疊寫入、未知寫入、原子寫入及效果未證明的被呼叫函式寫入。PE、ELF 和 Mach-O 案例涵蓋返回位址的部分寬度破壞及 i386 擴寬記憶體位址。私有堆疊寫入、捨棄的返回位址和終止分支仍可通過驗證。

同一內部呼叫點的混合出口保留兩種行為：已證明的裸近 RET 彈出自身未被破壞的返回位址，並續接至精確位置；丟棄該位址的出口保留原有控制流程。`MixedExitsResumeOnlyTheMatchingInvocation` 涵蓋 PE/ELF/Mach-O x64 與 ELF i386，驗證最佳化及未最佳化 LLVM，並在啟用消毒器時執行 x64 C。配套案例涵蓋重複呼叫，並拒絕多個呼叫點共用 RET、獨立或例外入口、續接區塊揭露的新前驅、未封閉的間接出口、返回位址損壞、帶立即數清理堆疊的返回及語言執行階段中繼資料。每次重建 CFG 都須重新證明呼叫歸屬；這不授權共用 SEH 回呼返回。 非區域出口還須單獨證明父函式返回槽：外層 RET 必須在精確的入口 SP 處讀取原始入口返回位址。釋放過多堆疊空間，以及破壞或可能別名該位址的寫入均被拒絕；不重疊的私有寫入仍可通過。

`NeverDSysVCallContractTests` 以 QtXml 中 `QDomNode::save` 與 `QDomNode::isDocument` 的形態檢查 x86-64 System V 呼叫約定。摘要顯示會讀取某個引數暫存器的直接被呼叫者會收到呼叫者的值，包括原樣傳遞的傳入 `this`；虛擬呼叫會取得支配區塊載入 `RDI` 的物件；在某條路徑上不寫 `RAX` 就返回、在其他路徑上只傳遞被呼叫者結果的方法為 void；在比較鏈之前寫入 `AL` 的位元組在每條路徑上都是返回值。產生的程式在 `-O0` 與 `-O2` 下搭配 AddressSanitizer 與未定義行為陷阱執行。

`ObjCCallHints.CIImageAffineValueKeepsProviderAndPhysicalCopyCarrier` 檢查 CoreImage 提供方、CIImage 工廠、完整 48 位元組邏輯記錄與 x2 指標，拒絕缺失或錯誤的提供方、x86_64 及衝突宣告。`ObjCImageValueCopy.OriginalFrameAndCompleteBodyAuthorizePublication` 區分原始呼叫與沿用相同機器位址的結果賦值。`RejectsChangedCopyCallBodyAndCurrentImage` 拒絕 24 類憑據、參數、儲存、框架、中繼資料、匯入、重複呼叫與儲存 IR 的修改，包括同時一致地修改 MedIR 和 HighIR。`GeneratedCExecutesAgainstIndependentPhysicalCopyABI` 在 ARM64 上以 O0/O2 執行未修改的產生 C，對照獨立從編譯器觀察到的 x2 指標接收函式，檢查六個浮點位元模式、選擇器與接收者身分、單次求值、傳回物件、合法副本寫入、輸入不變性與邊界保護。其他主機略過此實體 ABI 執行測試。

`ObjCCallHints.CurrentMethodEncodingMustAgreeWithCachedDeclaration` 拒絕與目前非空方法編碼或選擇器不一致的快取 ABI；僅提供明確型別宣告的用戶端保留原有約定。

`DarwinIndirectRecordCalls.MatrixFrameEffectsRequireExactCurrentContract` 涵蓋目前矩陣/仿射契約及 22 種必須拒絕的契約竄改。`ObjCAffineImageValueCopy.CurrentProducerInitializesThePublishedCopy` 證明 SDK 結果進入 CoreImage 副本並通過獨立發布重建；`RejectsWrongProducerFrameAndSavedIR` 對每個產生函式檢查 12 種竄改，包括輸入寫入缺漏、結果越界、錯誤提供者/ABI 載體及重用已消耗的 Concat 輸入。`GeneratedCMatchesOriginalMachineAndSDKResults` 在 Apple ARM64 上以 O0/O2 執行未修改的產生 C 與原始 ARM64 機器字，並呼叫原生 CoreGraphics：每個函式 1000 組資料比對全部 48 個結果位元組、兩個輸入記錄、選擇子/接收者身分、單次呼叫、回傳物件、私有副本改寫及邊界保護值。其他主機略過此原生 SDK 執行測試。

`MatrixFrameEffectsRequireExactCurrentContract` 也涵蓋 CGRect 使用者及 22 種必須拒絕的竄改。`ObjCAffineImageValueCopy.CGRectInputUsesTheSameCurrentFrameOwner` 驗證「旋轉 → CGRect 借用 → 旋轉重新初始化 → CoreImage 發布」；`CGRectBorrowRejectsExpiredInputsAndChangedABI` 拒絕初始化、輸入範圍、匯入及載體的八種修改。`GeneratedCMatchesOriginalMachineAndSDKResults` 也以 O0/O2、1000 組資料，將此完整順序的產生 C 與原始機器字、原生 SDK 比對，檢查儲存的角度、全部 48 個最終位元組、物件及保護值。

`FrameMetadataAccessorUsesCurrentCatalogAndABI` 檢查共用中繼資料宣告、兩個回應載體和目前框架見證的發布。`FrameMetadataAccessorRejectsChangedImportAndBytes` 拒絕弱匯入、provider/名稱/addend 變更、私有位址請求、部分 spill、錯誤重新載入及原始呼叫變更。原始 ARM64 與產生 C 的見證 oracle 也會實際呼叫 Foundation URL 中繼資料存取器：兩個分支均在 O0/O2 下執行 2048 組，檢查動態見證選擇、完整輸出位元組、輸入保持、呼叫次數和保護字。這些檢查不證明動態堆疊配置或見證記憶體效應。

`AArch64ExclusiveTests.cpp` 涵蓋標量與成對寬度、acquire/release 形式、暫存器重疊、別名、對齊及權限錯誤、快照、觀察回呼取消或失敗，以及雙 CPU 競爭。`RAMReservationTests.cpp` 涵蓋相同值寫入、ABA、配置重用、回復，以及 KVM/Unicorn 字串和 `ENTER` 寫入的干擾。原始 ARM64 Windows 行程範例執行獨佔迴圈；`scripts/check_aarch64_exclusives.py` 在 Windows ARM64 CI 執行原始指令並保存對齊例外記錄。原生指令證據不代表已驗證 ARM64 KVM/WHP 後端執行；不可用設定仍明確列為略過。 相同的獨佔指令案例也涵蓋軟體 Unicorn、跨契約干擾、同值及 ABA 寫入、同次執行中的可執行別名，以及 `DC ZVA` 寫入與觀察回呼取消。
 `windows-alignment-oracle.yml` 也執行 ARM64 探針：1,320 筆觀察記錄涵蓋所有未對齊偏移、四種讀寫序列，以及可寫、唯讀、不可存取和跨頁記憶體。探針保留完整位寬的暫存器測試值，並記錄錯誤前已提交的部分寫入。 `WindowsExclusiveProcessTests.cpp` 將 1,320 筆原始 Windows ARM64 觀察結果與 `WindowsExclusiveNative.def` 的原生摘要核對，保留暫存器值、例外中繼資料及 RAM 效果，只正規化程式碼與資料的放置位址。

`AArch64AtomicTests.cpp` 涵蓋 168 種獨立組譯的 LSE 編碼、暫存器別名、有符號比較、權限、取消、實體保留狀態與 NZCV 傳輸。`scripts/check_aarch64_atomics.py` 收集 1,100 筆原始 Windows ARM64 紀錄，包含完整運算結果、例外上下文與 RAM 範圍；解析測試拒絕缺失或不一致的證據。原生 KVM/WHP 執行仍需單獨驗證。 checked 處理程序回歸由 `WindowsAtomicProcessTests.cpp` 執行，完整紀錄摘要保存在 `WindowsAtomicResults.def`。

結構上已為常數的原生目標直接使用既有的可達性檢查排程。符號單目標只有在窮盡列舉後才重用傳入述詞。迴歸在直線執行的查詢預算內驗證 128 次常數跳轉，並按每次轉移兩次列舉查詢的預算驗證 32 次計算目標跳轉，保留未約束的位址高位元和分支域。完整狀態結果遭修改、缺少對齊約束、目標數量上限為零或查詢與指令預算不足時必須拒絕。多目標和未完成列舉的既有拒絕檢查仍然必要。

只有完成 UNSAT 證明、排除另一條邊後，原生分支才在目前的邊保留傳入域。測試在 512 個求解閘內驗證兩個方向各 32 次條件跳轉，並檢查精確與少一次的查詢預算及求解閘耗盡。修改或移除對齊條件、反轉比較及修改終態都必須拒絕；任意未定義控制和兩條邊皆可達的既有測試仍然必要。

位元展開快取與遍歷儲存僅記錄實際到達的運算式節點和變數。`NeverDSolverTests` 檢查稀疏的高位編號、增量斷言之間的上下文增長、快取位元重用、模型擷取和假設切換。無關的寬運算式不會被編碼；實際到達的寬度違規、格式錯誤的根節點和求解閘預算耗盡仍必須拒絕。

`SourceFrameAnalysis.CallStorage*` 涵蓋精確呼叫、到達定義、初始化、填充、逃逸、邊界和循環，不授予來源發布權限。`ObjCFrameBlockBorrows.*` 涵蓋描述符限定的同步借用，以及 19 種匯入、標頭、ABI 和機器指令修改。測試保留未證明的填充位元組並拒絕未初始化的所有權欄位；block 建構、擷取讀取及回呼相依閉包仍各自接受發布驗證。

block/副本發布測試亦涵蓋兩個獨立的 48 位元組範圍、描述符重疊、回呼本體變更、過期機器指令與 IR、脫離本體的呼叫位置，以及精確投影順序。`MixedWidthFrameCopiesMeetEveryInitializedByte` 與 `FrameCoverageCannotHideMissingBytesOrPointerJoins` 檢查兩種合併順序下的 8/16 位元組寫入、缺失位元組、可寫借用失效和部分覆寫後仍保留的指標身分。

迴圈關係測試涵蓋任意迭代次數下固定與變動的函式暫存值、兩側獨立偏移、配對方案、部分與未對齊範圍、兩種位元組順序及暫存值排名。原生組合僅在候選側保留新增儲存空間。缺少前綴、未宣告或未定義位元組、錯誤投影、遺漏賦值、程式行為變更及定義集合衝突均須拒絕認證。執行、查詢與觀察項預算在精確上限通過，少一單位失敗；推斷不能增加後續證明預算。存續期仍綁定摘要。這些檢查不建立一般原生 ABI。

原生迴圈關係測試在任意迭代次數下檢查延後條件分支收集及保留未審核拒絕邊界。手動與推斷方案都必須重新檢查完整入口域和歸納域；可達的錯誤分支、修改過的原生更新及查詢或指令預算耗盡都拒絕憑證。測試綁定變更的不可達邊界位元組，保留嚴格預設值與無效方案拒絕，檢查兩種見證及組合收集選項，並繼續拒絕靜態 API 與重疊指令。憑證語意綱要 17 綁定此准入；一般原生 ABI 和原始碼組合仍是獨立義務。

`ObjCSuperGetterSources` 涵蓋四載體 CGRect getter、十項發布變更拒絕案例，以及布林/CGRect 呼叫者共用機器碼的情況。O0、O2 執行驗證檢查精確回傳位元（含負零、無窮及 NaN 酬載）、接收者/類別身分和中繼資料呼叫之後的選擇子載入。Apple ARM64 同時執行原始編譯器 thunk 和產生的 C；其他平台使用本機紀錄 ABI 執行產生的 C。

`LowIRLoopInference` 涵蓋帶任意初始高位的 8、24、32 位計數器投影、遞增及遞減、暫存器、堆疊框架、函式暫存值和兩種位元組序。完整自證明通過，結果變化、停滯、窄位寬回繞及跳過相等退出條件均遭拒絕。操作、查詢、路徑、排名候選及拓寬預算在精確上限通過，少一單位失敗；最終證明的操作、查詢及觀察預算分別檢查。

`ObjCCallHints.SDKRecordData*` 檢查兩種外部記錄、每個 double 的偏移、兩種 Darwin 架構及提供者別名，並涵蓋匯入變更、弱連結、缺少程式庫、修正衝突、可寫儲存及不完整範圍。`python3 -m unittest scripts.tests.test_generate_darwin_record_data_declarations scripts.tests.test_generate_darwin_data_declarations` 檢查設定衝突、替代配置、無效大小/對齊、TLS 與各架構匯出。以固定 SDK、libclang、輸出路徑及 `--check` 執行 `generate_darwin_record_data_declarations.py` 可重現目錄；宣告檢查不證明原生間接結果已初始化，也不建立方法復原。

`LowIRLoopInference.ProjectedBounds*` 涵蓋計數器與邊界高位任意的窄位域等值退出，包含 8、24、32 位、三種儲存位置和兩種位元組序。完整證明拒絕邊界變化、停滯、跳過退出、回繞及被觀察的輸入高位元組變化。推斷與證明預算保持獨立，並檢查精確上限和少一單位的情況。

`LowIRLoopInference.LateCounter*` 涵蓋常數初始化後僅在泛化時才顯現的 8、24、32 位元計數器，包含暫存器、框架、函式暫存量、兩種位元組序及任意邊界高位元。等值退出通過完整證明；停滯、跳過退出、變化的邊界及可觀察高位元組被改動均被拒絕。推斷與最終證明分別檢查精確預算和少一單位預算。

`LowIRLoopInference.ProjectedComparisonBits*` 涵蓋迴圈頭處快取的窄位域等值條件，邊界高位元可任意，包含 8、24、32 位元計數器、三種儲存位置、兩種位元組序和常數或高位元填充初始化。完整證明拒絕快取值、可觀察高位元組、邊界被改動，以及停滯或跳過退出。推斷與最終證明分別檢查精確預算和少一單位預算。

`LowIRLoopInference.OrderedComparisonBits*` 涵蓋兩種布林編碼下快取的無符號大小比較退出，包含 8、24、32 位元計數器、三種儲存位置和兩種位元組序。完整證明拒絕不終止的更新、比較條件變化、邊界變化和可觀察高位元組被改動。推斷與證明分別檢查精確及少一單位預算。改變布林編碼的測試夾具在證明前重新綁定原始操作摘要。

`LowIRLoopInference.MutablePrefixBounds*` 涵蓋高位持續改變的 8、24、32 位元衍生邊界、三種計數器儲存、兩種位元組序及直接或快取退出條件，檢查不終止、移動的等值邊界、可觀察高位與快取變更，以及精確和少一單位預算。移動的無符號大小比較邊界可能在回繞時終止，另有完整證明回歸。

`LowIRLoopInference.SharedTemplatesFitIndependentOperationBudgets` 在 1,024 次推斷操作及 640 次獨立證明操作內證明巢狀的部分計數器。完全相同的純運算式與不可變前綴讀取僅在同一次切點重建內共用，保留運算元身分、輸出寬度及位置空間。測試觀測完整的計數器與界限字，拒絕被修改的前綴計算及少一次操作的預算。現有暫存器、框架、函式暫存值、位元組序及不終止案例仍須執行。

`LowIRLoopInference.CompletedEntailments*` 在兩種位元組序的終止及不終止框架迴圈之間檢查工作階段隔離、求解器與節點耗盡，以及獨立證明預算。可變邊界回歸在快取命中時驗證精確與少一單位的邏輯查詢預算；原生重複上下文證明檢查含域的重用。

`LowIRLoopInference.IncrementalEntailmentsKeepRollingBudgets` 檢查同一約束域內的編碼器重用。切換域會捨棄編碼器；累計邏輯閘容量耗盡時，僅以新編碼器重試一次，並額外計入一次查詢。兩種位元組順序皆保留對完整計數器和邊界字的觀測，並檢查精確及少一次的查詢預算、邏輯閘／寬度／搜尋超限拒絕，以及獨立的最終證明預算。

`LowIRLoopInference.RebuiltCounterLanes*` 涵蓋計數器其他位元從前綴值重建或獨立變化時，精確匹配的投影更新。暫存器、堆疊框架和函式暫存值案例包含兩種位元組順序、1／3／4 位元組計數器及直接／快取退出條件，並觀測完整計數器、邊界和標記。刪除可觀測的高位元標記、不終止更新、缺少退出守衛及少一單位的推斷／證明預算仍須拒絕。結構遞推匹配僅提出泛化和秩候選，仍必須通過完整轉移證明和最終證明。 固定的操作數與查詢數預算也涵蓋符號投影計數器，避免將常量前綴中的偶然匹配擴展為額外關係。

`LowIRLoopInference.ProjectedCounterCopies*` 涵蓋在遞增前經由帶獨立標籤的字複製計數器位段的巢狀迴圈。144 組完整狀態案例涵蓋暫存器、框架、函式暫存量、兩種位元組順序、1/3/4 位元組位段、直接或快取退出條件，以及整字複製對照。投影相等關係必須在儲存的到達狀態和每條傳入轉移上成立；高位保持獨立。轉移域蘊含證明可辨識由不同參數表示的加法遞推。捨棄高位標籤、無效更新、缺少保護，以及推斷或最終證明預算少一單位時仍會拒絕。

`LowIRTransferredCounterState.*` 與 `LowIRLoopInference.TransferredCountersKeepProofBoundaries` 涵蓋計數器在不同切點間搬移儲存位置、且其他迴圈可繞過各切點的情況。精確的符號單位步長轉移僅用於提出來源計數器保護條件，以及允許一個切點使用不同位置的備用排名；所有條件和排名仍須通過完整轉移證明。192 組完整狀態案例涵蓋暫存器、框架、函式暫存量、兩種位元組順序、1/3/4/8 位元組計數器、獨立標籤及位置不變的對照。結果或標籤變更、錯誤排名映射、不終止更新、缺少保護及推斷或最終證明預算不足均會被拒絕。計數器遍歷使用既有符號節點限額，可選圖選擇器的工作預算可維持為零。 案例同時涵蓋遞減至零及遞增至輸入上界。晚發現計數器時，待所有切點範本重建後再剪除界限及位元區段保護條件；其他擴展與獨立證明照常執行。 完整狀態矩陣依儲存空間、方向和遷移方式分為 12 個具名參數組，每組包含 16 種組合；CTest 分別回報並限制每組的執行時間。

`LowIRLoopRefinement.GuardedCuts*` 與 `BinaryLowIRLoopRefinement.GuardedCuts*` 涵蓋同址切點、暫存器、框架及原生系統旗標、兩種位元組序、未匹配的有限與循環路徑、重疊及錯配拒絕、前綴泛化、未定義值見證、錯誤中繼資料、摘要與共用預算。獨立原生測試證明兩個 R10 上下文共用循環位址，並確認未稽核邊界檢查先於選擇條件。一般 ABI 認證仍是獨立工作。

`BinaryLowIRLoopInference.NativeSelectors*` 涵蓋兩個暫存器上下文、僅靠框架區分的上下文、三域合取、無法區分的範本、來源及原生迴圈本體變異，以及推導與證明各自的精確和少一預算。迴圈次數任意，不引入入口常數。

`NativeSelectorsGeneralize*` 驗證交替暫存器／框架階段的自動恢復與完整原生證明，包括高位元仍符號化的位元組遮罩。`NativeSelectorState*` 檢查錯誤排名／本體、遮罩外位元損壞、畸形賦值及工作量／中繼資料的精確和少一預算。明確有效的計畫另將正式建構器與變換前後的完整原生檢查組合，涵蓋重疊與不相交切點混合、原始側前綴來源保留、回退掃描計費及暫存位移溢位拒絕。這些明確計畫檢查與自動推導涵蓋範圍分別記錄。

`DarwinIndirectRecordCalls` 檢查目前 MakeScale 契約與 22 項匯入/ABI 變更拒絕案例，再透過共用按值副本證明使用完整的 48 位元組私有結果。未對齊、偏移、重疊或超出堆疊框架的結果範圍皆被拒絕。即使保留完整回傳 ABI，移除確定寫入效果也會被拒絕。

`SourceFrameAnalysis.IncomingResultAddressNeedsCompleteEntryIdentity` 拒絕十種入口、載體或寫入修改以及缺少的入口 ABI。`NativeSourceHints.IndirectResultTailCallRetainsExplicitOutputAddress` 重新提升直接尾呼叫，檢查明確輸出參數、六次寫入與發布門檻。

`NativeSourceHints.FourDoubleCallerDemandNeedsEveryUnchangedCarrier` 檢查四個低位通道、獨立高位寫入及九種宣告或控制修改。`FourDoubleReturnRequiresEveryComputedLowLane` 拒絕十二種結果不完整或契約失效的情況。`DarwinNativeRecordReturns.FourComputedDoublesExecuteAtO0AndO2` 在每個最佳化等級執行 2048 組輸入，與獨立算術判據比較全部 32 位元組結果。

`DarwinIndirectRecordCalls.AffineInvertSnapshotsItsCompleteAliasedInput` 在 O0、O2 各執行 2560 個同址、重疊或分離的輸入輸出配置，檢查輸入位元模式、單次呼叫、全部 48 位元組結果與完整含守衛儲存。它驗證實體複製與快照，不是原始機器碼或原生 SDK 執行。目前矩陣/仿射契約測試對每個契約保留 22 種拒絕修改。

`DarwinIndirectRecordCalls.AffineTranslatePreservesScalarBitsAndSnapshotsAliasedInput` 在 O0、O2 各執行 2560 組輸入，檢查兩個純量的位元模式、六個輸入欄位、單次呼叫、全部輸出位元組，以及同址、重疊和分離配置的受保護儲存空間。四種純量 ABI 修改和共用的 22 種匯入/ABI 修改均被拒絕。位元操作替身驗證實體參數和輸入快照，並非平移數學判據或原始機器碼執行。

`NativeFloatingReturnProof.HFAResultFieldsNeedTheExactCompleteDefinedCall` 涵蓋九個欄位選擇及十七種呼叫、載體、寬度、位移或 SSA 修改拒絕案例。`HFAFieldExtractionNeedsADominatingCall` 拒絕來自兄弟路徑的產生者。`NativeSourceHints.HFAFieldTypeRequiresCurrentCallAndFrameProofForPublication` 提升五條指令的 ARM64 呼叫者，依推斷的純量結果重新提升並檢查原始碼發佈門檻；錯誤提供者或缺少 LR/SP 恢復均被拒絕。這驗證原始碼型別與投影行為，並非原始機器碼主體執行。

CPU0 顯式搶占、虛擬時鐘語義與目前邊界見[驅動程式排程](driver-scheduling.md)。

`SwiftOnceSources.FoldedObjCGetterTailsExecuteOnceAndRetainsAtO0AndO2` 折疊實際 ARM64/x64 返回尾部，涵蓋合併或分離的 retain 呼叫、獨立或內聯謂詞，再以執行時替身於 O0/O2 執行輸出 C。檢查結果位元、一次初始化、呼叫順序及快取值變化。`FoldedObjCGetterTailsRevalidateCurrentStorageAndCalls` 在保留舊計畫時仍拒絕寬度、順序、內建操作、儲存、結果、呼叫及目前匯入修改。這是受控原始碼與執行時替身檢查，不是原始 WMF 機器碼或原生 Swift 執行時執行。

`SourceFrameAnalysis.CompleteOutput*` 涵蓋完整和較短前綴、各返回路徑合併、SDK 尾呼叫寫入、缺寫位元組、指標逸出及載體限制。呼叫端案例拒絕缺失或過短證明、錯位、超出堆疊框架邊界、覆寫保存暫存器、別名、後續寫入失效和存活不透明值重疊。`NativeSourceHints.CompleteNativeOutput*` 重播組譯產生的 ARM64 生產端和消費端，要求完整 SDK 輸入範圍，並拒絕過期程式碼、控制流程、ABI、稽核、提供端和呼叫實例證據。這些檢查驗證位元組初始化及原始碼門檻，不執行原始機器函式，也不證明原生邏輯返回值。

`MedCallingConvValueFlow.FPInputsFollowOnlyAuthenticatedCallPrefixes` / `NativeSourceHints.PreservedFPPrefixesRetainAllEntryInputsAfterSDKCalls`: 保留前綴回歸檢查三個有效讀取和十九個被拒絕的載體、前綴、呼叫歸屬及未消費值案例。組譯產生的 ARM64 呼叫端在 SDK 呼叫後保留全部四個入口 double 低位通道；重新提升檢查完整參數 ABI 和原始碼門檻。未修改的已獲准發布 WMF `0x36350` 方法還在 O0、O2 各通過 2048 例，與獨立原生 CoreGraphics 翻轉、平移、正規化、串接及套用運算式比較全部 32 位元組結果，並檢查接收者、選擇器和輸入保護區，涵蓋零、負數、無窮和 NaN 尺寸。未執行原始 WMF 機器函式。

`SourceABI.SwiftEntryCapturesAndReturnsTheErrorRegisterOnEveryPath` 檢查 ARM64/x64 入口擷取、兩條返回路徑，以及缺失或變更傳輸證明的拒絕。`NativeSwiftCallsKeepBothResultsAndPostCallErrorBranches` 保留呼叫結果、更新後的錯誤暫存器及後續條件判斷，並涵蓋私有名稱衝突與兩種輸出順序。產生的 C 在本機 Darwin 目標上以 O0/O2 執行，與獨立成功/失敗判據比較。`SwiftFunctionSymbols.RegularExpressionInitializerRetainsContextAndError` 拒絕別名、完整符號變更、非程式碼入口和不支援的映像格式。這些檢查不執行原始 WMF 建構函式，也不證明上層方法已完全恢復。

`NativeSourceHints.SwiftErrorDeclaration*` 在以編譯器宣告細化觀測所得的純量 ABI 後，重新提升實際組裝的 ARM64/x64 入口。目前稽核缺失或不完整時拒絕替換；選項、MedIR 或 HighIR 中的明確原始碼契約仍保留優先權。入口測試也會在轉成 HighIR 前拒絕缺失的 MedIR 錯誤輸出標記或錯誤的運算元寬度。

即使所有路徑都覆寫錯誤暫存器，入口捕獲仍作為存活值保留，包括 once 綁定後的最終原始碼清理。`NativeSourceHints.SwiftErrorCallsRequireCurrentDirectNativeProjection` 拒絕缺失、空值、被修改或未證明的被呼叫函式，以及目標變更、間接呼叫、不完整結果、缺失運算元和不相容效果。


`SwiftFunctionSymbols.RepeatedDeclarationsKeepEveryRecordField` 檢查完全相同的重複記錄，並拒絕名稱、大小、邊界來源或名稱來源變化。`NativeSourceHints.SwiftErrorCallResults*` 涵蓋 ARM64/x64 呼叫者的自動推斷，拒絕缺失的目前被呼叫函式、被修改的機器操作、過期稽核、不完整 ABI，以及缺失、變窄或來自其他值的結果提取。入口原始碼執行也涵蓋互相衝突的可選除錯宣告，確保繫結的呼叫慣例及錯誤、上下文角色保持有效。

Swift witness 產生器在 ARM64/x86-64 macOS 和 Mac Catalyst 上同時驗證 `CurrentValueSubject: Publisher` 與 `Range<Bound: Comparable>: RangeExpression`。`scripts.tests.test_generate_swift_witness_contracts` 拒絕泛型輸入、中繼資料回應型別或成員、原型、匯出提供方和完整資料流的變更。`ObjCSourceBindings.SwiftWitnessUndefRequiresExactDescriptorContract` 與 `SwiftWitnessUndefRejectsUnprovedInputAndABI` 在兩種架構上驗證兩個描述符，每個描述符與架構包含 33 種 runtime/匯入身分、弱或衝突儲存、ABI 和副作用變更。這些目錄不授予框架配置或借用契約。

`scripts.tests.test_generate_swift_data_declarations` 檢查完整 `String.Index` 描述符查詢，拒絕符號指標單元、配方位元組或長度、中繼資料與快取資料流、runtime ABI 的變更以及重複或缺失定義。`ObjCSourceBindings.SwiftRangeIndexDescriptorKeepsItsCompleteRecipe` 在兩種架構上檢查位於位移 3 的非首位描述符；`SwiftRangeIndexDescriptorRejectsStaleIdentityAndRecipe` 拒絕每種架構的 20 種變更，並複核既有位址提示與 helper 輸出。

`ObjCSourceBindings.PrivateFramePointerTailRequiresExactStoreOnEveryPath` 涵蓋 PHI 合併後的物件區域變數循環，以及同一循環中可達的私有堆疊框架值。物件循環保留精確指標溢寫證明；攜帶框架的循環、部分覆寫與未知框架洩漏會拒絕證明。

`ObjCCallHints.FoundationGenericNSRangeKeepsSixPointersAndTwoWords` 驗證兩種架構、匯出提供者及全部參數與結果載體，並拒絕弱匯入、附加位移、外來提供者、過期符號與虛構的借用效果。

`scripts.tests.test_generate_swift_witness_contracts` 的 String 讀取器檢查完整快取與查詢流程，拒絕 28 項儲存、ABI、流程突變與七種歧義宣告，並限制輸入預算。現有見證繫結測試涵蓋四個描述符與兩種架構，每個組合包含 33 項突變。描述符身分不提供堆疊框架配置或借用權限。

`PreparedFiniteKeys.*` 檢查上下文銷毀和重新命名、投影順序與上限、移動後明確失效、格式錯誤及不完整結果、空值域和非唯一值域，以及精確容量邊界。既有快取和堆疊偏移回歸也涵蓋預備鍵路徑。

`SourceABI.SwiftPointTransformKeepsTwoFloatingInputsAndResults` 在兩種架構上拒絕載體、佈局、上下文角色與間接結果變更。`SourceABI.SwiftPointForwardingPreservesBothIEEECarriers` 在 -O0/-O2 下編譯執行轉發原始碼，驗證兩個欄位的正負零、次正規數、無窮與 NaN 酬載。宣告測試接受編譯器及具名參數形式，拒絕簽名變更與歧義映像身分。

MainActor 測試資料檢查完整的固定中繼資料與靜態表流程，拒絕儲存、ABI、中繼資料擷取、表識別的變化、額外副作用、缺少或重複宣告及輸入預算耗盡。兩個目錄都要求每種目標提供全部三個配對 SDK 匯出。見證繫結測試在 arm64/x64 上涵蓋全部四種描述符，每種描述符與架構檢查 33 項輸入、匯入及 ABI 變異；主機執行階段檢查以五種具現化參數位元模式核對公開表。

`BitVectorEncodingClone.WatchMigrationAndGrowthOutliveTheSource` 在複製並銷毀來源後擴展文字表及共享 watch 串列，獨立修改同源副本，在一次 watch 存取處中斷傳播，並依據原始子句和獨立布林關係檢查恢復後的完整模型。

`ObjCCallHints.SwiftPublishedAccessorsKeepOpaqueValueAndAllKeyPaths` 在 ARM64/x86-64 與兩種規範 Combine 提供方上檢查兩個存取器，每個組合拒絕九項 ABI 變異與八項匯入身分變異。獨立 SDK 驗證在 ARM64 主機以 O0/O2 執行兩種原始碼架構設定產生的 C，在 128 次存取器呼叫中比較全部 24 個資料位元組、輸入輸出保護區與兩個物件身分。八種交叉編譯設定涵蓋兩種架構的 macOS 與 Mac Catalyst。執行階段檢查保留寫入器消耗的參照，不授予正式程式碼借用或所有權捷徑。

`ObjCCallHints.SwiftMainActorSharedKeepsObjectAndMetatypeContext` 在 ARM64/x86-64 上檢查完整結果與 swiftself 載體，每種架構拒絕十項 ABI 變異和十項匯入身分變異。獨立 SDK 驗證在 ARM64 主機上以 O0/O2 執行兩種原始碼架構設定的原樣生成 C：128 次呼叫保持單例與中繼型別身分，並平衡參考所有權。八種交叉編譯設定涵蓋兩種架構的 macOS 與 Mac Catalyst；x86-64 原生執行仍是獨立覆蓋項目。

`BitVectorEncodingClone.RootQueuePreservesDecisionsAcrossGrowthAndBudgets` 檢查根層已賦值與未決變數混合、非決策根變數、副本再次複製、來源物件銷毀、後續變數增長、兩種預設極性、預算中斷與恢復、衝突及重新啟動。完整模型與全部搜尋計數必須與全新編碼一致。

`ContextFiniteProofs.*` 檢查上下文與擁有者隔離、擁有者替換、權杖移動、精確謂詞與有序投影、節點追加、完整與不完整結果、儲存上限及 LRU 淘汰。框架測試要求快取前完成最終唯一性查詢，並在命中時保留符號節點限額。

`LinuxPriorityTests.cpp` 檢查明確任務狀態、執行緒隔離、缺少觀察值、無效 JSON、設定准入及拒絕效果。獨立的 x64／AArch64 原始呼叫程式在 O0／O2 下驗證 nice 限制、系統呼叫參數的 32 位元截斷、CAP_SYS_NICE／RLIMIT_NICE 權限邊界與核心 getpriority 編碼。在 `NeverDLinuxProcessTests` 中執行 `LinuxPriority.*` 與 `Backends/LinuxPriorityProcess.*`；涉及共用核心／JSON 時，再執行完整 Linux 程序、Android 原生及程序公開介面測試。缺少的可選原生傳輸仍明確跳過。

`LinuxKernelAvailability.*` 驗證明確缺少輸入與設定准入。`Backends/LinuxKernelProcess.*` 使用獨立的 x64／AArch64 O0／O2 原始呼叫程式，確認參數驗證前回傳 ENOSYS，且未指定與無關呼叫仍遭拒絕。Android syscall 範例對照原始 SVC 與 Bionic `syscall`，分別保留原始回傳值及 errno 效果。可用性變更須執行這些重點測試、完整 Linux 程序及程序公開介面測試，以及 Android syscall、原生入口和訊號測試。

`CompletedQueryCache.*` 涵蓋完整位元組域答案、所有緊湊槽位、成長、環境及所有者隔離、無效與不完整輸入及精確儲存邊界。原生分支迴歸維持固定邏輯查詢成本、精確預算與少一預算拒絕，即使完整答案省去了後端工作。


`BinaryLowIRRefinement.NativeTargetDomainsKeepIndependentProjections` / `FrameOffsets.FrameAndJointTargetProjectionsKeepIndependentSearches` 檢查帶分支變更和符號框架寫入的重複原生目標鏈、固定邏輯開銷、精確及少一次查詢預算、無效目標限額、閘預算耗盡和錯誤終點觀察。交錯的框架與相關目標投影還在謂詞替換前後保持完整元組、觀察順序及不完整結果拒絕。
`FrameOffsets.Cached*` 涵蓋根高位保持任意的位址平移、無號回繞、和式形狀變化、兩種快取模式、述詞隔離、零容量、查詢／節點預算拒絕，以及空值域與非唯一值域的差異。首次要求保留完整求解證明；後續平移可在沒有剩餘查詢預算時使用已完成的證明。

## 已釋出 Android GKI 核心契約

`AndroidTestExecution.def` 為 `FiniteRegistryRejectsBeforeSuccessAndCanBeReused` 設定 120 秒的整項 CTest 預算與 `RUN_SERIAL`。兩次工作負載各自保留 30 秒的有限執行預算，循序限制避免容量壓力案例爭用資源。六種 O0/O2 與重新定位設定皆採用此規則。

`LinuxPIDFD.*` 在載入前檢查分支解析、非法列舉、GKI 與缺失觀測衝突，以及格式錯誤、過量或矛盾的任務目錄。`Backends/LinuxPIDFDProcess.*` 以獨立 O0/O2 x64/AArch64 呼叫程式覆蓋八個分支的旗標、共用配置、限制、關閉再利用、封閉目錄、各版本非群組首領錯誤及純量/向量順序；缺失目標與非首領檢查先於 FD 耗盡，並覆蓋執行緒旗標及僅隱含 self 的空目錄。向量案例比較早期負長度與後續無法存取的中繼資料，以及原始跨度越過使用者上限、截斷跨度卻有效的緩衝區，覆蓋 pidfd 和兩個擷取串流。Android 的 `ReleasedGKIProcessDescriptorsShareRawAndBionicOwnership`、`ReleasedGKIVectorImportRetainsRawAndBionicErrors` 及 `ReleasedGKICatalogueRetainsRawAndBionicLookupErrors` 在六種編譯重定位設定中保留原始錯誤、Bionic errno、目錄及耗盡規則。先執行定向測試，再執行完整 Linux 行程、Android 原生及公開行程套件。測試執行模型，不啟動八個 GKI 核心。請參閱[已發布 GKI 契約](android-gki-kernels.md)。

`ProcessCPUClocksRetainIdentityAndIdleSeparation`, `ProcessCPUClocksKeepMissingObservationBoundaries`, `LinuxClock.ProcessCPUObservationsShareAliasesAndRemainFixedWhileIdle`: `ProcessCPUClocksRetainIdentityAndIdleSeparation`、`ProcessCPUClocksKeepMissingObservationBoundaries` 與 `LinuxClock.ProcessCPUObservationsShareAliasesAndRemainFixedWhileIdle` 檢查八種固定版本的 raw／Bionic 身份、PROF／VIRT／SCHED、低 32 位引數、目標校驗先於指標故障、觀察值缺失、別名、CPU 非負值及牆鍾／CPU 空閒分離。`AndroidTimeTests.cpp` 檢查輸出和哨兵；協作式 syscall 樣例檢查當前非首領 TID 的程序組樣本。

`ZeroTimeoutPollRetainsReadinessAndOrderedCopies` 覆蓋八個 GKI 分支的 O0／O2 原始呼叫，檢查存活／負數／已關閉描述符、重複計數、引數收窄、超時／掩碼順序、只讀零 timespec、全部元資料先於就緒，以及後續故障保留較早 `revents`。`ZeroTimeoutPollKeepsUnobservedBoundaries` 保留核心、限額、掩碼、等待和就緒狀態的未知邊界。Android 的 `ReleasedGKIZeroTimeoutPollSharesRawAndBionicResults` 在六種打包配置中複驗共享表和 errno 所有權。

## 有界目錄批次屬性

bulk-attributes 檢查完整組、名稱/型別集合、未使用位元組保護區、low32 FD、bitmap 字、原生錯誤、dup 共用進度、獨立 open、快取 EOF 與零 rewind。字面值與未知模式僅用於虛擬環境。模型另涵蓋完整 stat、失效、NFD/255位元組名稱、輸入/輸出別名、傳輸/預算失敗、移動/SWAP/刪除/重用及明確授權。每個平台必需65個工作負載：ARM64 為195例，Intel 為130例；本地僅驗證匹配的 ARM64 HVF。native5s、guest/Python5,000,000us/quantum1024、public10s 不變。

## 有界 Darwin 硬連結

原始 link 跟隨最終符號連結目標；linkat 的 flags=0 連結符號連結物件本身，AT_SYMLINK_FOLLOW 跟隨目標。僅接受 low32 的 0/0x40，其餘低位在匯入前回傳 EINVAL。來源查找與目錄 EPERM 先於目標匯入；已存在目標回傳 EEXIST。目標父目錄需修改授權且雙方須屬明確建立的同一掛載域。初始身分別名及已知裝置/模式/旗標衝突仍不支援。

別名只消耗名稱項目及路徑/NUL 費用，不消耗新 inode；位元組、屬性授權及映射租約由共享物件持有。既有明確策略更新連結數與 ctime；缺少策略時完整 stat 未知。屬性修改使完整 stat 失效，內容修改使屬性觀察失效。描述物件及最後映射保留刪除名稱的費用；替換只抵扣可立即釋放的費用。子樹依確切身分及父目錄移動，樹外別名留在原位；相對符號目標使用所選項目的父目錄。

曾有多個名稱的物件，即使剩一個或零個名稱，F_GETPATH/ATTR_CMN_NAME 仍不支援；APFS 快取尚無通用模型。批量 NAME 來自實際項目，相同物件的普通重新命名/SWAP 保留雙方。EXCL 大小寫、O_SYMLINK、原生 Intel HVF、實體 iOS、ACL、映射一致性/EOF 訊號、dyld、Mach IPC、執行緒與完整框架仍是缺口。本節僅在上述契約內擴展前文限制。

```text
link(9), linkat(471), AT_SYMLINK_FOLLOW=0x40
DarwinFiles, FileEntry, LinkEntry, NameIdentity, Contents, LinkNode
LinkedNames, HadMultipleNames, DetachedNames
F_GETPATH, ATTR_CMN_NAME, getattrlist(220), fgetattrlist(228), getattrlistat(476)
getattrlistbulk(461), O_SYMLINK
hard-links
hard-links-values
hard-links-name-unsupported
hard-links-attributes-unsupported
HardLink*, HardLinksShareObjectsAndRetainExplicitNameBoundary
native5s / compile120s / drain1s / reap1s
guest/Python5,000,000us / quantum1024 / public10s
34 model cases / 20 guest cases / 20 public cases / 5 Python profiles
65 mandatory workloads per platform / ARM64 195 / Intel 130
```

bulk-attributes 檢查完整組、名稱/型別集合、未使用位元組保護區、low32 FD、bitmap 字、原生錯誤、dup 共用進度、獨立 open、快取 EOF 與零 rewind。字面值與未知模式僅用於虛擬環境。模型另涵蓋完整 stat、失效、NFD/255位元組名稱、輸入/輸出別名、傳輸/預算失敗、移動/SWAP/刪除/重用及明確授權。每個平台必需63個工作負載：ARM64 為189例，Intel 為126例；本地僅驗證匹配的 ARM64 HVF。native5s、guest/Python5,000,000us/quantum1024、public10s 不變。

`MaterializedRuntimePreservesOwnedObjectsOnNativeWindows` 檢查原程式的模型執行、恢復、區段權限及原始與恢復程式的 Windows 原生執行，涵蓋私有堆積擴容與釋放、編碼內部指標、FLS 回呼重設、遞迴鎖、LastError，以及虛擬頁面的保留、提交與保護。`MaterializationRequiresKnownSupportedState` 拒絕缺失版本及動態 TLS；`RuntimeRestorationHasTheSameCAPIAndCLIContract` 比較精確位元組及報告。Linux 建構檢查與 Wine 觀察不能取代原生 Windows 生命週期證據。

`NeverDUnpackDriverTests` 涵蓋 DriverEntry 恢復、靜態／動態核心匯入、殘留核心資源、入口 ABI／控制狀態、畸形匯出、排程、要求／卸載生命週期、C API／CLI 一致性與 PE 檢查碼。原生驅動清單要求對應 KVM／WHP 案例執行；Windows 另以 ImageHlp 對照。這不代表原生核心載入驗收。見[脫殼](unpack.md)。

`NeverDKernelSnapshotTests` 檢查終止性記憶體故障和不支援指令之後的物件診斷快照。已提交的裝置和分派狀態仍可讀取，原始故障保留，CPU 存取仍被禁止。損壞的歸屬關係、循環裝置串列、無效驅動程式擴充和部分初始化的分派指標仍會失敗。原生 KVM／WHP 驗收要求對應後端案例執行。

`KernelUnpackStateTests.cpp` 為 `NeverDKernelSnapshotTests` 增加九個可攜式案例，涵蓋集區配置契約、內容副本、已釋放物件的生命週期、缺失記憶體和剩餘相依性。終止故障案例也擷取存活集區。`UnpackDriver.StoppedViewOwnsLivePoolContentsAndContracts` 驗證工作階段銷毀後的公開觀察狀態。這些案例納入原生驅動必測門檻，不構成原生核心還原認證。

受監視寫入的觀察回歸驗證下一條指令執行前的可見性、不依賴寫入日誌的準確指令計數，以及觀察者錯誤傳播。對應 KVM／WHP 後端必須涵蓋 legacy 和 checked 兩種契約。

`UnpackDriver.CommittedWriteWatchesSuspendBeforeTheNextInstruction`; `UnpackDriver.CommittedWriteObserverFailuresRemainAPIErrors`.

## 原生不透明狀態檢查

`X86PreservedState.*` 檢查重新解碼的純量形式、精確暫存器別名、嚴格重設及位元組/操作段/版本過期拒絕。`OriginalBinaryUndefinedIndependence.*Opaque*` 涵蓋分支、內部呼叫、完整間接目標、精確設定及獨立解碼的中繼資料預算恰好足夠/少一單位邊界。`BinaryLowIR*.*Opaque*` 涵蓋選擇見證與任意未定義選擇、多歸納來源、後期秩/預算拒絕、真實入口純量保持，以及 LowIR 不變但後續來源段位元組改變時執行摘要必須改變。`NativeUndefinedIndependence.*Opaque*` 和 `NativeStackControl.*FreshMemoryCall*` 檢查群組內部、切點前邊界、過期記錄及堆疊修改前的目標求值。重建受影響的中繼資料使用端，包括 `NeverDInterpreterLLVMRefinementTests`；分別報告 sanitizer、編譯故障注入與一般測試結果。

`scripts/check_windows_nonlocal_finally.py` 使用 MSVC 編譯並原生執行 x86/x64 程式，涵蓋 O0/O2 與 GS 開關。六種情況區分普通呼叫和異常展開中的 finally、條件跳回父函式，以及中止展開的 return。重複執行檢查區域保護區和 x86 註冊鏈；刻意改變清理軌跡的負對照必須被原始預期拒絕。Windows EH fixture 作業保留原始碼及映像雜湊、編譯器輸出、連結映射和執行觀察。請在對應 MSVC 環境中指定 `--arch x86` 或 `--arch x64` 與 `--output`。這些結果僅提供原生執行基準，不代表 NeverD 已支援這些非區域轉移。 新增四種情況在父函式恢復後立即再次拋出例外，另有兩種檢查純量輸入與呼叫端擁有、帶相鄰 guard 的計數器。x86 註冊鏈在每次呼叫之後與恢復標籤處檢查。必須使用 schema 2 觀測；只比較最終註冊鏈的舊報告不能證明這些涵蓋範圍。

`scripts/check_windows_native_seh_resume.py` 單獨測試 Windows x64 LLVM/CRT 的實驗性續接協定，涵蓋 O0/O2。`_local_unwind` 接收捕獲的實體 SP 與取址的父函式續接點，與逸出的來源框架單元分開。MASM 呼叫端檢查八個保留 GPR、XMM6–XMM15、返回 SP 和 guard。普通路徑執行呼叫後的操作，非局部路徑跳過這些操作，所有路徑隨後再次拋出例外。報告保留工具鏈與雜湊。原生成功不授予 NeverD 重建憑據，也未解決 PE32 出口、逸出記憶體的存取權限、任意巢狀或兩條 C 路線。請在原生 x64 MSVC 環境中指定 `--output`。 工作流程參數 `windows_eh_protocol_only` 直接執行這些原生實驗，不重新建置 NeverD；它與引擎迴歸涵蓋範圍分開。

`scripts/check_windows_native_seh_bridge.py` 獨立 x64 固定框架橋由組合語言擁有续接標籤和展開中繼資料，以一般 ABI 入口呼叫最佳化 LLVM。O0/O2 各測八路徑、256 次呼叫；逐次保留原始異常旗標、代碼、事件數及永久錯誤，並執行六個損壞反例。保存實際來源雜湊、unwind/load-config 與 CRT 提供者。來源記憶體權限、任意巢狀、並行、EHCONT/CET 和正式重建仍未證明。

`RegistrationTryLevel.EH4Publication*` 與 `EH4CookieStoresMustOwnDistinctPrivateBytes` 檢查 PE32 EH4 直接堆疊框架，涵蓋 ADD/SUB 配置、保存暫存器、壓入 cookie 及 disp8/disp32 cookie 儲存。變更來源或位移、cookie 重疊，以及覆寫保存暫存器或執行階段管理欄位的寫入必須被拒絕；共用 LowIR 獨立驗證值與生命週期。

`PipelineOutcome.SourceEHRefusalsAgreeAcrossSingleAndShardedEmission` 檢查 x86、x64、AArch64 上 PE32、ELF 和 Mach-O 的最佳化與未最佳化原始碼投影。單函式和分片 LLVM 發射保留相同的不完整原生 EH 明確契約；二進位重寫仍拒絕該契約。

`RegistrationCallNoReturn` 拒絕變更的指令範圍、目標、操作範圍、條件呼叫，以及錯誤架構或格式下的使用。對齊堆疊 PE32 案例同時檢查已獨立證明終止的呼叫和依賴目前證明刪除的普通後繼邊；記憶體證據失效不能重新產生已不存在的普通邊。

`SafeSEHReference.*` 檢查不可變 SafeSEH 表成員、畸形或歧義儲存、重定位、其他架構與格式，以及分片間的宣告順序。`PipelineOutcome.NativeFinallyInputsRetainSourceLLVM` 透過 `NEVERD_NONLOCAL_FINALLY_INPUTS`，測試原生 MSVC x86/x64、O0/O2、GS 開關及來源最佳化開關的 32 種 LLVM 組合。測試驗證 LLVM 與已解析呼叫簽章，並要求不支援的 x86 原生 EH 重建仍遭拒絕。Windows EH 專項作業下載原生 fixture artifact 並執行此矩陣；缺少輸入目錄時測試會明確跳過。

`RegistrationPrologueSaves.*` 與 `PipelineOptNone.*` 驗證來源記憶體記錄、回呼引數與選擇器保護，以及一般程式仍可最佳化。原生 MSVC 矩陣正向檢查 x86 `/Od` (`/GS-`, `/GS`) 的 `nonlocal_finally_return` 匯出，並獨立驗證 COFF。`check_windows_finally_rewrite.py` 在兩個強制基址，以兩種修補模式比較原始與最佳化 IR：24 次觀察器執行、1536 次呼叫、異常鏈與堆疊哨兵及負向對照。僅改標頭的 EXE 至 DLL 適配要求無 TLS 並保留原始程式碼；外層 SEH 觀察器提供異常搜尋。其他 MSVC 形式仍僅涵蓋分析與拒絕。

`RegistrationEH4Wrapper.*` 涵蓋兩個基址、可寫與唯讀執行階段資料、MXCSR 分支、逐路徑定義、呼叫者框架隔離、指令與儲存重疊及精確 PE 重定位。兩種 MSVC 形式各有獨立負向對照。

`LocalUnwindInsideCheckedSEHHandlerCarriesTheParentFrame` 檢查經過證明的 Windows x64 SEH 處理器及共用一般/例外入口中的區域展開呼叫。反例涵蓋展開配置不一致、SP 不穩定或寬度不完整、獨立根、不完整輸入、缺少或偽造例外邊、工作量耗盡、未知堆疊記憶體載入、外部目標重定位及不可信執行階段。LowIR 呼叫證明與模組憑據均進入 SSA 驗證；一般傳回接續測試保留各自的入口規則。

`OrdinaryInternalReturnsRetainTheParentsReturnPC` 和 `OrdinaryInternalWritesCanUseTheParentsPrivateAllocation` 在 PE、ELF、Mach-O x64 及 ELF i386 上檢查父返回位址損壞和不相交的父區域變數寫入。只保住被呼叫者的返回位址不能授權一般呼叫。

`LLVMFrameSlotProof.RepeatedClosedQueriesDoNotRepeatProofWork` 在 x86、x64、ARM 與 AArch64 上限制重複肯定及否定查詢的工作量。上下文測試保留繫結值、入口 SP、位寬與零預算的拒絕，並在暫時或重建的可行圖及函式切換後捨棄舊答案。

`RegistrationState.LocalUnwindRetiresLevelsAfterCheckedFinallyEffects` 也檢查低於邊界的提前停止、哨兵退出、父層級跳過請求索引，以及不同停止層級的合併。實際經過的 finally 函式本體缺失時仍須拒絕；跳過的清理不能提供堆疊框架寫入效果。

`RegistrationState.LocalUnwindRetiresLevelsAfterCheckedFinallyEffects` 亦涵蓋表外常數上界、無符號高半區及 -2。零步退出保留原層級與框架記憶體事實；動態上界及無效目前層級仍遭拒絕。

`RegistrationState.MalformedSEHScopeGraphsPublishNoStateFacts` 檢查解析已完成但含錯誤哨兵、循環、前向或越界連結、無效初始層級及處理器/過濾器角色的記錄。初始活動範圍與空表對照案例驗證 EH3/EH4 的合法框架哨兵仍被保留。 超出指標寬度的處理器及過濾器位址也會遭拒，且不發布事實。

原始碼登記狀態求解器對物件借用、catch 物件建構與 local-finally 寫入共用管理區邊界檢查。`RegistrationState.SEHObjectBorrowsExcludeSavedStackAndExceptionPointers` 與 `SEHObjectWritesCannotBorrowWholeOrPartialCookieCells` 涵蓋 EH3/EH4 對 SavedESP、例外指標與 cookie 槽的讀取、寫入及部分重疊。`RegistrationCallback.RealignedCatchObjectsCannotReplaceRuntimeAnchors` 獨立檢查入口框架保存槽，無須依賴後續重新載入才發現覆寫。相鄰一般物件仍可合法借用。

`RAMReservationTests.cpp` 驗證公開寫入記錄的同值及 ABA 寫入、保留切片、位址重用、兄弟映射、回復、取消、故障前已提交寫入和不透明執行。`UnpackDriver.RelocationFactsRequireUninterruptedLoaderWrites` 在偏好、向下重定位和核心載入位址檢查具有獨立生命週期的載入事實：還原位元組不會恢復已失效的來源證明。`DriverGuardExecution.SessionFixupsInvalidateOriginalLoaderFacts` 區分活動 CFG 指標替換與未啟用 CFG 的後援指標保留。

`UnpackDriver.SnapshotPreservesOnlyUnmodifiedLoaderRelocationFacts` 檢查 PE 輸出、獨立 DIR64 讀取器、模型重定位及對重寫除錯記錄的排除。`UnpackDriver.SnapshotRelocationFactsBindSourceAndFormatWrites` 拒絕來源、基址或順序不符，並排除格式化替換，即使位元組相同。這些檢查驗證診斷中繼資料，不代表原生復原成功。

`OnlyCanonicalWaitPreservesLocalFinallyFrameEffects` 檢查九種 intrinsic 形式、finally 的父框架寫入效果、還原後的參數 ESP、registration 移除與保留的例外分派入口。僅規範 FWAIT 通過，其餘八種畸形或不同 intrinsic 形式繼續拒絕。

`NeverDNativeFinallyInputTests` 獨立承載 MSVC 輸入矩陣。通用 `NeverDPipelineOutcomeTests` 在所有 CI 平台仍須執行，不依賴可選原生夾具。聚焦 Windows EH 作業以已驗證映像編譯並執行原生輸入目標。macOS CI 為原始碼替換夾具明確選用 Homebrew Clang 22，與建置 NeverD 的編譯器獨立；不支援的替換堆疊探測方法仍被拒絕。

MSVC 單元測試目標使用 `/bigobj`，允許 GoogleTest 和 LLVM 範本實例產生更多 COFF 節；其他編譯器設定不變。設定檢查核對實際產生的測試編譯命令，編譯及執行仍由原生 Windows CI 驗證。

檢查模式的雙移位在目標和 flags 未定義時，報告遮罩後的計數及運算元寬度。`X64DoubleShift` 驗證型別化退出與舊錯誤介面保留原因，且沒有暫存器或 RAM 改變以及記憶體存取觀察；驅動夾具驗證該原因在情境派發前仍保留。

## 原始碼與原生物件 patch

目前擴充清單位於 `unittests/Inputs/source-patch-expansion.json`：283 項 CPU 矩陣、14 項配置、16 項回呼、265 項例外契約，以及精確的主機 C API 清單。`scripts/qualify_source_patch_expansion.py` 要求乾淨、精確的原始碼提交執行完整清單，零失敗、零略過。`scripts/check_source_patch_expansion_runtime.py` 另經原生 OS 載入器執行回呼、相依項及組合 IR／物件映像：每主機 84 次功能、84 次例外觀測與兩項缺少程式庫／符號對照，檢查實際新舊共用程式庫、浮點／堆疊參數、重複原實作呼叫、恰好一次清理、載入中繼資料與發布雜湊。CPU、相容層與原生 OS 行程證據保持獨立。

六個選定的原生 OS／ISA 工作皆零失敗、零跳過：3669 次 GoogleTest 執行、1008 次原生行程觀測（504 次功能、504 次 C++ 例外）、12 次實際載入拒絕、96 個映像及 84 份發布憑據。

| 主機 | 原始碼 | Harness | CI 工作 | 測試 | 觀測／拒絕 |
|---|---|---|---|---|---|
| Linux x64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [197126208b6](https://github.com/gmh5225/test_mac_intel/commit/197126208b665bec0db5c6dc74278931300229af) | [116845056048](https://github.com/gmh5225/test_mac_intel/actions/runs/38861651227/job/116845056048) | 626 | 168 / 2 |
| Linux ARM64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [197126208b6](https://github.com/gmh5225/test_mac_intel/commit/197126208b665bec0db5c6dc74278931300229af) | [116845055863](https://github.com/gmh5225/test_mac_intel/actions/runs/38861651227/job/116845055863) | 600 | 168 / 2 |
| macOS Intel | [b7a180c7ac3](https://github.com/NeverSight/NeverD/commit/b7a180c7ac35fc2f05be3568a86104d42fc32800) | [cba0906a114](https://github.com/gmh5225/test_mac_intel/commit/cba0906a11461d6e29bbe68f9337515fe084b610) | [117185095063](https://github.com/gmh5225/test_mac_intel/actions/runs/38963782346/job/117185095063) | 624 | 168 / 2 |
| macOS ARM64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [f6311a611e0](https://github.com/gmh5225/test_mac_intel/commit/f6311a611e095bcffb7537c7ae3b40c826d1e2e1) | [116879179194](https://github.com/gmh5225/test_mac_intel/actions/runs/38872352550/job/116879179194) | 624 | 168 / 2 |
| Windows x64 | [76ce83e138d](https://github.com/NeverSight/NeverD/commit/76ce83e138de639b8d75206c78bd5ccbb9cfd8dd) | [a42b117681f](https://github.com/gmh5225/test_mac_intel/commit/a42b117681f81d922e09d98ccb1a1c4525055947) | [116908799030](https://github.com/gmh5225/test_mac_intel/actions/runs/38881414688/job/116908799030) | 598 | 168 / 2 |
| Windows ARM64 | [76ce83e138d](https://github.com/NeverSight/NeverD/commit/76ce83e138de639b8d75206c78bd5ccbb9cfd8dd) | [cba0906a114](https://github.com/gmh5225/test_mac_intel/commit/cba0906a11461d6e29bbe68f9337515fe084b610) | [117014878954](https://github.com/gmh5225/test_mac_intel/actions/runs/38913475295/job/117014878954) | 597 | 168 / 2 |

這些產物僅驗收下表的實際原始碼與 harness 提交；後續 dev 整合及文件提交另有本機與文件檢查。早期失敗或取消的工作仍保留為失敗。歷史 216 次補充觀測、PE ARM32 及舊 32 位元 Apple 的 CPU／相容層結果，不構成新能力的原生硬體或 C++ 例外證據。

Windows ARM64 驗收使用原生 ARM64 Unicorn C DLL：以固定子模組與已驗證的 LLVM-MinGW 工具鏈實際建置，產生 MSVC 匯入程式庫並明確覆寫 CMake 目標。隔離的建置副本驗證三項主機修正：非 SEH 跳躍函式對、具指令快取同步的 ARM64 頁面提交回呼，以及適用 Windows LLP64 的 64 位元立即數遮罩。子模組原始碼及版本不變。這證明 CPU 矩陣測試主機可用，不表示預設 MSVC ARM64 JIT 已受支援。五項主機復原檢查與補丁行程的原生執行、C++ 例外證據分開記錄。

[source-patching.md](source-patching.md): `CPU` — source / IR / object, 283 checks.

`NeverDSourcePatchTests` · `NeverDSourcePatchMatrixTests` · `SourcePatchPE` · `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` · `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1`.

目前矩陣要求 283 項檢查成功，涵蓋原始碼／IR／原生物件、四架構三格式、ARMv7k watchOS 與 ARMv7 iOS、可寫／唯讀狀態、浮點／堆疊參數及兩次非零基底位址變更。舊 32 位 Mach-O 容器保留真實編譯器程式碼及中繼資料，執行結果不代表作業系統驗證；物件不虛構 MC 範圍身分。

[原始碼與原生物件 patch](source-patching.md)

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDSourcePatchMatrixTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDSourcePatchMatrixTests)$' \
  --output-on-failure --parallel 4
```

`OriginalBinaryUndefinedIndependence.KernelPackedFlags*` 檢查 CPL0 IF 清除／設定與 CPL3 反向控制、profile 匹配及摘要區分、TF/AC/IOPL 拒絕、關閉一般觀察後仍須檢查最終 IF 相依、還原與精確／少一操作預算。`InterpreterMachineStateModel.GenerationRefusesUnsupportedOrMalformedInput` 也確認此原生核心 profile 不能默默選用使用者態原始碼 ABI。正式未定義指令 admission 與驅動還原 guards 未變更。

`NeverDX86X87IntegerLoadTests` 比較原始 `FILD m16/m32/m64` 與 Codegen、HighC、LLVMC 的預設/NoOpt 和 C O0/O2 路徑，觀察完整 binary80、保護位元組、控制字及已定義的 C1，涵蓋全部 RC、有效 PC 和異常遮罩。具體執行遍歷所有 16 位輸入與寬整數的二次冪邊界，檢查純轉換保留浮點狀態與填充位元組。反例涵蓋待處理/未知異常、精確記憶體範圍、畸形中繼資料，以及分支、平衡/不平衡迴圈和未知呼叫後的全路徑空槽證明。函式入口依呼叫慣例從空暫存器堆疊開始，槽內取值未定義；其他位置未知或已佔用的目標槽拒絕完整函式發布。原生 oracle 要求 x64 GCC/Clang；不認證完整 x87 TOP/標籤/狀態交付、堆疊溢位模擬、原生異常與記憶體故障優先級或 Linux/macOS/x86-32 原生執行。`NeverDLLVMCIntrinsicSemanticTests` 亦以 C O0/O2 和未定義行為陷阱執行至 64 位的純量 `llvm.abs`，檢查已定義的最小有號值與單次求值。

```sh
cmake --build build-release --target NeverDX86X87IntegerLoadTests NeverDLLVMCIntrinsicSemanticTests
ctest --test-dir build-release -L '^(NeverDX86X87IntegerLoadTests|NeverDLLVMCIntrinsicSemanticTests)$' --output-on-failure
```

受檢查的 KVM x64 執行透過 `withExecutionOwner` 將完整指令迴圈交給私有 vCPU 執行緒。准入、RAM 交易、回呼與預算仍由此迴圈處理；各次原生執行保留獨立控制和例外優先順序。呼叫端監控執行中的原生入口，確認取消完成後才返回。CPU 回呼在私有執行緒執行，不能依賴呼叫端的執行緒區域狀態；獨立原生入口的完成回呼仍在其呼叫執行緒執行。`ExecutionOwnerKeepsAdmissionAndTransfersOnOneThread` 與 `OwnedLoopDeadlineAcknowledgesAnActualNonExitingVCPU` 驗證所有權及實際取消；此後端變更不代表恢復驅動已通過認證。

原始碼 patch 的 Windows 工作流程還會執行 `scripts/check_source_patch_pe_runtime.py`：先產生 x86/x64/ARM64 的三份原始程式與 27 份替換產物，再為每種架構執行 30 次程序觀測。x86/x64 在 Windows x64 上執行，ARM64 在 `windows-11-arm` 上執行；提交、PE 架構、檔案雜湊及案例清單必須相符。此 C 程序配置不驗證 ARM64 C++ 例外。可用 `NEVERD_TEST_MATRIX_NEVERC=/path/to/neverc` 選擇普通 NeverC 產生器。3389.1.5 的 66 項配置涵蓋 x64/ARM64 × ELF、PE、Mach-O；它不支援 x86/ARM32，不能靜默切換編譯器。PE 適配器使用 `-fno-autolink`，外部 `.drectve` 物件仍會被拒絕。

矩陣也會依獨立的 ABI 清單核對編譯物件與外部原生物件的 `target` 憑據。錯誤物件測試隨後必須安裝並執行未修改的物件，作為有效輸入對照。

選用的 `NeverCProfiles/*` 在六種 x64/ARM64 設定驗證 30 項：C IR、C 物件、C hosted DynCode、非內聯輔助函式與遞迴，以及拒絕 C++。`SourcePatch.NeverCRejectsCppBeforeStartingTheCompiler` 不需安裝 NeverC，也能證明在啟動前拒絕。`SourcePatchException.NeverC*` 執行純 C 結果與穿過兩層 hosted C 框架的例外回呼；Clang C++ 例外另行驗證。Swift 暫存器及記憶體純量轉換在兩種最佳化層級檢查結果位元與 MXCSR；行動端只接受 C 後端精確的捨入 pragma 前綴，仍拒絕條件宣告與修改過的指令。

```sh
NEVERD_TEST_MATRIX_NEVERC=/path/to/neverc build-source-full/bin/NeverDSourcePatchMatrixTests --gtest_filter="NeverCProfiles/*"
```

原生生產語料固定 NeverC `182fd2c5dc`，搭配獨立原程式與目前 NeverD 安裝器。`check_source_patch_hosted_pe_runtime.py` 每種 Windows 架構要求 36 次 C IR/物件/hosted 與兩層 hosted C 展開觀測；`check_source_patch_elf_runtime.py` 每種 Linux 架構要求 120 次 C、hosted 傳播及九種 Clang C++ 例外情境觀測。憑據、摘要及真實主機架構必須相符；不表示 CI 主機執行了 NeverC 編譯器本身。 Linux 清單在 x64、ARM64 分別涵蓋 Clang IR、Clang 原生物件與 GCC 原生物件各九種例外情境；NeverC 仍僅處理 C。

舊翻譯設定的 204 次觀測僅為歷史記錄，不能證明目前純 C 契約。目前三條 NeverC 路徑均使用 C，Clang C++ FH3 獨立驗證。macOS x64 使用 Rosetta 2；Unicorn/QEMU 的 CPU 結果不能替代原生作業系統與例外展開驗證。

`InterpreterSpecialization.HighAddress*` 與 `BinaryLowIRRefinement.HighAddress*` 涵蓋高位址入口與轉移、重疊指令範圍、原始返回位元組、堆疊還原、與標籤數值相同的資料、無效或缺失程式碼及精確／不足預算。獨立位元組執行器與修改返回值的反例區分執行時數值和 CFG 標籤。


`NeverDRawEnvironmentRequirementTests` 檢查 LowIR 複製、完整及格式錯誤的標記、嚴格與非嚴格模擬、符號單步及序列執行、Low-to-Med 轉換、直接 C/LLVM 產生、機器狀態包裝及再次特化。一般成功對照和不可達標記負例涵蓋靜態獨立性、精化關係兩側及原始二進位至候選的精化；拒絕時不得發布憑證。

`PEFixedImageTest.RawCode*` 涵蓋高低位址的外部返回函式、原始返回位址、完整暫存器與位元組記憶體、未知可寫全域資料、完整槽讀取、缺失程式碼、完整映像排除、異常及未使用宣告、精度細化、明確別名契約與回執變更。恰好及少一單位的準備、結果與操作預算測試包含多映射、多繫結和混合終止退出。`PipelineRefusesUnusedRawEnvironmentDomains` 驗證在恢復前拒絕原始碼輸出。

`RawCodeNativeReturn*` 檢查兩個實際儲存的返回位址、可別名的間隙、被捨棄的未證明單元、窄位址拒絕、完整暫存器與記憶體效果，以及精確證明預算。`SymStorePreservation.Additional*` 與 `SymStorePreservation.AbsentAdditional*` 檢查兩種位元組順序下的範圍聯集、寫入後的記憶體版本、缺失位元組、無效範圍，以及預算不足時不修改狀態。

`FrameOffsets.*Normalization*` 涵蓋精確恆等式、額外輸入、根身分、無快取見證的不可達述詞、預設行為、結構准入與測量計費，以及呼叫後的節點超限拒絕。`FrameNormalizationPreservesStoresAndNativeReturns` 與 `RawCodeFrameNormalization*` 使用獨立位元組檢查器驗證原始記憶體效果與實際返回位址，並涵蓋適用的兩種位元組順序、精確及不足的操作預算與回執竄改。`FrameNormalizationStrategyBindsIndependentProof` 檢查兩種二進位證明身分。

`NormalizationRetryReusesOriginalTranslatedQuery` · `IncompleteNormalizationRetryNeverSuppliesCachedEvidence` · `NormalizationTheoremsNeverPopulateFiniteDomains`.

`NormalizationFeasibilityCachesExactTranslatedTheorems` · `NormalizationFeasibilityRejectsIncompleteAndUnrelatedProofs` · `NormalizationFeasibilityRetainsStorageAndWorkLimits`.

`MachineExitRetReadsAliasedBytesBeforePhysicalPop` · `MachineExitCallCapturesTargetBeforeAliasingPush` · `MachineExitJumpRetainsDynamicAndOriginalDirectTargets` · `MachineExitKeepsInternalCallsAndReturnProofs` · `MachineExitRequiresExactDomainBytesAndTransferKind` · `MachineExitIntegrityBudgetsAndOrdinaryConsumers` · `MachineExitProvesLiveInternalReturnCells`.

`ConstantAddressesReuseOnlyCompletedPredicateProof` · `ConstantPredicateReuseStillRequiresEachReadCertificate` · `ConstantPredicateReusePreservesInfeasibleControlEdges`.

`NormalizationChargesOnlyTheUncachedReadabilityPrefix` / `ReadabilityPrefixInspectionPreservesLazyAndCopiedCaches` 檢查快取歷史不再重複計費、新增寬常數仍需計費、工作或節點額度不足仍拒絕，以及可讀性快取副本保持獨立。

## 原生 Lift 驗收

`Lift native qualification` 工作流程負責先前未完成驗證的 108 項（62 項失敗與 46 項略過）。它在原生 Linux x86-64 執行器上安裝 Clang 23 或更新版本、GNU GCC 與 i386 開發函式庫，並初始化固定版本的二進位語料。`unittests/Inputs/lift-qualification.json` 保留所有原始測試識別碼。`scripts/run_lift_qualification.py` 拒絕遺漏、重複、停用、略過、失敗與非零程序結束狀態；`qualification.json` 記錄逐項通過結果、原始碼與語料版本、編譯器版本和二進位雜湊。

此設定實際執行 i386/x86-64 對照、x87 擴充精度，以及兩種最佳化層級下產生的 Swift SSE 結果、狀態與未遮罩例外測試。AArch64 一致性測試解碼固定版本 Rust 執行階段的真實 `.text`。跨目標解碼不代表在該目標上原生執行；Windows/Linux x64/ARM64 使用獨立的原始碼修補原生程序工作，macOS 使用本機驗證。

```bash
python3 scripts/run_lift_qualification.py \
  --binary build-release/bin/NeverDLiftTests \
  --neverd build-release/bin/neverd \
  --output build-release/lift-qualification
```

原生設定也要求通過 LLVM-C 寬整數常數與儲存檢查，以及 i386 合成表的原生執行。Swift 訊號觀察器使用獨立的原始儲存，在兩種最佳化層級下分別驗證未寫入的正例、提前寫入狀態與結果的反例。訊號處理器讀取仍處於 Swift `inout` 存取期間的變數會觸發獨佔存取錯誤，使例外觀察失效。

`NeverDFPParameterMaskTests` 執行共用 ABI 套件與 `FPParameterMask.*`，保留有效位元組、先前儲存、歧義定義及未遮罩回傳路徑，只排除完全清零或取代的位元組；涵蓋 D0 中間傳遞、D16-D31 暫用暫存器及浮點回傳匯合的兩條路徑。`NeverDARM32ObjectImmediateTests` 獨立執行五項 ARM32 主機 C 差分，Windows EH CI 用 Clang 18 檢查包括與 Clang 23 不同的 NEON zip/mask 形式。直接與間接呼叫在 ABI 運算元尚未恢復時，保留明確準備的浮點暫存器。

原生 Linux x64 工作還強制驗證三條 C++ 例外替換路徑：Clang IR、Clang 原生物件與 GCC 原生物件。XML 與程序結束狀態分別稽核，任何失敗或略過都會使驗收失敗；這些 C++ 輸入不使用 NeverC。

原生驗證工作從原始碼建置固定版本的 LLVM 分支，包含 x64 PLT/AArch64 說明符作用域修正。僅使用 r4 預編譯套件不能完成 Clang IR 例外路徑的能力驗證。

## Darwin dylib 匯入偏移

`StartupDylibAddendsPreserveDataAndTLSAliasing` 驗證 +8/-4、TLS 指標修改與新程序重設，C、CLI 和實際 Python 整合涵蓋各組態。必要清單為每組態101種方法、303個相符 ARM64 身分，共用原生目錄保持82項；無法使用的硬體不計為原生執行。

[Darwin](../darwin-emulation.md#explicit-startup-dylibs-and-main-thread-tls)

## 普通 Darwin 整檔案鎖覆蓋

`DarwinAdvisoryLockOptions` 和 `DarwinAdvisoryLockTest` 涵蓋整檔案鎖：初始物件與預算、兩種頁大小、動作優先順序、升級/降級、FD/種類順序、dup/fcntl/dup2 生命週期、硬連結、重新命名、被持有的零名稱 unlink 和建立拒絕。嚴格的 C/CLI/Python 與無 SDK 工作負載在五個軟體配置和三個匹配的 HVF 配置上執行，所有 237 個匹配的 ARM64 原生案例必須通過。Intel 原生、實體 iOS、外部對端和等待生命週期仍未驗證。


## 普通 Darwin 檔案同步覆蓋

`DarwinSynchronizationOptions` 和 `DarwinSynchronizationTest` 涵蓋初始授權、共用預算、兩種頁大小、描述元存取模式、缺失與空提供器、FD/種類順序、dup/fcntl/dup2/重用、連結、重新命名、被持有的零名稱 unlink 以及重建物件的拒絕。無 SDK 工作負載與 C/CLI/Python 在五個軟體配置和三個 ARM64 HVF 配置上執行，所有 249 個匹配的 ARM64 案例必須通過。Intel、實體 iOS、持久性、完整取消和非同步等待仍未驗證。


## 普通 Darwin 資料同步覆蓋

`DarwinDataSynchronizationOptions` 和 `DarwinDataSynchronizationTest` 涵蓋初始准入、兩種頁大小、FD/種類/提供器順序、缺失/空環境、dup/fcntl/dup2/重用、重建以及已提交的寫入/截斷記錄；`DarwinSynchronizationTest.DataGrantCannotSupplyFileCompletionProvider` 和 `FileGrantCannotSupplyDataCompletionProvider` 表明兩種用途都不能替對方提供授權。所有 249 個匹配的 ARM64 案例必須通過。Intel、實體 iOS、持久性、取消和非同步等待仍未驗證。


## 新建普通 Darwin 完成覆蓋

`DarwinCreatedSynchronizationOptions` 和 `DarwinCreatedSynchronizationTest` 涵蓋策略前提、獨立用途與預設值、初始/建立分離、連結、重新命名、被持有的刪除、重建、重用和失敗的准入。`CreatedRegularSynchronizationKeepsIndependentProvidersAndState` 在每個可用的匹配 ARM64 傳輸上都是必需的，行程報告案例在 `NeverDLinuxProcessTests` 中執行，預期值保留寫入後完整的 `F_GETFL` 狀態（65538，來自既有的 `FileWasWritten`（`0x10000`）擁有者）。Intel、實體 iOS、持久性和提供器/等待生命週期仍未驗證。


## 新建普通 Darwin 諮詢鎖覆蓋

`DarwinCreatedAdvisoryLockOptions` 和 `DarwinCreatedAdvisoryLockTest` 涵蓋策略前提、獨立預設值、既有的 `O_CREAT`、初始與新建描述元上的持久狀態、`F_SETFL` 歷史往返以及最終描述的釋放。`CreatedRegularAdvisoryLocksKeepProviderAndDescriptionStatus` 在可用的匹配 ARM64 傳輸上是必需的，嚴格的行程測試在 `NeverDLinuxProcessTests` 中執行，`SymbolicDescriptorTruncateAndControlShareOnlyDescriptions` 固定了已識別歷史對應的 `ENOTTY`（25）以及不透明流的零值。Intel、實體 iOS、外部對端和等待/提供器生命週期仍未驗證。


## 新建普通 Darwin 屬性覆蓋

新建一般檔案可透過明確宣告分別取得權限修改與擁有者修改能力。兩個開關預設關閉，啟用時需要完整建立策略。既有物件保留各自宣告的授權；名稱重用不會轉移權限。成功修改使用指定的 mutation_time 作為虛擬 ctime。擁有者與群組均不修改時仍需提供器並保持所有位元組不變。中繼資料或群組成員資訊未知時仍明確拒絕。

`DarwinCreatedAttributeOptions` 和 `DarwinCreatedAttributeTest` 註冊了 3 個准入案例，並在 4096/16384 位元組兩種頁上各有 13 個案例：獨立旗標與初始時間、既有的 `O_CREAT`、替換物件、每條 mode/owner 路由、未啟用與相等的已啟用 ID、未知的安全資訊或群組、被持有的 unlink、失敗的准入以及失效的中繼資料。`CreatedRegularAttributesKeepIndependentProvidersAndObjectState` 在可用的匹配 ARM64 傳輸上是必需的，嚴格 JSON 在 `NeverDLinuxProcessTests` 中執行，所有 252 個匹配的 ARM64 案例必須通過，且原生時間戳不是虛擬 ctime 的字面值。Intel、實體 iOS、完整框架、root 權限和通用 DAC 仍未驗證。


## 普通 Darwin 完整同步與屏障完成覆蓋

完整同步與屏障同步透過明確宣告的提供器分別完成一般檔案操作。既有物件與新建物件的授權獨立；建立開關預設關閉，啟用時需要完整建立策略。完成操作保持模型所有觀察不變，並忽略未使用的參數。屏障能力直接提供，不執行掛載提升或退回。兩種宣告都不刷新主機儲存，也不證明實體持久化。

`DarwinFullSynchronizationOptions` 和 `DarwinFullSynchronizationTest` 註冊了 3 個准入案例和 12 個參數化案例，涵蓋 4096/16384 位元組兩種頁以及命令 51/85：預設值、策略前提、存取模式、載體、錯誤或已關閉的 FD、缺失/空/其他用途的授權、dup/fcntl/dup2/重用、連結、重新命名、被持有的刪除、重建和失敗的准入。`FullAndBarrierSynchronizationKeepIndependentObjectState` 在每個可用的匹配 ARM64 傳輸上都是必需的，所有 255 個匹配的 ARM64 案例必須通過。原生對照只顯示觀察到的完成結果，不證明 barrier 支援或持久性；虛擬 inode 准入耗盡屬於不受支援，而不是臆測的 `ENOSPC`（28）。


## 顯式普通時間戳修改

明確宣告的時間修改提供器獨立授權一般檔案。既有物件與成功新建一般檔案的權限分開；建立開關預設關閉，啟用時需要完整建立策略。NULL 請求只使用另行宣告的目前時間樣本。請求時間的儲存規則與固定虛擬 ctime 是不同觀測。模型不讀取主機時鐘或檔案系統，完整 macOS/iOS 框架環境仍未完成。

`DarwinTimestampMutationOptions` 和 `DarwinTimestampMutationTest` 涵蓋初始/新建授權、共用目錄限額、顯式與 `NULL` 請求、飽和、birth 時間邊界、錯誤順序、有效所有權與群組權限、完整的帶守衛 stat 記錄、硬連結、重新命名和被持有的 unlink。C++ 行程、嚴格 JSON、C/CLI 以及一個 Python 方法涵蓋五個軟體配置和三個必需的 ARM64 HVF 配置，每個匹配的 ARM64 案例都必須通過；原生捕獲只是其所在檔案系統上的證據，不是通用的儲存規則。Intel、實體 iOS 和通用 `setattr` 生命週期仍未驗證。

## 顯式檔案系統觀測

明確宣告的檔案系統快照獨立提供一般檔案和目錄的容量、類型與掛載名稱。零值和空名稱都是有效輸入，模型不讀取主機檔案系統。繫結隨實際物件保留，支援複製描述符、移動及刪除後仍開啟的物件，替代名稱不繼承舊繫結。成功建立一般檔案時，只有明確啟用建立權限並提供完整建立策略，才使用實際父目錄已有的快照。這補上可用的檔案環境查詢入口；完整 macOS/iOS 框架環境仍未完成。

`DarwinFileSystemOptions` 和 `DarwinFileSystemTest` 涵蓋精確的寬/有符號欄位、UTF-8/空/最大長度名稱、完整的帶守衛記錄、路徑/FD/輸出順序、無副作用的部分輸出、群組搜尋、root/特殊/未知祖先、隱式目錄、被跟隨的連結、dup/fcntl、相同 ID 不繼承、重新命名、被持有的 unlink、重用以及顯式/預設/未繫結的建立。C++ 行程、嚴格 JSON、C/CLI 和一個 Python 方法在五個精簡配置上執行常規模式與獨立的虛擬模式，三個匹配的 ARM64 HVF 案例均為必需。Intel、實體 iOS、預設致命的子行程清理和完整的 Apple 框架仍未驗證。

`DarwinCreatedAttributesPublic.PreserveProvidersAcrossCAndCLI` 分別註冊五個平台案例，在原有每例 30 秒限制內保留全部 180 次 C API/CLI 執行。`DarwinCreatedRegularAttributesRejectMalformedProvidersBeforeLoading` 保留十個無效輸入。行動端回歸檢查原文不變並拒絕修改後的指令；純量、呼叫/Blocks 與 Swift 復原必須重新編譯並執行全部十二種組合，再執行 `test_mobile_ios_single_session.py`。

## 宣告式掛載列舉

掛載表列舉現在支援依宣告順序查詢快取，以及使用明確提供的成功更新結果。每個行程維護自己的快取，重複記錄保持獨立，空表與未知表有明確區別。這補上了 Apple 應用程式常用的一類檔案系統查詢；dyld、Mach IPC 與完整的 Objective-C/Swift、Foundation/UIKit 環境仍未完成。

`DarwinMountEnumerationOptions` 和 `DarwinMountEnumerationTest` 涵蓋兩種頁大小、共用的條目/位元組預算、重複項順序、有符號及高位的大小載體、未知與空表、`NULL` 與過短的輸出、旗標優先順序、部分記錄、較晚缺失的刷新與故障、快取重置以及獨立的 `statfs`/`fstatfs` 觀察。嚴格 JSON 測試會觸及兩個巢狀的快照解析器，並保持單獨的 64 KiB 封包；三個匹配的 ARM64 HVF 案例均為必需。Intel 硬體、實體 iOS、預設致命的子行程清理和完整的 Apple 框架仍未驗證。

## Swift 純量指令補全

還原的 x86_64 Swift 支援暫存器與記憶體形式的純量 ADD/SUB/MUL/DIV、有號 32/64 位元整數至 Float32/Float64 的轉換，以及 Float32/Float64 雙向轉換，包括 VEX 形式。結果位元與完整輸入/輸出 MXCSR 成對保留。封裝運算、SQRT/MIN/MAX、FMA、捨入及近似運算仍明確拒絕；完整 macOS/iOS 框架環境尚未完成。

混合舊式/通用及舊式/VEX 案例驗證每個數值/狀態契約只有一個輔助函式。獨立原始 SSE 觀測與常數結果於 Onone/O 比較捨入、黏滯旗標、DAZ/FTZ、非正規數、有號零與 NaN；暫存器/記憶體控制涵蓋所有純量轉換方向。未遮罩算術及轉換陷阱要求原生 Linux x64 或 Intel macOS，且結果/狀態哨兵維持原值。ARM64 主機因 Rosetta 遮罩例外而明確略過這些陷阱檢查。

## 顯式普通目錄權限模式

明確宣告的 mode provider 現在支援一般目錄與一般檔案。初始目錄授權與新建目錄的獨立開關，都不取代命名空間變更權限，也不將權限傳給子物件。完整 dyld、Mach IPC、Objective-C/Swift、Foundation/UIKit 環境與 iOS 真機驗證仍未完成。

`DarwinModeTest` 涵蓋兩種頁大小，包括完整獨立的 stat 記錄、修改與相同的權限、嚴格授權、別名准入、獨立的初始/新建授權、載體、錯誤、遊標、移動/交換以及兩種命名空間/mode 順序。`DirectoryModesPreserveIndependentObjectAndNamespaceState` 在全部三個可用的匹配 ARM64 HVF 配置上是必需的，五個精簡軟體配置通過行程、C/CLI 和 Python。完整的 Darwin 擁有者是互不重疊的序列分片的組合結論，而不是一次完整、不分片的時序穩定性結論。Intel 硬體、實體 iOS 和完整的 Apple 框架環境仍未驗證。

## 顯式普通目錄時間戳

顯式目錄時間戳提供器現已支援初始目錄和新建目錄的 utimes/futimes，各自需要獨立授權。命名空間、模式和所有權權限保持獨立。完整 Apple 執行階段與框架及實體 iOS 驗證仍未完成。

目錄時間戳案例涵蓋兩種頁大小、帶守衛的完整字面 `stat` 記錄、初始/新建授權、全部時間/命名空間順序、別名、擁有者/非擁有者決策、移動/交換、被持有的刪除/重用和永久失效。五個精簡軟體配置和全部三個匹配的 ARM64 HVF 配置通過，完整的 Darwin 擁有者跨四個互不重疊的序列分片核對（不是不分片的時序穩定性結論）。實體 Intel/iOS、非擁有者/特殊的原生安全以及完整的 Apple 執行階段仍未驗證。

## 顯式普通目錄所有權

顯式所有權提供器現已支援獨立授權的初始一般目錄和新建目錄的 chown/fchown/fchownat。群組變更同時更新子物件建立使用的實際父目錄身分。命名空間、模式和時間戳記權限保持獨立。完整 Apple 執行階段與框架及實體 iOS 驗證仍未完成。

目錄所有權案例涵蓋兩種頁大小、帶守衛的完整字面 `stat` 記錄、獨立的初始/新建授權、全部 3 條路由和全部 3 種子物件型別的父目錄群組繼承、別名、已啟用/未啟用的 ID、群組資訊是否已知、移動/交換、被持有的刪除/重用和永久失效。五個軟體配置和三個匹配的 ARM64 HVF 配置通過；完整的 Darwin 擁有者跨四個互不重疊的序列分片核對，並對最初的客體逾時失敗做了隔離重播，這不是不分片的時序穩定性結論。實體 Intel/iOS、非擁有者/特殊的原生安全以及完整的 Apple 執行階段仍未驗證。

## 符號連結所有權迴歸測試

`DarwinSymbolicOwnershipTestData.h` 提供獨立編寫的、完整的 144 位元組 `stat` 記錄（帶兩個 8 位元組守衛），`DarwinOwnershipTests.cpp` 涵蓋精確的初始/新建授權、憑據與群組、描述元與 SEARCH 的錯誤順序、懸空/迴圈目標、別名/dup/移動/交換/被持有的 unlink/重用以及永久失效；嚴格 JSON 檢查保持各 Boolean、預設值和建立前提。`SymbolicOwnershipKeepsVnodeAndTargetGrantsSeparate` 透過 `scripts/NativeDarwinTests.def` 在每個匹配的原生平台上都是必需的；執行全部五個軟體配置、全部三個匹配的 ARM64 HVF 案例以及 C/CLI/Python 路徑（跳過不計入原生驗收）。Intel 硬體、實體 iOS 和完整的 Apple 執行階段仍未驗證。

## 新建目錄的檔案系統快照

新增獨立建立開關，可將新目錄繫結至實際父目錄已宣告的檔案系統快照。移動和刪除後，已開啟的描述元仍保留原繫結。完整 Apple 執行階段、框架和實體 iOS 驗證仍未完成。

新建目錄快照案例涵蓋兩種頁大小和兩條路徑、2200 位元組的帶守衛字面記錄、獨立旗標、零快照與未繫結父目錄、初始/符號連結排除、移動/交換後的父目錄繫結、被持有的 `rmdir`/名稱重用、失敗或 inode 耗盡的建立以及永久失效，在五個軟體配置和三個匹配的 ARM64 HVF 配置上執行。原生對比只排除五個動態 uint64 計數器。完整的 Darwin 擁有者跨四個互不重疊的序列分片核對（不是不分片的時序穩定性結論）。Apple 執行階段/框架、Intel 原生和實體 iOS 仍未完成。

## 符號連結 vnode 的檔案系統快照

明確宣告的檔案系統快照現已支援符號連結描述元，包括懸空和循環目標。路徑查詢仍跟隨目標。新符號連結透過獨立開關繫結實際父目錄快照。完整 Apple 執行階段、框架及實體 iOS 驗證仍未完成。

符號連結 vnode 快照涵蓋兩種頁大小以及路徑和 FD 兩條路由：2200 位元組的帶守衛字面快照、ID 相同的連結與目標宣告、未知/空/零快照、懸空/迴圈/非 UTF-8 目標、全部 8 種建立旗標組合、移動、被交換的父目錄、被持有的 unlink、替換以及精確預算。原生對比只遮蔽五個動態 uint64 計數器；五個軟體配置和三個匹配的 ARM64 HVF 配置通過，完整的 Darwin 組合結論只對其自身成立，不是不分片的時序穩定性結論。Intel 原生、實體 iOS 和完整的 Apple 執行階段仍未驗證。

`LLVMCValues.NativeBlockAddressesCannotBecomeZeroConstants` 檢查完整模組及單函式輸出中的基本區塊位址回傳、整數轉換、位址運算與巢狀表初始化。矩陣涵蓋 32/64 位元、兩種位元組序及 ELF/COFF/Mach-O 設定。不支援的符號常數也明確拒絕，不能變成空指標。這驗證輸出拒絕規則，尚未實作可攜的原生續接。

`X86_64_PipelineE2E.DecompileC_InteriorCodeAddressRefusesWithoutReplacingOutput` 完整模組和單函式 CLI 檢查涵蓋兩種最佳化，拒絕內部程式碼位址並保留既有輸出；其他原子指令函式仍须輸出 C。位址低位觀察未支援，LLVM 驗證不能證明其語義。


### 明確宣告物理記憶體清單

`KernelPhysicalInventoryTests` 檢查位元組單位、終止項、獨立配置、拒絕時無副作用、宣告複製、擷取依賴、固定頁面、物理識別和資源不足。`DriverPhysicalInventoryTests` 檢查嚴格傳輸，以及 Unicorn/KVM/WHP 上偏好和重定位位址的完整生命週期、動態查詢和釋放後讀取。未使用宣告的 UNPACK 對照仍拒絕還原。每個原生後端的 13 項皆為必跑；本機無法使用的平台執行仍記為略過。

### 明確宣告的核心虛擬位址隔離狀態查詢

`KernelVaShadowQueryTests` 檢查獨立旗標、精確/短/跨頁輸出、ULONG 截斷、兩個目標、重疊、權限、別名、物件、內容、IRQL 及相依性。`DriverVaShadowQueryTests` 檢查嚴格傳輸及 Unicorn/KVM/WHP 重定位生命週期中的匯入與動態查詢。未使用宣告仍拒絕 UNPACK 還原。每個原生後端的 19 項皆必跑；不可用的執行明確略過。原版本查詢測試覆蓋共用緩衝區檢查。

## 合併後的原始碼修補驗收

Linux 原生驗收也執行完整的 `HighSwiftEmitter` 測試集，涵蓋暫存器與記憶體轉換、legacy/VEX 輔助函式共用、原始 SSE 對照及未遮罩例外。請從修正後的 LLVM 原始碼建置：r4 可能錯誤編碼 i386 PIC 的 GOT 錨點，發布前現在會拒絕錯誤位移。10 項僅適用於 Linux/ELF 的 `SessionCAPITest` 在 macOS 和 Windows 上保留明確的平台略過；稽核嚴格比對名稱、所屬標籤及原始原因，在 Linux 上仍要求原生執行，略過不計為通過。使用宿主編譯器的無回傳函式測試會處理 Mach-O 符號名稱與還原出的原生參數寬度。

### 有界核心呼叫者內容擷取

`KernelContextCaptureTests` 驗證完整記錄、保護位元組、堆疊、旗標、別名、重疊、物件、權限、IRQL 和注入失敗。`DriverContextCaptureTests` 驗證即時 GPR/FPCW/MXCSR/XMM、重新定位生命週期、匯入/動態呼叫與相依性。12 筆逐位元組比較使用明確的 400000 指令測試預算；夾具使用 checked 初始 FPCW，獨立 collector 改變該值。每個原生後端 17 項皆必跑，Linux 的 WHP 不可用時明確略過；既有 x64/ARM64 使用者測試保護原行為。

### 跨越零點的符號區域座標

`SymRegionWrap.*` 檢查兩種位元組順序、跨相對零點的完整與局部存取、不回繞的輸入來源、複製後的未知狀態紀元、精確與不足的保存預算，以及絕對／純量範圍溢位的拒絕。`InterpreterSpecialization.NativeReturnCellProofKeepsStoreAcrossRelativeZero` 斷言符號位址仍為 `base - 1`，並以獨立位元組校驗器檢查完整 STORE 副作用、原生返回位址字與還原後的堆疊狀態。缺少分離證明或入口對齊時仍須拒絕。

### 循序執行範圍內的原始比較交換

`SymAtomicCmpxchg.*` 與 `InterpreterSpecialization.AtomicCmpxchg*` 涵蓋完整位元組效果、兩種位元組順序、舊值來源、輸入輸出別名、原生返回單元、跨匯合點的仿射溢出儲存失效、有序操作發生次數的保留、嚴格接納及精確／不足預算。獨立位元組校驗器僅模擬循序值語義。原始碼包裝對照採用初始化完整、結構有效的圖，要求在有序記憶體邊界拒絕。獨立 LowIR 對照另綁定完整 sidecar，並要求不產生憑證。原生二進位證明可能更早拒絕，因為 LOCK CMPXCHG 尚缺完整的架構未定義輸出稽核。原始收據檢查繫結記憶體順序、位址空間及目標運算元。宣告支援前應執行所屬測試集；測試定義本身不是執行證據。

`InterpreterSpecialization.AtomicUpdates*` 涵蓋 ADD/XCHG 的所有純量寬度與兩種位元組序、舊值輸出重疊、原生返回範圍、不改變值的操作保留、跨節點的新舊記憶體來源、明確域拒絕及框架保留的精確／不足預算。應與全部解譯器特化、條件儲存和原子符號測試一起執行；位元組校驗器僅提供循序值語義。

`InterpreterSpecialization.WideIntegerConcat*` 涵蓋兩種位元組序、高低字、常數輸入、重疊輸出、高字控制、非法形狀、精確／不足預算及未知記憶體來源保留。嚴格解碼的 `PSHUFD` 以獨立雙字索引驗證全部 256 種選擇值及相同／不同目的暫存器。`BinaryLowIRRefinement.WideIntegerConcatCompletesOnlyRawRecovery` 保留原生證明與兩種原始碼配置的拒絕。

`InterpreterSpecialization.Timestamp*` 以獨立值與狀態參考實作檢查完整讀數、高半部清零、獨立與重複讀取、暫存器／旗標／記憶體／區段基址保持、精確與不足預算、非法序列及未知位址來源。`BinaryLowIRRefinement.TimestampCompletesOnlyRawRecovery` 檢查原始還原完成並保留原生證明與原始碼配置拒絕。現有 `X86_64_Intrinsics` 時間戳案例檢查原始碼產生與單次讀取的完整位元結果；`DriverTimestamp` 另行檢查 Unicorn/KVM/WHP 共用時鐘策略、狀態保持、預算及溢位。平台略過不代表該後端已執行。

`KernelObjectTests.cpp` 驗證已知 ID、型別/權限/模式失敗、控制代碼資訊、輸出失敗無參照洩漏、卸載及堆疊重用。`DriverObjectTests.cpp` 在可用 Unicorn/KVM/WHP/HVF、Legacy/CheckedX64、偏好/重定位位址及協作/17 指令排程執行原創 `driver_objects.c`。`NativeDriverTests.def` 要求 KVM/WHP 結果；缺失或跳過仍為缺口。這些測試不證明 ACL、一般行程退出或未實作物件類別。

`KernelDataExportTests.cpp` 驗證身分、可用性、thunk 容量、唯讀/NX、未宣告偵錯器位元組及還原相依性。`DriverDataExportTests.cpp` 使用原創 `driver_data.c` 的真實 DATA 匯入，在可用後端、兩種契約和載入基址執行，涵蓋卸載與拒絕寫入/執行。情境、C ABI、CLI 和 Python 測試驗證布林宣告及報告傳輸。`NativeDriverTests.def` 要求原生結果；不可用後端仍屬覆蓋缺口。

`KernelNamespaceTests.cpp` 驗證型別、相對路徑、大小寫、緩衝區大小與複製順序、尾部位元組、權限、行程範圍、IRQL、失敗輸出及延遲刪除。`DriverNamespaceTests.cpp` 於可用 Unicorn/KVM/WHP/HVF、兩種契約、兩種位址及協作/17 指令排程執行原創 `driver_namespace.c`。`NativeDriverTests.def` 要求原生結果；不可用後端及未支援資訊/安全類別仍為缺口。

`KernelRegistryTests.cpp` 涵蓋獨立開啟、型別參照、複製控制代碼、行程範圍、通用權限、刪除身分、短/奇數位元組名稱緩衝區、輸出別名順序及失敗/容量邊界。`DriverRegistryObjectTests.cpp` 在可用後端、兩種執行契約及兩個載入位址下，以協作排程及17條指令排程執行原創 `fixtures/driver_registry_objects.c`；刻意洩漏指標驗證解除載入拒絕。原生驗收要求全部四種契約/位址組合。

`KernelDeviceStackTests.cpp` 檢查目前鄰居、借用與持有結果、輸入或鄰居的刪除狀態、最後參考退役、無效或損壞輸入，以及在增加參考前拒絕過高 IRQL。原創 `fixtures/driver_device_queries.c` 透過 `DriverDeviceQueryTests.cpp` 在可用後端、兩種契約及兩個載入位址上執行，涵蓋協作排程和 17 條指令搶占排程。測試驗證 detach/delete 後的儲存保留，並以刻意洩漏的參考驗證卸載拒絕；原生驗收要求四種契約/位址組合。

KernelFileObjectTests 與 KernelObjectTests 涵蓋具型別指標開啟、型別不符時清零輸出、通用權限、行程及全域計數、回呼內重開拒絕、錯誤路徑重試、請求行程結束、重複清理與暫止關閉。KernelPnpRequestTests 驗證延後 CLEANUP 的下層回應；KernelFrameworkFileTests 驗證回呼行程與 LOCK_CONTROL 路由。原創 driver_file_objects.c 保留指標生命週期測試。driver_file_handles.c 以協作式及 17 指令排程測試同步／暫止 CLEANUP、CLOSE、系統工作執行緒釋放、編號重用與刻意洩漏。真實 WDK 夾具 driver_kmdf_file_handles.c 驗證系統行程清理、恢復呼叫端關閉及無清理回呼；設定 NEVERD_KMDF_FILE_HANDLES_FIXTURE 與選用 NEVERD_KMDF_FILE_HANDLES_CFG_FIXTURE。DriverFileObjectTests 使用可用後端、兩種契約與基址。缺少 WDK 產物或後端會明確略過。檔案系統操作仍需另行涵蓋。 情境發起的 KMDF CLEANUP/CLOSE 保留呼叫行程、執行緒及 PreviousMode；測試 F 模式在另一檔案的 CLEANUP 中關閉保留控制代碼，並檢查返回後的內容恢復。

`KernelFileQueryTests.cpp` 驗證借用與原生緩衝封包、立即／暫止發布、IOSB 別名及填補、工作執行緒完成、生命週期、本機類別、控制代碼範圍和 IRQL/APC 拒絕。`KernelFileCreateTests.cpp`、`DriverFileSystemTests.cpp` 驗證六類中繼資料、長度與名稱。driver_file_queries.c、driver_filesystem_provider.c 跨可用後端、契約、基址及協作／17 指令排程執行；真實一般／CFG 使用 NEVERD_WDM_FILE_QUERIES_FIXTURE、NEVERD_WDM_FILE_QUERIES_CFG_FIXTURE、NEVERD_WDM_FILESYSTEM_FIXTURE、NEVERD_WDM_FILESYSTEM_CFG_FIXTURE。C API/CLI/Python 驗證來源、完整輸出及已處理失敗。原始核心有界探針涵蓋 156 項生產者與 18 項完成案例，明列配置、派送及通知邊界，不證明完整檔案系統或通用 APC；缺少硬體或外部映像仍明確跳過。

`KernelIRPStack.ReadWriteCompletionPreservesStoredFilePosition` 以獨立的 64 位元位置檢查同步／非同步檔案、立即／待處理完成、成功／警告／錯誤及零／非零長度。真正的一般／CFG `driver_wdm_stack.c` 測試映像在 READ、WRITE 和清理之間再次讀取位置。

處理器回歸涵蓋輸出邊界、NULL、巢狀還原、無效 IRQL 和匯入身分。原創 `driver_processors.c` 在不同後端、契約、基址及排程下執行入口、工作執行緒和 DPC。可選 `NEVERD_WDM_PROCESSORS_FIXTURE` 與 `NEVERD_WDM_PROCESSORS_CFG_FIXTURE` 以真正的 WDK 普通/CFG 映像驗證內聯呼叫和動態匯出；不可用後端明確略過。

整數格式化回歸涵蓋完整位元寬度、所有支援的進位、容量邊界、無效進位的處理順序、輸出別名與終止字元故障。原創 `driver_int64_strings.c` 在入口、工作項及卸載時檢查匯入與動態查找，並驗證提高 IRQL 後的拒絕行為。選用的 `NEVERD_WDM_INT64_STRINGS_FIXTURE` 與 `NEVERD_WDM_INT64_STRINGS_CFG_FIXTURE` 涵蓋真正 WDK 一般/CFG 驅動及可用後端、執行契約、載入基址與排程模式。


`DriverFileSystemTests.cpp` / `KernelFileSystemTests.cpp` / `DriverFileSystemExecutionTests.cpp` / `DriverScenarioPublic` / `test_driver_filesystem_integration.py`: 選用的 `filesystem` 在 DriverEntry 前宣告工作階段磁碟區。省略表示可用性未知，`[]` 表示無提供者；每個磁碟區明確包含根目錄。現有節點可經真實 CREATE 請求開啟，入口為 `ZwOpenFile` 及 `ZwCreateFile`、`IoCreateFile` 的 FILE_OPEN 形式。名稱查找、來賓篩選器、共用、控制代碼與指標生命週期使用共同擁有者，不讀取主機檔案。新增、覆寫、刪除、中繼資料查詢、資料 I/O、列舉與檔案系統控制仍未實作。 `NEVERD_WDM_FILESYSTEM_FIXTURE`, `NEVERD_WDM_FILESYSTEM_CFG_FIXTURE`, `NEVERD_TEST_DRIVER_FILESYSTEM_FIXTURE`, `NEVERD_TEST_LIBNEVERD`. `UnusedFileSystemDeclarationCannotAuthorizeRuntimeRecovery`: `configuration.filesystem` 保存輸入；頂層 `filesystem` 來自獨立狀態擁有者，增加 `device_object` 與節點 `end_of_file`，執行或投影驗證停止後仍保留。通用 `devices` 僅包含來賓裝置。工作階段磁碟區可在卸載後保留，但來賓物件、參考、控制代碼、附加與 IRP 必須釋放。任何宣告，包括 `[]`，均保留未重建相依性並阻止可執行 UNPACK 復原。舊版 Unicorn 可能在停止前提交遭拒寫入；診斷仍保留投影錯誤。

`KernelFileCreateTests.cpp` 涵蓋生產者返回前保留封包、共用失敗、非同步期間保留相對根目錄、明確取消、失敗／別名輸出與卸載清理。`DriverFileSystemExecutionTests.cpp` 在兩種契約、基址與可用後端執行原創及真實 WDK 普通／CFG 呼叫者，包含協作與指令時鐘排程。C API／CLI／Python 保留相同檔案身分。不可用後端仍為跳過，事件及 APC 探針邊界不代表完整核心。

`KernelFileTransfers` 涵蓋封包欄位、偏移哨兵、僅附加控制代碼、零長度、輸出別名、立即與擱置狀態、工作執行緒通知及發布前拒絕。`OriginalBufferedNativeFileTransfers` 與 `GenuineWdkBufferedNativeFileTransfers` 跨後端、執行契約、載入位址及排程執行匯入與動態查找呼叫。設定 `NEVERD_WDM_FILE_TRANSFERS_FIXTURE` / `NEVERD_WDM_FILE_TRANSFERS_CFG_FIXTURE` 使用真正的一般/CFG 映像；不可用後端明確跳過。

受檢 CRT 回歸涵蓋全部位元組／UTF-16 單元、參數截斷、唯讀且無需修改的緩衝區、計數／容量邊界、截斷、空指標順序、逐步別名、部分錯誤、已釋放儲存與掃描上限。原始 `driver_crt_strings.c` 和真實 `NEVERD_WDM_CRT_STRINGS_FIXTURE`／`NEVERD_WDM_CRT_STRINGS_CFG_FIXTURE` 在入口、工作執行緒及卸載階段檢查匯入與動態解析，並涵蓋被動／派送 IRQL 和兩種排程模式。原生閘門要求兩種契約與載入基址；宿主不可用項目明確跳過。

檢查型記憶體回歸區分全容量清零與錯誤時不改寫，涵蓋零計數指標、完整位寬、重疊、分頁／已釋放／唯讀儲存與操作上限。標頭探針涵蓋無符號 DOS 位移、64 位元結果、位址邊界、僅簽章接受及故障順序。原創與真實 WDK CRT 夾具在進入點、工作執行緒及卸載中執行匯入與動態呼叫。固定 WDK 標頭未宣告 `RtlImageNtHeader`，夾具提供本機 ABI 宣告；PE 型別及匯入程式庫仍來自真實套件。 固定 WDK 的 ntoskrnl.lib 將 memcpy_s 連結為客體程式碼；原創夾具驗證直接匯入，兩種夾具都驗證動態匯出呼叫。

`KernelFileTransfers` 驗證刷新權限、各裝置傳輸模式的無緩衝區封包、完整位寬 Information、分派返回前的發布與釋放、工作執行緒／受限 APC 通知及非同步／並行拒絕。既有原創與真正 WDK 檔案傳輸夾具亦執行匯入及動態查找的刷新呼叫，包含使用者 IOSB 與九種完成情形。

`KernelFileTransfers` 檢查控制封包欄位、ULONG 截斷、零長度指標、唯讀輸入複製、IOSB 別名、獨立輸入／輸出界限、延遲完成與原呼叫執行緒通知。既有原創及真正 WDK 傳輸夾具透過匯入與動態查找呼叫兩個控制 API，涵蓋四種緩衝區形態和九種完成模式。

回歸測試涵蓋雜湊輸出別名、窄參數、奇數長度、描述符重讀、循序重疊、配置失敗、NLS 拒絕、部分故障、生命週期及 APC_LEVEL。時間測試涵蓋紀元邊界、ULONG 上限及輸入輸出別名。原創與真實 WDK CRT 驅動在入口、工作執行緒及卸載時靜態和動態呼叫三項介面；入口亦驗證 APC_LEVEL。

純量大寫回歸窮舉 ASCII 及不依賴 NLS 的寬字元範圍，組合參數高位元，並檢查擴充值拒絕、精確參數數量與 APC_LEVEL。原創與真實 WDK CRT 夾具在入口、工作執行緒及卸載時驗證三項靜態匯入與動態查找。WDK ctype.h 保留 16 位元 wint_t，預期值不依賴宿主 C 執行階段。

偵錯回歸涵蓋三個入口的重複 short 規則、客體邊界讀取、逐級前綴緩衝、內嵌 NUL、已釋放或分頁輸入及 IRQL。原始與真實 WDK CRT 測試映像在入口、工作執行緒及卸載中執行靜態及動態前綴呼叫，涵蓋兩種排程、執行契約及載入基址。不可用後端明確跳過。

上下文查詢回歸涵蓋保留／失效執行緒、要求者／工作執行緒／附加上下文、模組邊界與空洞、精確輸出寬度、生命週期、權限及 IRQL。原始與真實 WDK CRT 測試映像執行靜態／動態 KernelMode 查詢，檔案查詢映像另測 UserMode 呼叫者。兩個 WDK 家族均有一般／CFG 映像；缺少的兩個宣告以真實 kit 型別補充本地 ABI。不可用後端明確跳過。

舊式 MDL 映射驗證涵蓋真實 WDK 靜態及動態呼叫、附加程序的工作執行緒、原創映像別名、模式窄化、IRQL、程序切換、過期描述符、重複核心映射及注入的別名預算耗盡。核心耗盡保留 MDL 並回報未建模的 bugcheck；使用者耗盡仍可捕捉。原始包裝器探針僅驗證參數轉送與傳回寬度，不驗證注入的映射器。

`KernelFileQueries.BaseDevice*` 檢查基礎裝置與兩層篩選裝置的差異、參照不變、忽略擴充指標、建立／清理／關閉階段、損壞記錄及 IRQL。原創與真實 WDK 一般／CFG 檔案查詢夾具在既有後端、重定位、排程及呼叫端生命週期矩陣中執行靜態與動態基礎查詢。

`KernelDevicePointer.*` 檢查參考保留、輸出重疊、失敗與資訊狀態開啟、暫止 CREATE/CLEANUP 後的呼叫端與 APC 還原、參數寬度、共用、輸出錯誤寫入順序、准入及卸載。原始及真正 WDK 檔案系統範例新增立即完成、工作項目完成 CREATE、工作項目完成 CLEANUP 和保留指標至卸載模式，包含動態查找。`KernelFileSystemExecution.*OpensExistingFiles` 涵蓋兩種排程模式、執行契約與載入基址；不可用傳輸仍明確略過。

`KernelMDLUserMapping.ProcessProbe*` 檢查參數位寬、操作正規化、IRQL、存活處理程序准入、探測期間執行緒身分、巢狀還原、例外後重試及附加/還原記憶體不足。真實 WDK 使用者映射範例執行靜態與動態呼叫，驗證解除附加後的真實例外處理器、附加狀態下的同處理程序呼叫、共用實體頁與完整鎖頁釋放。原始包裝及終止處理函式探針只證明明確注入輔助呼叫邊界間的控制流程，不代表整個核心行為。

`KernelObjects.FilterVersion*` 檢查嚴格參數數量、與呼叫者無關的結果及分頁 IRQL 邊界。原創及真實 WDK CRT 範例在進入點、工作執行緒與卸載階段使用靜態匯入和動態查找呼叫，進入點亦涵蓋 APC_LEVEL。原始兩條指令的探針不注入輔助函式，驗證完整回傳暫存器及無資料記憶體副作用。

`KernelPhysicalRAM.AddressQueries*` 與 `KernelMDLUserMapping.PhysicalQuery*` 涵蓋別名、位址空間身分、虛擬位址重用、精確邊界、完整位寬 PFN、IRQL、頁面鎖定及撤銷映射。真正 WDK 使用者映射夾具以 MDL PFN 核對靜態和動態 `MmGetPhysicalAddress`，涵蓋唯讀使用者檢視、DPC 層級系統檢視及舊鎖定別名存活時的重新映射。

`KernelMDLUserMapping.PrimaryQuery*` 涵蓋精確配置位元組、同頁相鄰擁有者、完整位寬位址、IRQL、釋放、別名、映射替換、讀取保護及不支援的主要映射投影。真正 WDK 夾具執行靜態和動態 `MmGetVirtualForPhysical`，包含 DPC 層級系統檢視，以及舊鎖定別名存活時的使用者虛擬位址重新繫結。

`DriverKernelModel.StackQuery*` / `KernelMDLUserMapping.StackQuery*` 涵蓋啟用、回收、巢狀環境還原、完整位寬邊界、IRQL、行程附加、輸出重疊及先 High 後 Low 的錯誤寫入順序。原創和真正 WDK CRT 夾具在進入點、工作執行緒和卸載時靜態及動態呼叫兩項查詢，檢查區域變數位於傳回範圍內，並在 DISPATCH_LEVEL 再次查詢邊界。

`KernelMDLChain.CreateMdl*` 與 `KernelMDLUserMapping.CreateMdl*` 涵蓋位寬、未改動位元組、空／回繞中繼資料、集區及堆疊生命週期、鎖、別名、失敗釋放、部分重用、IRP 拒絕及 IRQL。真正 WDK 夾具靜態及動態建立自有集區、呼叫者集區內部和堆疊描述符，驗證實體身分與完整卸載。原始探針區分欄位寫入、集區旗標轉換及注入的配置／釋放邊界。

`KernelMDLChain.AdvanceMdl*` 與 `KernelMDLUserMapping.AdvanceMdl*` 檢查重複跨頁、尾標記、末端拒絕、參數位寬、完整映射、失敗清理、權限、儲存與程序生命週期。真正 WDK 夾具執行靜態／動態推進及兩種清理路徑。原始探針區分完整推進、恢復輔助函式及注入映射類型／PTE 釋放邊界的取消包裝，不執行系統頁資料庫。

## 傳統對齊向量移動

`NeverDX86LegacyAlignedMoveTests` 檢查 MOVDQA、MOVAPS 和 MOVAPD 的暫存器保持，以及記憶體存取前的 16 位元組對齊，涵蓋位址寬度回繞和明確的 FS/GS 基底。未對齊存取必須保留目的暫存器與記憶體；缺少區段基底時仍拒絕。此處驗證提升與模擬語義；精確符號還原仍須另外證明保留的對齊條件。

```sh
cmake --build build-release --target NeverDX86LegacyAlignedMoveTests
ctest --test-dir build-release -L '^NeverDX86LegacyAlignedMoveTests$' --output-on-failure
```

`InterpreterSpecialization.Alignment*` 與 `PEFixedImageTest.RawAlign*` 檢查獨立餘數證明、非法輸入、精確預算、原生檢查的保留與憑據竄改。傳統移動指令稽核綁定包含對齊檢查的完整操作範圍，不證明不透明機器狀態組的保留。

```sh
cmake --build build-release --target NeverDInterpreterSpecializationTests NeverDPEFixedImageTests NeverDX86UndefinedEffectsTests
ctest --test-dir build-release -L "^(NeverDInterpreterSpecializationTests|NeverDPEFixedImageTests|NeverDX86UndefinedEffectsTests)$" --output-on-failure
```

`NeverDX86NativeStateAuditTests` 檢查標準 x64 REP MOVSQ 與傳統 LDMXCSR 的原生位元組及解碼詳情嚴格准入，完整操作範圍仍綁定至未定義輸出憑據。獨立完整狀態與有序複製預期涵蓋重疊、零次數、位址形式、缺失位元組及保留位元。執行仍須現有次數／方向、記憶體、有效 MXCSR 遮罩與合法性證明；此稽核不證明部分故障後的重新啟動或不透明狀態保留。

```sh
cmake --build build-release --target NeverDX86NativeStateAuditTests
ctest --test-dir build-release -L "^NeverDX86NativeStateAuditTests$" --output-on-failure
```

`NeverDX86ScalarMoveAuditTests` 對照原始位元組及完整解碼詳情檢查傳統 MOVSS/MOVSD 的嚴格准入。獨立位元組預期涵蓋暫存器合併、記憶體載入零擴展、純量儲存、所有對齊餘數、16/32/64 位元定址，以及完整暫存器、旗標與 MXCSR 保留。記憶體位元組缺失或寫入唯讀記憶體不得提交架構輸出。負例維持字串、VEX/EVEX、分段及格式錯誤形式的拒絕；憑據綁定完整操作範圍，不授予不透明狀態保留能力。

```sh
cmake --build build-release --target NeverDX86ScalarMoveAuditTests NeverDX86LegacyAlignedMoveTests NeverDX86UndefinedEffectsTests
ctest --test-dir build-release -L "^(NeverDX86ScalarMoveAuditTests|NeverDX86LegacyAlignedMoveTests|NeverDX86UndefinedEffectsTests)$" --output-on-failure
```

`SymStorePreservation.Independent*`、`RepeatedRegionsFormAUnionAndChargeEveryScan`、`EmptyIndependentRegionsKeepOriginalWorkAccounting` 與 `ExecutorUsesIndependentRegionsForOnlyOneStore` 涵蓋一次 STORE 保留兩至三個獨立目前根、兩種位元組序、跨相對零點的部分區間、重疊宣告、未保護間隙及寫入後未知值的世代。精確預算及少一單位的預算檢查完整計費，缺少的區域不得具現化。無效或越界參照、窄或常數基底、空或反向區間，以及實際寫入本身的基底均應拒絕且不改變狀態。空 `AdditionalRegions` 維持既有單根及 `AdditionalRanges` 計費。執行器檢查單次事件、同區域相鄰位元組及後續一般寫入的失效效果。`SymAtomicCmpxchg.IndependentRegionsShareTheWritePhaseAndItsBudget` 涵蓋比較符合及不符合、精確及不足預算、兩個保留根、舊值輸出及既有保守拒絕路徑。

`NeverDSymConditionalStoreTests` 涵蓋絕對與符號儲存區的有界位元組效果、雙端序、重疊、環繞、未知時期和精確預算。執行器測試包含 STORE、純量原子 ADD/XCHG/CMPXCHG、位址/值/輸出暫存器重疊、Old 延後發布、非法形狀及拒絕時 havoc。`SymStorePreservation` 以明確堆疊框架保留契約檢查同一原子寫入路徑，以及精確和少一單位預算。無描述元的一般執行行為不變；這些檢查不認證存取權限或完整程式恢復。

`NeverDSymConditionalStoreTests` 也涵蓋已證明保留與指定條件區域並存時的部分位元組別名、未追蹤區域的未知世代、精確與少一單位預算、無效區域，以及原子舊值的發布或拒絕。


`AbsoluteMemoryFactsTests.inc` 涵蓋絕對位址目標跨節點傳遞、衝突匯合、部分重疊及未知別名寫入，以及兩種位元組序和啟用/停用串接時的堆疊分離證明。獨立位元組執行器檢查副作用；缺少排除範圍或預算不足時必須拒絕。`SymStorePreservation.Absolute*` 與 `SymState.AbsoluteProjections*` 檢查區域共存、高位址、唯讀有界投影、寫入後的未知值世代和交易式拒絕。執行 `NeverDInterpreterSpecializationTests`、`NeverDSymbolicIntegerIntrinsicTests`、`NeverDSymMemoryKnowledgeTests`，再執行原生獨立性及 LowIR 精化測試。

絕對記憶體回歸涵蓋有界的連續與稀疏批次、完整寫入及單元的包含關係，以及框架邊界和排除邊界兩端的具體別名反例。有序與逆序區間聯集必須保留相同單元、捨棄間隙，並在保留預算少一個工作單位時維持狀態不變。

## 有限普通 RAM 讀取迴歸測試

`LowIRReadTrace.*` 檢查共用輸入、兩種位元組序、位址/寬度/順序/次數變更、所有分支、與先前框架寫入的部分重疊、未定義值、重複讀取的獨立性、精確及不足預算和迴圈拒絕。`OriginalBinaryUndefinedIndependence.OrdinaryReadTracePreservesNativeMemoryInputs` 檢查原始機器碼獨立性、機器碼到 LowIR 的精化及指標變更時的拒絕。執行 `NeverDLowIRRefinementTests`、`NeverDLowIRUndefinedIndependenceTests`、`NeverDOriginalBinaryUndefinedIndependenceTests`、`NeverDPEFixedImageTests` 和 `NeverDInterpreterSpecializationTests`。這些證明本身不認證編譯後的 C 或具體 CPU 後端。

## 原生純量查詢回歸測試

`NativeQueryTrace.*` 涵蓋獨立結果、四個零擴展、參數/次數/順序變異、未定義參數、一般讀取交錯、全部分支、未受影響狀態、嚴格編碼/細節審計、損壞組合、預算、摘要綁定及靜態/歸納拒絕。`NativeScalarQueryDescriptor.*` 驗證通用描述限制與實際憑據綁定。

`NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDInterpreterSpecializationTests`, `NeverDLowIRRefinementTests`, `NeverDLowIRUndefinedIndependenceTests`, `NeverDX86NativeStateAuditTests`, `NeverDX86LegacyGSRecoveryTests`, `NeverDPEFixedImageTests`.

陷阱回歸涵蓋 CC、F1 與 CD 03 的精確保留、偽造中繼資料拒絕、無後繼區域出口，以及精確與不足的操作預算。一般提供者中的陷阱不能繼續至同指令或下一指令的 RETURN。原始證明也涵蓋 UD2：不可達陷阱保留 Missing 審計，例外身分、位元組或審計不符必須拒絕；可達陷阱阻止原始證明與相對一般返回候選的精化。

`NeverDInterpreterSpecializationTests`, `NeverDPEFixedImageTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDLowIRRefinementTests`.

`NativeStackControl.TrapExit*` · `InterpreterSpecialization.TrapIntrinsicsCannotFallThroughWithoutAnAuthenticatedExit` · `PEFixedImageTest.MachineTrapExitEndsRegionAtDeclaredTrap` · `PEFixedImageTest.UndeclaredTrapRemainsUnsupported` · `PEFixedImageTest.MachineTrapExitRejectsNonTrapInstruction` · `NativeUndefinedIndependence.UntakenTrapStillRequiresExactEvidence`.

`NativeStackControl.JumpExit*` 檢查直接、暫存器及記憶體目標、反向與未對齊的槽、過期證據和暫存變數重疊。`InterpreterMachineRegionSourceTest.MemoryJumpExitsReadCurrentGuestSlots` 在選定值及新鮮未定義值兩種模型下，以 UBSan 執行 HighC、LLVMC 的 O0/O2 結果，比較完整狀態與記憶體，並涵蓋槽內容變化及前置別名寫入。固定地址案例要求 Linux x64；其 PE 位址位於 ASan 的影子記憶體空隙。執行 `NeverDInterpreterSpecializationTests` 和 `NeverDInterpreterMachineStateTests`。

這些檢查驗證宣告區域，不證明例外處理或原始碼／原生等價。


`PEFixedImageTest.EntryObject*`, `InterpreterSpecialization.EntryObject*`, `FrameOffsets.DisjointRelativeRangesKeepEqualRootsAndBoundaryBytes`.

入口物件回歸檢查符號複製、溢出槽與槽複製、執行期迴圈、遺失綁定與匯合、物件別名、完整寬／原子／分段寫入、相對邊界、無效宣告、憑據變異，以及準備和操作預算的精確或不足邊界及節點預算耗盡。獨立的位元組及暫存器判定器檢查保留效果。須一起執行所屬測試集與 raw 消費者拒絕測試；這些檢查不提供整函式、編譯後 C 或普通 ABI 憑證。

`NeverDInterpreterSpecializationTests`, `NeverDPEFixedImageTests`, `NeverDRawEnvironmentRequirementTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDLowIRRefinementTests`.

執行 `NeverDObjCSourceCallTests`（`SourceFrameAnalysis.*`）和 `NeverDCSourcePresentationTests`，檢查位元組來源、路徑一致性、遭覆寫或逸出的儲存、不可變映像範圍、預算、編碼及中繼資料邊界。`NeverDWorkerStackText` 編譯公開的 x64/ARM64 PE 樣例並透過兩條 C 路徑驗證，包括未知的覆寫。此測試需要 Clang 和 lld-link；Windows 原生執行需要另外驗證。

已驗證的指標呼叫參數即使由 LLVM 整數承載位址，也使用相同的映像文字註解。案例涵蓋 x86/x64/ARM64 的 COFF、ELF 和 Mach-O，包括遭拒的宣告、相同數值的整數、動態位址、可寫儲存及停用或跳脫的註解。參數仍保留原位址；顯示初始位元組不代表儲存不可變。

回傳型別分析與呼叫 ABI 還原共用有界匯入槽證明，追蹤匯入位址和已載入目標的複製。測試涵蓋 x86/x64/ARM32/ARM64 的 COFF、ELF 和 Mach-O，以及數值碰撞、動態位址、循環、區段覆寫與非 void 宣告。

<!-- i18n-section: desktop-gui-workflow -->
## Windows、Linux 和 macOS 桌面驗證

`NeverDGuiBytecode` 檢查拖放、成員切換與指令對應。`NeverDWorkerScriptSession`、`NeverDWorkerWebDocument` 驗證讀取器。`NeverDGuiNativeUi` 的 `documentChatPreviewsAndRevealsTheSelectedLine` 以本機模擬回覆測試六種格式的證據及定位按鈕。`NeverDHarness.Handoff` 應拒絕已被替換的檔案。

`NeverDGuiBytecode` 也檢查顯示行號與實際指令 PC 的跳轉、拒絕指令間的空位及導覽記錄。工作處理序測試涵蓋篩選分頁、Unicode 摘錄與重新讀取符合的行。`NeverDHarness.Appearance` 中的 `scriptSearchReadsTheExactSavedHit` 驗證鍵盤操作、切換分頁及返回原搜尋結果。

`NeverDGuiController` 涵蓋快速開始、四個檢閱分頁和拖放順序。使用實際工作程序執行 `reviewInputsShareTheDesktop`，將 `NEVERD_REVIEW_CAPTURES` 設為空白目錄即可檢視五種佈景主題。分別執行 `NeverDGuiObjectInspector`、`NeverDGuiWebReview`、`NeverDGuiComparison`、`NeverDGuiLineage` 驗證各工具。

將 `BRANCH` 換成待審分支，執行 `gh workflow run gui.yml --ref BRANCH`。兩個選項都不勾選時，會使用測試 SDK 執行完整桌面測試。先驗證原生滑鼠操作，再執行離屏 CTest，以免背景測試觸發的系統對話框攔截浮動視窗上的點擊。除了 CTest，也要檢查原生停駐記錄。視窗最大化時，捲軸仍會接收軌道上的點擊；調整大小時應拖曳同一邊緣未被遮住的部分。單獨啟用 `handoff_only` 即可在 Windows、Linux 和 macOS 上以實際引擎驗證交接。

從本儲存庫的分支向 `dev` 提交 PR 時，若變更符合[指定路徑](../../.github/workflows/harness-handoff-pr.yml)，GitHub 會自動要求執行交接測試。請確認 PR 最新提交的三個平台都已通過測試，不能只看排程工作是否成功。手動執行時請將 `handoff_head` 留空。

Linux 上的原生停駐與快速啟動測試共用 `run_x11_desktop.py`。除了確認 Openbox 已接管 X11 螢幕，還要等它發出 `--startup` 訊號。視窗管理員公布身分時，不一定已能處理第一個視窗。

首次檢查停駐行為時，先等工作台主視窗顯示在螢幕上，再分離面板。兩個視窗共用 30 秒的等候時限。

啟動測試閘道時須原樣使用登記的參數，包括路徑分隔符號。`NeverDGuiUnits` 會在主程序讀取已儲存的頁面時再次送出「探索完成」通知。單憑這則通知不應啟動分析複本。

若測試要求編輯時立即傳回目前頁面，第一次讀取前須先等到 `indexReady()`。索引建置完成時，先前讀取的頁面可能會失效。在資料夾選擇器中，等新路徑繪製完成後再按一下上層資料夾，並確認按鈕收到按下事件且已進入目標資料夾。

`ChatReplayWorkspace` 要等測試伺服器收到重試要求後再讀取 `retry.json`，並讓伺服器暫緩回應，直到模擬當機。在 Windows 上，過早開啟檔案讀取舊紀錄，可能使 CLI 無法將重試狀態從「已排程」更新為「已開始」。

`ChatReplayEnvelopes` 在測試伺服器送出部分回覆前記錄檔案中繼資料，等 `conversation.json` 變更後再開啟檔案。用同一份快照核對生成中的回覆與草稿（如有）。

離線聊天驗證須同時執行 `ChatDiagnostics`（主聊天與共用案例）及 `ChatSideDiagnostics`（側邊聊天）。兩組各涵蓋三種通訊協定，共 913 個不同案例。

<!-- i18n-section: interactive-byte-patches -->
## 互動式修補的職責

`NeverDBytePatchTests` 涵蓋位元組覆寫層、重定位拒絕、PC 相對組譯及 PE 簽章與總和檢查碼。`NeverDWorkerPatch` 涵蓋預覽、過期輸入、復原重做、批次還原、唯讀副本、重新開啟及獨占匯出。

`NeverDWorkerNativePatch` 使用真實 SDK 重複驗證。`NeverDWorkerSourceBytePatch` 在 Linux 上驗證原始碼證明、獨立預覽、堆疊框架符號與原生 C 函式替換。

`NeverDGuiPatchKeys` 透過 `QWindow` 快捷鍵分派驗證全部第二按鍵、載入中的選單、取消及編輯器輸入。`NeverDGuiNativePatchKeys` 驗證真實 SDK 位元組、Hex、浮動視窗、復原重做與還原；在 X11 下執行同一程式可涵蓋原生彈出選單路徑。

```sh
cmake --build build-gui --target neverd-gui-patch-tests
ctest --test-dir build-gui -R 'NeverDGui(Native)?PatchKeys$' --output-on-failure
NEVERD_PATCH_NATIVE_WORKER="$PWD/build-gui/bin/neverd-worker" \
  python3 tools/neverd-gui/tests/run_wayland_docking.py \
  build-gui/bin/neverd-gui-patch-tests
ctest --test-dir build-release/unittests/patch --output-on-failure
ctest --test-dir build-gui -R 'NeverDWorker(Patch|NativePatch|SourceBytePatch)$' --output-on-failure
PYTHONPATH=pluginsdk/python NEVERD_TEST_LIBNEVERD="$PWD/build-release/bin/libneverd.so" \
  NEVERD_TEST_CLI="$PWD/build-release/bin/neverd" \
  python3 -m unittest discover -s pluginsdk/python/tests -p test_byte_patch_integration.py -v
QT_QPA_PLATFORM=offscreen build-gui/bin/neverd-gui-unit-tests patchShortcutsDoNotTakeHexRaysKeys patchMenuUsesEngineChoicesAndFixedKeys cancelledPatchMenuDiscardsItsPendingKey
QT_QPA_PLATFORM=offscreen NEVERD_PATCH_NATIVE_WORKER="$PWD/build-gui/bin/neverd-worker" \
  build-gui/bin/neverd-gui-tests nativePatchValueAndLargePreview
```

`NeverDSourceCallABITests` 檢查 Windows ARM64 固定與變參載體、位寬、暫存器耗盡及堆疊偏移。`NeverDWorkerCallSiteTypes` 在 O0/O2 下將兩條 C 路徑與獨立被呼叫函式執行對照，涵蓋具名 float、暫存器及堆疊上的 double、整數與浮點傳回值；未提升的變參或不完整堆疊寫入會被拒絕，分析快照不變。這不是 Windows ARM64 原生執行驗證。

該 worker 迴歸另涵蓋十八個混合暫存器／堆疊參數、浮點回傳，以及堆疊參數僅寫入一半時的拒絕。

`SourceCallABI` 與 `CallRegisterConstant` 迴歸檢查過期暫存值、不透明效果、位元組範圍、呼叫位置歧義及精確預算邊界。worker 另經兩條 C 路徑執行呼叫者以減法計算變參向量計數的案例。

`LowScalarConstant.SelfDifference*` 將未知輸入的恢復與一至八位元組的具體位元組模式執行比對，並拒絕不同值、記憶體運算元及錯誤形狀。`ConstantBranch.SelfDifferenceRecoversTheActualInstructionBoundary` 涵蓋 ELF、COFF、Mach-O 下的 x86、x64、AArch64。worker 在 O0/O2 下透過 HighC 與 LLVMC 執行恢復的分支及自減得到的 System V 向量計數。

`X86CarryArithmeticFlags.SelfSubtract*` 和 `APXSelfSubtract*` 檢查結果位元、算術旗標及未修改的暫存器狀態。worker 純量分支測試將原生執行與 O0/O2 下的 HighC/LLVMC 比較，包含依賴自減和自身比較旗標的分支。

`BinaryRewriteRelocationTest` 在 NeverSight LLVM fork 中檢查 x64 PLT、i386 GOT、Mach-O GOTPCREL 與 AArch64 PAGE/PAGEOFF 的最終位元組。NeverD 整合建置直接編譯所記錄的 fork。這些 MC 檢查不代表原生例外執行已獲驗證。

`MedCachedCallTarget.HighIRCallsTheCapturedValueAfterTheSlotChanges` 涵蓋暫存器直接保存和私有堆疊保存。`I386CallContract.AStoreWiderThanASlotFillsEachSlotItCovers` 在 Linux x86 上以兩個不同的純量參數執行 HighC 和 LLVMC 的 O0/O2 結果，涵蓋記憶體和暫存器呼叫目標。Python ABI 清單與 GUI 來源字串檢查包含分析區段介面及提示。

`NeverDSelfCompareFlagTests` 執行並比對 x86、x64、ARM32 和 AArch64 的原始及重建函式。分別執行預設機器碼路線、`NEVERD_SEMANTIC_HIGHC=1` 和 `NEVERD_SEMANTIC_LLVMC=1`。矩陣涵蓋自身 CMP/SUB 的旗標、分支與條件值，以邏輯測試及移位運算元為對照，並執行既有的有號溢位迴歸。

自身比較矩陣也執行無參數的相等及減法溢位案例。這些案例不需要任何傳入暫存器值，兩條 C 路線都不能額外產生未知狀態陷阱。

HFA 匯入槽測試編譯嚴格的 C 原型，並對標頭宣告及本機宣告執行完整參數與傳回值驗證。兩條 C 路徑涵蓋 float、double 結構體、連續呼叫與 AArch64 執行。

## 選定函式宣告檢查

`Win64CallContract.AddressOnlySymbolsDoNotInventCallableTypes` 將位址輸出與整數、指標、浮點及 void 提供者拼接。`AddressOnlyCallbackConvertsToItsKnownParameterType` 執行具型別的回呼。`SelectedWordCalleesKeepTheirPointerDeclarations` / `PipelineOutcome.OmittedPointerDeclarationsStayInSourceModules` 比較分別選定及整單元輸出，以及冷、熱快取；x64/ARM64 PE、ELF、Mach-O 模型產生的 C 在主機上以 O0/O2 和 UBSan 編譯執行，不代表各平台的原生執行驗證。修改此邊界後執行呼叫契約、指標投影、原始碼 ABI 和被呼叫函式快取測試。

呼叫後記憶體測試涵蓋保留值、條件結果、未知狀態更新、呼叫前目標與無效輸入拒絕。修改此邊界時，請一併執行 `NeverDSymbolicCallEffectTests`、`NeverDSymbolicIntegerIntrinsicTests` 與 `NeverDSymMemoryKnowledgeTests`。

`NeverDSymbolicCallEffectTests` 也檢查提供者能取得兩個分支、先前呼叫效果、重複呼叫及合流後的完整路徑條件；矛盾效果會阻止後續操作及提供者呼叫。這是不依賴求解器的探索回歸，並非外部 API 契約驗證。

`MemoryAdditionReturnsItsSnapshotThroughBothRoutes` 與交換對照在 O0/O2 及 UBSan 下執行兩條 C 輸出路線，涵蓋四種 x64 寬度、未對齊位址、舊值及所有相鄰位元組。`LLVMCIntrinsicSemantics.NativeAddition*` / `NativeExchange*` 也執行原始 LLVM IR、保留未使用結果的寫入，並拒絕變更的組合語言契約。FS/GS 形式僅編譯，不存取宿主 TLS；執行需要 x64 宿主。這些檢查不認證並行競爭或硬體故障。

`X86LegacyAtomic.LockedArithmetic*` 檢查 x86/x64 純量寬度、獨立算術旗標、來源暫存器與進位保留、有號立即數、未對齊鄰接位元組、唯讀及截斷映射、FS/GS 位址與無鎖對照。不支援的帶鎖核心運算不能發布一般儲存。`InterpreterLLVMRefinement.RawAtomicsStopBeforeLLVMProof` 也檢查四種帶鎖算術的原始特化，並保留有序記憶體證明拒絕。

`X86LegacyAtomic.NeutralLogic*` 檢查各寬度與 FS/GS 下的恆等帶鎖邏輯，保留記憶體、已定義旗標和 DF，並拒絕無寫入權限、不完整存取、其他立即數及 HLE。`NeverDX86NeutralAtomicSourceTests` 在 x64 主機以 O0/O2 與 UBSan 執行 COFF/ELF/MachO 的兩條 C 路線，涵蓋高位輸入與八種位元組偏移。宣告型別變更還需執行 `NeverDHighControlFlowTests` 與 `NeverDHighCIntegerWidthTests`。

## 純量跳轉驗證

`NeverDConstantBranchTests` 涵蓋 x86/x64/ARM64 與 PE、ELF、Mach-O 的直接前驅、所有前驅一致的匯合及不可變讀取；未證明的備選、未定義輸入、呼叫破壞和獨立入口保留動態跳轉。`NeverDConstantBranchSourceTests` 在最佳化開啟/關閉時，編譯並執行 x64/ARM64 的兩條 C 路徑，涵蓋 O0/O2 與 UBSan。純整數函式本體使用主機標準標頭；這不等同原生 ARM64 或 Windows 驅動程式驗證。worker 的獨立 ELF x64 機器碼比對也檢查冷啟動導覽、參照及跳過的 E9 位元組。

先驗證目前基本區塊能獨立證明的目標，避免無關前驅耗盡其工作預算。長前驅回歸也驗證此邊界。

MedIR 的常數傳播與複製傳播共用 `canPropagateConstantToOperand`：計算所得的間接呼叫目標保留 SSA 值身分，不能因位元模式成為常數而被當作指標儲存位址；直接呼叫和一般參數繼續摺疊。`NeverDImageAnalysisBoundaryTests` 檢查 x86/x64/ARM32/ARM64 的轉換，`NeverDIndirectCallValueSourceTests` 在三種原生格式下執行 x64/ARM64 兩條 C 路徑；原映像檢視僅檢查語法及沒有憑空增加的記憶體讀取，不能脫離映像提供者執行。

`NeverDReadOnlyProtectionSourceTests` 將 PE、ELF、Mach-O 的 x64/ARM64 輸入指令產生為 HighC 和 LLVM C，並以主機 Clang 在 O0/O2 加 UBSan 下執行全域變數讀寫。涵蓋兩種管線最佳化模式及具誤導性的常數區段名稱。`NeverDReadOnlyBytesTests` 檢查映射權限、完整 RELRO 範圍與非法範圍；原生指標邊界套件以 relro 和 norelro 連結相同 ELF 範例。重建 C 的主機執行不等於原生 ARM64 或 Windows 核心驗證。

`RelroKeepsPartialPagesAndStaticStartupWritable` 檢查 x86、x64、ARM、ARM64 的頁面邊界與明確的載入器保證。原生指標測試執行獨立的 Linux x64 部分頁 RELRO 與無載入器靜態範例，驗證全域變數先寫後讀。`NeverDDataSymbolBindingTests` 檢查完整指標保護與兩條 C 路徑；這些檢查不代表原生 ARM 頁面配置認證。

`NeverDLowScalarConstantTests` 與 `NeverDIndirectCallValueSourceTests` 涵蓋跨區塊呼叫及拒絕邊界，並執行兩條 C 路線。`NeverDLLVMCSourcePointerTests` 以 O0/O2 及 UBSan 檢查物件指標、回呼、別名及外部宣告。原生指標套件編譯公開 MinGW 範例並拒絕 MSVCRT/UCRT 配置不符；不代表原生核心或 ARM64 執行驗證。

`X86RepState.ImageCopiesRetainEveryAccessedByte` 在 x64 COFF、ELF 和 Mach-O 下執行雙向映像複製，以及填入後複製。兩條 C 路線均以 O0/O2 加 UBSan 編譯執行，獨立計算的結果檢查每個複製位元組；非 x64 主機明確略過執行檢查。

`NeverDFiniteScalarBranchTests` 涵蓋 x86/x64/AArch64 與 COFF/ELF/Mach-O 的無表算術分派、稀疏遮罩、模運算、部分寫入、呼叫破壞、暫存量生命期、預算、外部入口及新增邊。`NeverDFiniteScalarBranchSourceTests` 在最佳化開關、O0/O2、UBSan 下執行兩條 C 路徑的所有案例，並驗證同時儲存程式碼指標的獨立身分及略過 SSA 的拒絕行為。

`NeverDCalleeSourceCLI` 透過正式 CLI 檢查獨立編碼的 x64 PE/ELF 呼叫鏈：位址與名稱選取、遞移呼叫定義、排除無關函式、普通單函式輸出、剛好達到與超過深度上限、循環以及根函式與被呼叫函式的拒絕。呼叫閉包失敗時保留既有輸出。完整三函式 C 單元在 O0/O2 編譯執行並傳回獨立預期值；遞迴案例只做檢查。 它也涵蓋沒有展開中繼資料或符號、以 NOP 填充分隔的直接被呼叫葉函式，以及完成函式探索後依數值位址選取該葉函式。

重複映像存取回歸亦涵蓋同一資料擁有者內的無關函式指標重定位、映像內目標、位元類似位址的整數填充值、來源暫存器完成位移，以及透過更新後的來源與目標暫存器再次讀取。`ConstantAddressFactsExcludeUnprovedAndNonAddressResults` 檢查 x86/x64 邊界：動態輸入、分段或縮減位址寬度、異常介面與非位址輸出不能取得完成事實。`ZeroCountAndOffsetFormsKeepTheirNumericInputs` 檢查輸入保持，僅自然寬度的零次數案例在主機執行。完整範圍測試拒絕截斷映射與溢出次數。本機 LLVM 缺少原生 intrinsic 時，相應測試明確跳過。

## 返回槽上的中性原子操作

`NeverDMedPrologueSavesTests` 涵蓋槽寬度、偏移、活躍值、旗標/PHI 讀取及修改後的證據失效。`NeverDPipelineOutcomeTests` 檢查機器與修補請求不會取得此投影。`NeverDX86NeutralAtomicSourceTests` 以獨立撰寫的原始指令對照 COFF/ELF/MachO 的兩條 C 路線，包含調整後的堆疊指標，並以 O0/O2 和 UBSan 執行。執行對照需要 Linux x64；i386 證明測試不代表原生 i386 執行涵蓋。


## 標準監督態讀取稽核

`InterpreterSpecialization.SupervisorRead*` 使用實際嚴格提升，並拒絕降級為 `Missing` 的稽核。`BinaryLowIRRefinement.SupervisorReadCompletesOnlyRawRecovery` 檢查原始位元組復原邊界，同時繼續拒絕原生證明和原始碼包裝。

## OR/XOR 運算式的常數覆蓋

`SymExprMask.ConstantCover*` 窮舉四位元遮罩與輸入，檢查 8–257 位元字、有效高位、深層共用來源及遮罩字數和項數預算拒絕。`FrameOffsets.ConstantCoveredBitsExposeOffsetsWithoutSolverQueries` 驗證零求解查詢下的固定位移，並拒絕依賴輸入的相鄰案例。執行 `NeverDSymbolicTests` 與 `NeverDInterpreterSpecializationTests`。

## 遞增指標存取的映像儲存

`CImageObjects.AdvancingCursorsKeepTheWholeMutableImageObject` 以 O0/O2 與 ASan/UBSan 執行 COFF/ELF/Mach-O 的正反向遍歷、中間複製、同寬轉換、讀寫及純寫路徑。`CursorStorageNeedsAnAddressPreservingMemoryPath` 拒絕純量常數、載入的指標、窄化及沒有記憶體消費者的算術；`DirectBoundedTablesKeepTheirExtent` 保留有界直接索引路徑。建置 `NeverDLiftTests` 後執行 `ctest --test-dir build-release -R '^CImageObjects[.]' --output-on-failure --parallel 4`。

`CImageObjects.EscapingUnsizedAddressesKeepTheirImageStorage` 以 O0/O2 與 ASan/UBSan 執行 COFF/ELF/Mach-O 中呼叫端透過具名、未具名及內部位址讀取資料的路徑。即使區域內沒有讀取操作且符號沒有大小，也必須保留全部原始位元組、位址別名及下一符號邊界；已知大小的純量維持原型別。

`CImageObjects.SharedAddressUsesKeepStorageInEitherFunctionOrder` 在兩種函式順序下執行同一位址節點的區域單位元組讀取和回傳用途，並使用相同的格式、命名、最佳化與 sanitizer 矩陣。

`CImageObjects.EscapingUnsizedStorageBeyondTheEmbedLimitIsRefused` 檢查超出共用嵌入上限的未定大小逸出物件，涵蓋 COFF、ELF、Mach-O、具名與未具名物件、listing 名稱及 ELF 重定位接納路徑；拒絕時輸出保持為空。

LLVM C 的合成堆疊槽保留完整的 128 位元整數寫入，再由執行期選擇讀取任一 64 位元半部。`LLVMCValues.WideFrameStoreRetainsBothRuntimeSelectedWords` 在 O0/O2、ASan/UBSan 及文件規定的 `-fno-strict-aliasing` 契約下涵蓋加法與基於對齊的 OR 定址。執行 `NeverDLLVMCValueTests`；相關框架、向量及顯示記錄測試涵蓋周邊儲存路徑。

`MedLLVMDirectData.OriginalImageCursorsIgnoreUnrelatedPointerRelocations` 對 x64/AArch64 與 COFF/ELF/Mach-O 的可變游標迴圈執行 LLVM C 的 O0/O2 + ASan/UBSan 檢查。在明確的原始映像原始碼模式下，已確認的位址即使鄰近無關指標重定位，也使用共用的執行期映像。數值相同的一般整數保持純量；獨立指標映像保留既有驗證。執行 `NeverDMedLLVMDirectDataTests` 及指標重定位邊界測試。

<!-- i18n-section: mutable-alignment-guards -->

`MedMutableSource.AlignmentChecks*` 在兩條 C 路徑的 O0/O2 下執行對齊輸入與未啟用條件，要求啟用條件下的未對齊輸入觸發陷阱，並拒絕錯誤的寬度、對齊值、輸出和位址空間。

`InterpreterMachineRegionSourceTest.ArchitecturalChoiceSource*` 在 ASan/UBSan 下執行兩條 C 路線的 O0/O2 輸出。壓縮回歸比較分支兩側失敗及迴圈後續訪問後的完整狀態、記憶體與記錄。48 條連續指令檢查早期、中間及末尾記錄的成功、耗盡與不匹配。獨立的 3300 條指令案例超過舊封裝的區塊容量，只檢查兩條 C 匯出，不編譯產生的原始碼。執行 `NeverDInterpreterMachineStateTests`；這些自有測試資料不構成任意原生函式的認證。

`MedMutableSource.SharedRejectionChainsPreserveEveryCommittedPrefix` 檢查包含 2048 級條件分支和兩個共用失敗出口的鏈，同時涵蓋正向與反轉的區塊排列。兩個 C 後端均在 O0/O2 與 UBSan 下執行，比對前段、中段、末段失敗和成功路徑的回傳值及已提交客體記憶體前綴。

`NeverDX86UndefinedEffectsTests` 的 `X86ArithmeticUndefinedAudit` 檢查傳統暫存器 PADDB/W/D/Q、PSUBB/W/D/Q 的精確編碼、各通道獨立回繞、旗標保持和完整 512 位元暫存器組。標準 x64 立即數 IMUL 綁定符號延伸的 imm8/imm32 與四個獨立未定義旗標。記憶體、MMX/VEX 及位元組與解碼詳情不一致的形式仍需各自的准入證明。`ArchitecturalChoiceSourcePackedArithmeticAndImmediateProducts` 在 O0/O2、ASan/UBSan 下執行兩條 C 路徑，檢查記錄耗盡或不符時整條指令尚未提交目標與游標。

`X86PackedSelectionAudit` 檢查規範暫存器形式的 PSHUFD、PCMPEQD、PAND、PACKSSDW/PACKSSWB、PUNPCKLQDQ 和 MOVMSKPD，涵蓋全部 256 種重排控制字、有號飽和邊界、部分相等、暫存器別名、完整向量暫存器組與旗標保持。傳統記憶體 PAND 在讀取或修改目的暫存器前保留 [Intel 規定的對齊要求](https://cdrdv2-public.intel.com/671436/253665-sdm-vol-1.pdf)；`X86LegacyAlignedMove.PackedAnd*` 檢查位址回繞、明確 FS/GS 基址、不可用記憶體及失敗時狀態不變。取值來源樣例以 ASan/UBSan、O0/O2 執行兩條 C 路線並保留動態對齊檢查。這些檢查不認證不透明處理器狀態。

`InterpreterMachineRegionSourceTest.SegmentedChoiceSource*` 在 O0/O2 下經兩種 C 路線執行明確 FS/GS 基址測試，並啟用 ASan/UBSan。獨立位元組預期比較完整狀態、重疊記憶體與返回位址單元、回繞位址、查詢及選擇記錄預留與不變的記錄帶。拒絕測試涵蓋認證、V1、操作預算及不支援的架構狀態。執行 `NeverDInterpreterMachineStateTests` 與原始環境、固定映像及延續原始碼測試；這些自有程式不證明原生核心執行等價。

`X86NativeStateAudit.CR4*` 檢查 48 種已准入的 CR4 傳送編碼與 34 組位元組和解碼詳情不符的輸入。測試要求記錄六個任意算術旗標、保留原有原生內在操作，且不授予不透明狀態保持證書。`CR4FlagCoverageDoesNotAuthorizeMachineRegionExecution` 驗證缺少控制狀態契約時仍拒絕原始碼恢復。這些測試只解碼並提升自有指令位元組，不執行特權指令。

`PageGlobal*` 檢查涵蓋未知高位、兩個分支、讀寫關係、63 個禁止變更的控制位、其他狀態保持、錯誤運算元、預算與環境身分。執行 `NeverDInterpreterSpecializationTests`、`NeverDInterpreterMachineStateTests`、`NeverDLowIRRefinementTests` 和 `NeverDInterpreterLLVMRefinementTests`；這些值模型測試不執行硬體特權指令。

`NeverDInterpreterMachineStateTests` 的 `KernelPageGlobalSource*` 以 HighC、LLVMC、O0/O2 及 ASan/UBSan 檢查完整狀態、返回堆疊、CR4 關係、所有不足或不符的指令記錄，以及核心 POPFQ/CLI/STI 旗標。另檢查執行域、舊配置和預算拒絕；僅執行產生的純量 C。

`AtomicSourceRequiresAnUnmodifiedSupportedReceipt` 拒絕缺少或修改的原子憑據及不支援的 CMPXCHG。`ScalarAtomicsRetainTransactionsAndPhysicalState` 以獨立的完整狀態、旗標及位元組預期驗證 1/2/4/8 位元組 XCHG、LOCK XADD、未對齊記憶體與返回字別名。兩條 C 路徑在使用者及核心狀態設定下執行 O0/O2、ASan/UBSan。執行 `NeverDInterpreterMachineStateTests` 及原始環境、特化、續接原始碼與原始碼後端測試；這些完成測試不認證並行競爭或故障行為。

`InterpreterSpecialization.AlignmentProducersPrecedeWideGuardContexts` / `RuntimeValidityStillRefinesAnEnclosingGuard`: 對齊回歸使用獨立算術預期，涵蓋兩條對齊路徑、所有低位餘數、寬計數、閾值兩側及無號回繞；同時檢查拒絕未對齊迴圈、產生者細化停滯後仍可細化外層分支，以及操作與查詢預算恰好足夠或少一次的情況。這些檢查不證明一般原始碼 ABI 還原或原生故障行為。

ReadPrefetch 回歸檢查原始位元組與運算元中繼資料、獨立的未定義輸出和不透明狀態憑據、畸形純量契約及被修改的原始憑據。兩條 C 路徑保留四種提示及重複出現，並在 O0/O2 和消毒器下比較獨立的完整狀態與記憶體預期，涵蓋未映射位址、32 位元位址回繞和實體返回。不比較快取位置或時序。

StreamingStore 回歸檢查指令位元組、運算元中繼資料、對齊、完整可寫範圍、畸形契約與修改過的憑據。獨立預期比較完整狀態與記憶體，包括覆寫實體返回位址的儲存。兩條 C 路徑均在使用者與核心狀態設定下，以 O0/O2 和消毒器執行。這些檢查不認證原生核心、並行或故障執行。

`InterpreterSpecialization.RepeatedCounts*`; `InterpreterMachineRegionSourceTest.FiniteRepeatedCountsPreserveFullState`; `InterpreterMachineRegionSourceTest.FiniteCopyAndPaddingPreserveLoopState`.
這些測試檢查完整分派、不同前驅值域、前綴寫入、停用自動探索、不完整值域及精確/少一預算。兩種 C 輸出在 O0/O2 下透過 ASan/UBSan 執行。獨立完整狀態與逐位元組預期涵蓋截斷計數、雙向存取、重疊、零計數無效指標、提前終止和迴圈補零；不構成一般 ABI 恢復證明。

## 後續套件補充

`AnUnobservedSpillCanForwardTheReturnedAddress` 在 x86、x64、ARM 和 AArch64 上，把兩條路徑選出的指標經第二個堆疊槽複製，並檢查觀察者、重疊讀取、呼叫、PHI 輸入和內部位址逸出。

`RegistrationRealignedLayout.EH3OwnsItsRecordAfterASeparateCleanup` 與 `RegistrationRealignedLayout.EH3MayPrecedeEveryKnownFunction` 檢查 PE32 EH3 安裝過程。

`ExceptionCFGEdge.AGuardedFaultKeepsTheFrameBeforeItsReturn` 檢查載入、儲存或除法在返回序列復原 RBX 之前到達其 pad。用 Clang 和 GCC 執行 `ItaniumSourceEH.APadSeesNoRegisterAWayOutRestored*`。

`SEHSourceRuns.OutOfLineFiltersReadOnlyTheirInstallersFrame` 為 Win32 建置 `seh_filter_entry.c`。

呼叫端預設字檢查涵蓋已繫結參數、恆等複製、未繫結暫存器，以及與數值用途並存的重定位返回。

`commandPaletteUsesListSelection`、`findInViewUnfoldsHiddenMatchesAndHonorsOptions` 和 `calculatorKeepsTheExpressionAndCopiesOneValue` 涵蓋桌面命令面板、檢視內尋找和計算機。`general` 外觀列加寬操作碼位元組欄，且不改變清單本身。

`quickStartKeepsReturnDistinctFromHover`、`copyLogSelectionKeepsTheDraft` 和 `columnFeedbackFollowsOnlyClickableHeadings` 覆蓋快速開始的 Enter 預設項、輸出日誌複製與可排序欄標題。`pseudocodeToolbarFollowsLanguage`、`foldedPageFollowsLanguage`、`jumpDialogFollowsLanguage` 和 `codeModesFollowDockWidth` 覆蓋切換語言後的 F5 工具列、摺疊摘要、跳轉視窗，以及窗格變窄時的按鈕排布。

`NeverDReturnContractTests` 檢查 Win32 過濾安裝過程返回的一對 32 位元字，並區分處理常式與排程器出口。`MedFrameRegions.OutgoingWordsBelowARealignment` 檢查重新對齊之後仍保留讀取、逃逸位址或空洞對應的儲存，且不發布精確框架配置。

`titleBarControlsTheWindow`、`toolbarCommandsKeepTheirVisualHierarchy`、`dockTabTitleFollowsPaneFocus`、`crowdedDockTitles`、`navigationHoverPreviewsWithoutMovingTheCursor` 和 `statusBarKeepsTheFileWithTemporaryMessages` 覆蓋標題列、工具列層次、窗格焦點、擁擠分頁、導覽帶預覽和狀態列檔案摘要。

對直接 CRT throw 或 rethrow，巢狀搜尋測試還會在 SSA 之前提供兩字匯入宣告。它們要求無論是否帶有該宣告都保留兩個 try 區域。字、寬度、堆疊位置、繫結或呼叫身分一旦改變，就必須使已宣告的呼叫契約失效。

`SEHSourceRuns.AFilterReturnsOneWordAndItsParentReturnsTwo` 為 Win32 在三個最佳化層級建置同樣的雙過濾器用例。它檢查正常返回，以及故障時八位元組值的兩種選擇。內層過濾器寫入第 5 位元組並在 EAX 返回零。外層過濾器觀察新的高字，父函式必須在 EDX 返回該高字，同時在 EAX 保留未改的低字。每條 C 路徑都檢查兩個映像基底。`X86SEHDisplay.OnlyPrivateRealignedLocalsMoveIntoTheDisplayFrame` 分別檢查進入點座標和執行階段座標。它每次改變一次存取、重載或呼叫，並確認失敗的證明會保留原來的對齊配置。它還覆蓋對過濾器所儲存暫存器的部分存取，以及對其堆疊槽的完整取代。過濾器可以把一個區域變數傳給帶或不帶框架指標的葉函式。檢查位址以及葉函式觸及的位元組。返回或儲存的指標、缺失的字、傳入暫存器、帶索引的存取，或到達已儲存父函式的位元組，都必須保留原來的布局。

`SEHSourceRuns.AFilterCanBorrowBytesInAnAlignedParent` 透過過濾器傳遞一個八位元組的 Win32 區域變數。另一條路徑先把它交給受保護函式本體內的葉函式。過濾器根據該葉函式寫出的位元組算出新位元組，處理常式再改寫第三個位元組。還有一個過濾器接收兩個位址，並把一個區域變數中改過的位元組複製到另一個區域變數。受保護函式本體中的一次呼叫會在可能故障的操作之前複製同一位元組。這兩種情況下，葉函式都會把該位元組記錄到可寫映像儲存。在三個最佳化層級的正常返回和故障之後比較整個結果以及記錄的位元組。另一用例在每條路徑上重新載入區域指標以儲存一個位元組，並在匯合處讀取一個字。`X86SEHDisplay.APrivatePointerCanSurviveTheProtectedCall` 檢查指標及其目標的記錄位移。部分覆寫、過濾器寫入該指標、啟用之後的改動，或呼叫或處理常式之後對該位址的使用，都會阻止這次轉換。`X86SEHDisplay.ALeafMayRecordTheByteButNotItsAddress` 檢查兩種絕對儲存編碼。含糊或不完整的目標、唯讀儲存、匯入槽、間接儲存，或仍存活的父指標部分，都會阻止這次框架改寫。`X86SEHDisplay.AProtectedCallKeepsTheOrderOfBorrowedWords` 與 `X86SEHDisplay.AFilterKeepsTheOrderOfBorrowedWords` 檢查 push、預留槽、反向指標和別名。空隙、部分寫入、越界存取、不相符的清理或傳出參數重載都會阻止這次框架改寫。

對選擇和 PHI，都把呼叫端指標複製兩次，並要求執行階段臂使用參數本身。在複製前截斷再零擴充必須使該證明失敗。

還要透過參數載入指標，並在選擇前覆寫其槽。檢查返回使用唯一的那次載入，而窄讀取仍使證明失敗。在 PE 夾具中，一次呼叫替換已儲存的指標，並在舊指標與唯讀陣列元素之間選擇。兩次呼叫之後，改動舊物件和新物件。核對兩個身分、它們不同的值、陣列元素和呼叫次數。

對任一邊上的位元組更新，可變參數合併測試要求在呼叫處對該已初始化字只讀取一次。缺失或被取代的初始儲存、未指定的位元組、跨越兩個字的寫入，或之後的區域使用，都會阻止這次讀取。PE 執行在兩條路徑上檢查該參數被改動的位元組和未改動的位元組。

`UnreadPushes.Win32AllocationCanCrossAProvenLeaf` 檢查由序言 push 預留的區域變數。在直接葉呼叫之後替換每一個位元組。對缺失、間接或巢狀的被呼叫端、已釋放的字、更早的讀取、部分替換、逃逸或例外邊，保留這次 push。已對應的絕對位址可以佔四個或八個位元組。截斷位址、越界位址和數值巧合都不能建立獨立儲存。

再透過可寫映像槽重複這次交換。靜態陣列、已儲存的指標和呼叫結果分別到達不同的邊。在槽被改寫之後，核對每一個的身分和值。直接 IR 檢查要求選擇和 PHI 都只保留一次載入。它們還覆蓋非零初始值和恰好從槽前開始的重定位。這兩種情況都不能建立由程式填入的單元。

排程器測試還從較小的呼叫端堆疊重疊兩次同步請求，並檢查每次呼叫都保持自己的執行緒、區域值和例外傳遞。

`releaseNotesFitWrappedText` 比較單段換行說明和更長說明，只有後者應捲動。`loadFileKeepsItsChoicesAndFeedbackTogether` 檢查格式清單、錯誤相對欄位的位置，以及在標頭資訊和原始位元組之間往返而不遺失草稿。`loadListKeepsFiveCompleteRows` 在中間列放入更高字型，檢查第五列並用鍵盤到達下一列。`loadGroupsFitTranslatedOptions` 檢查加大後的標題和核取方塊。`commandPickerUsesOneSurface` 檢查命令選擇器只使用一塊表面。`findRangeFollowsLanguageWithoutStepping` 到達搜尋邊界後切換語言，且不改變選取、不丟掉提示。

返回的選擇或 PHI 可以經過兩次全寬複製。檢查窄擷取後再零延伸仍保持數值。用位址和未定義行為檢查器在 `-O0` 與 `-O2` 編譯 ELF 投影。把舊位址本身作為執行階段字傳入。該臂保留原來的位元，靜態臂從重建物件讀取同一位元組。

`FastLibraryRecords` 檢查同一映像的讀取者借用未修改的槽宣告、保持編輯私有，並把缺失槽記為依賴。它還把並行的首次讀取與獨立的本機呼叫比較。

`ALeafCallbackCanFollowTheFrameThatPassesIt` 檢查 Win64 把暫存器複製進呼叫，並覆蓋被截斷的呼叫、部分展開範圍、處理常式、被覆寫的暫存器和框架內跳轉。`SEHSourceRuns.ACallbackCanReplaceThePointerInItsCallersFrame` 在 Win32 和 Win64 上透過獨立翻譯單元傳遞槽和替換值。所指物件可以重疊。比較舊指標、返回指標和重新載入的槽，再檢查兩個物件的全部位元組。`Win64CallContract.ForwardedStackWordsKeepTheArgumentsBeforeThem` 檢查轉送的堆疊後綴，並拒絕被覆寫的來源、被改動的第一個暫存器、空隙或不完整的還原。

`SEHSourceRuns.AWin64FilterSeesTheSlotAtTheFaultingLoad` 在受保護呼叫內檢查同一次傳遞。載入可以在回呼寫入任何內容之前故障，也可以在回呼改寫一個位元組並取代該槽之後故障。過濾器記錄它所讀到的內容並改寫另一個位元組。處理常式經同一槽寫入。在恢復之後和正常返回之後，檢查兩個完整字以及指標身分。

`SEHSourceRuns.AFilterReadsTheSlotTheCallbackReplaced` 在 Win32 和 Win64 上向呼叫端借用這兩個字。正常返回和兩個故障點都會到達單獨的報告函式。最佳化後的 Win64 建置透過 R8 傳遞狀態。該測試在兩種 C 路徑的三個最佳化層級上比較狀態、選中的字以及每一個位元組。

`UnreadPushes.Win32ASelectorMayReturnEitherImageWord` 把被壓入的字與計數參數、葉呼叫以及經任一返回位址的讀取分開。未知布局、移位的槽、重疊的參數、不完整的物件，以及不同的暫存器或延伸，都必須保留原來的儲存。

把 `requested` 中的條件呼叫與 `after_request` 中的無條件呼叫比較。兩者都在返回指標和唯讀預設值之間選擇。檢查兩條路徑上的呼叫次數，改動被呼叫端的字，再比較每個指標及其現在讀到的值。`MedLLVMDirectData.AReturnedChoiceKeepsEachAddressInItsImage` 在選擇或 PHI 上檢查同一 SSA 呼叫結果。返回與原位址相等的整數，保持單次呼叫，並區分截斷結果與完整指標。

`Win64CallContract.AFormatReadsTheArgumentsTheCallerForwards` 檢查把進入暫存器原樣交給 Windows CRT 的包裝函式。它核對入口讀取、格式暫存器、四位元組 `long`、星號轉換的寬度參數和第一個堆疊槽。外來 DLL、可寫或不完整的位元組、重疊的修補、被改寫的終止符以及不支援的轉換，都必須讓這次呼叫保持未繫結。`SEHSourceRuns.OnlyOnePrintfPathPassesAStackWord` 執行一個 Win64 包裝：較長格式讀取第五個參數，較短路徑收到空指標並且必須跳過這次載入。輸出和兩個格式的返回計數必須在三個最佳化層級上與原程式一致。`SysVCallContract.EachPathToASharedCallPassesWhatItsFormatNames` 檢查 LLVM C 看到兩份參數清單，而機器提升保留單次呼叫。

`HighControlFlowSemantics.StoreEntryMayBypassThePrecedingLoad` 保留跳轉可以不經過前一次載入就到達的儲存，普通目標和記憶體目標都檢查。被取走的邊儲存區域變數的較早值；只有落下路徑寫回它讀到的位元組。`HighControlFlowSemantics.EqualAddressCallsStillExecuteTwice` 在位址求值仍會呼叫函式時保留兩次求值。`HighControlFlowSemantics.UninterruptedStoreBackKeepsOnlyTheRead` 去掉對已載入字的一連串不間斷寫回，並保留那次讀取。`HighControlFlowSemantics.StoreEntryCanAlsoBeAnExceptionHandler` 保留例外處理常式可以不經過前一次載入就進入的儲存。`HighControlFlowSemantics.NarrowViewDoesNotRestoreTheLoadedWord` 保留不能還原已載入字的窄儲存。`HighControlFlowDAG.StoreBackBoundsSharedAddressComparison` 在共享位址比較超出存取上限時保留該儲存。`FastDecompile.StraightPreviewChargesTheSummaryAndTheListing` 檢查直線 x64 預覽在求值錯過的函式本體之前，同時計入摘要和清單。`HighCStoreForwarding.LivenessVisitsUsesOnlyForLiveCandidates` 檢查活躍性只為仍存活的候選存取使用點。`HighCStoreForwarding.CleanupReturnDoesNotKeepNestedCallResult` 讓清理返回獨立於普通巢狀呼叫結果。`HighCStoreForwarding.SharedLandingPadInputsHaveOneDeclarationEach` 為每個共享 landing pad 輸入保留一份宣告。`AArch64SVEVector.SharedConsumerVisitsItsInputsOnceButChecksEveryUse` 檢查共享向量使用方只存取一次輸入，並仍拒絕同一值的不受支援使用。`HighControlFlowSemantics.PlainAssignmentsInACatchStillNeedLiveness` 僅在後續讀取仍使用該值時保留 catch 內的區域賦值。`CSourceDefinitions.LLVMSourceNamesKeepCollidingSymbolsAndSkipHelpers` 保留衝突的 LLVM 原始碼名並跳過輔助拼寫。`CSourceDefinitions.LLVMCalleeDeclarationsFollowOnlyAddressPreservingUses` 收集被呼叫函式宣告時只跟隨保持位址的使用。macOS 獨立 CLI 封存嵌入 CPython，並省略 Tcl/Tk、tkinter 和 idle。CLI 不使用它們，python.org 的 Tcl 框架也無法做臨時簽署，因為它帶有未簽署的輔助指令稿。

`MIPSSourceReturnTargets.PublishedResultNeeds*` 還會接受拆開的資料返回和匯合的 PHI；葉函式中的儲存、框架載入、保存暫存器載入、呼叫端更早的儲存以及被修補的目標仍會拒絕。`FastDecompile.IndependentWalkStopsAtCachedTransfers` 讓多次遍歷共享一張 x64 提升表，獨立讀取仍在快取的呼叫或分支處停止，並在本地計入指令預算。`FastDecompile.PreparedPagesKeepTargetsAndArgumentsLocalToTheWalk` 比較同一函式本體的重複本地、預覽和獨立讀取與一次新的遍歷。`FastPrototype.AStatedStubDoesNotChangeItsImportSlot` 只把為匯入樁宣告的原型用於對該樁的直接呼叫。`HighExprUseCounts.ASharedReadCountsItsUnsharedChainTwice` 把共享的非共享鏈計兩次，並且只在共享節點記錄存取。`HighExprUseCounts.CountsKeepFullWidthIdsAndParameterVersions` 保留每個被計變數的全寬識別和參數版本。`GoStackResults.ARefusedResultLayoutReplacesTheEarlierVerification` 在初次校驗之後拒絕 Go 結果布局，稽核記錄 `MedIRFailed`，保留 LowIR，並清除 MedIR 校驗。`HighSourceExpressions.CommonTerminalTail*`、`HighSourceExpressions.GuardedAddress*` 和 `HighSourceExpressions.GuardAndCallShareTheComputedTarget` 涵蓋公共終結延續、帶守衛的位址基底和共享間接呼叫目標。`SymConditionalControls.LiteralXorEqualityUsesTheDecodedConstant` 與 `SymMBAObservedWindow.FinishesFlagWindowsExposedByArithmeticMeasurement` 涵蓋字面 XOR 相等和可觀察旗標窗口。

`HighControlFlowSemantics.IndirectNoReturnEndsOnlyItsOwnPath` 檢查間接呼叫在 Call、Assign 和 ExprStmt 上的 noreturn 證據：只有證明不返回的那一側在實參之後寫出 `__builtin_unreachable()`，另一側仍可返回。`MIPSSourceReturnTargets.DirectCallsCheckOnlyObservedIntegerSlots` 涵蓋 n32/n64、兩種位元組序和兩種投影上的巢狀未讀與環：包裝函式把參數轉給一個已知目標時，只有該目標及其後路徑都不讀該暫存器才可忽略；轉發、稍後讀取、間接呼叫、修補和遞迴依賴仍拒絕。`MIPSScalarCalls.IndirectTailPreservesTheCapturedTargetAndLink` 在 o32、n32 和 n64 的兩種位元組序上檢查帶延遲槽的條件 `jr $t9` 回呼。`FastDecompile.LocalBranchesKeepThePreviewInstructionLimit` 檢查閉合分支仍按預覽指令上限計費，清單與一次新的讀取一致。`X64FunctionAddresses.TheCalleeCallsThroughTheOutgoingStackWord` 檢查跨返回 PC、保存暫存器和堆疊配置的第五、第六個參數。`X64FunctionAddresses.AGuardedCallKeepsThePointerLoadedFromTheStack` 追蹤經空指標檢查的完整暫存器副本。`SEHSourceRuns.TheFifthArgumentCanBeANullCallback` 先把空指標、再把葉回呼經同一 Win64 接收端送出。`SEHSourceRuns.TwoCallbacksShareASlotAcrossAFault` 用第五個參數中的不同回呼兩次呼叫同一包裝。`X86SEHDisplay.AFilterCanTestTheIdentityOfAPrivatePointer` 檢查私有指標比較。`SEHSourceRuns.AFilterCanInspectAndUpdateTheSelectedWord` 檢查過濾函式檢查並更新選中的字。`X86SEHDisplay.AFilterCanWriteThroughThePointerItCompared` 檢查經比較指標的寫入。

`FastDecompile.AReturningCallKeepsThePreviewInstructionLimit` 檢查帶直接返回呼叫的預覽仍按指令上限計費，清單與一次新的預覽一致。`X86SEHDisplay.TheParentCanTestWhichPointerTheCallInstalled` 檢查受保護呼叫之後的直接比較。`X86SEHDisplay.AParentComparisonCanReadTheWordInMemory` 涵蓋記憶體比較的兩種運算元順序以及寫入 ECX 的減法。`X86SEHDisplay.AParentCanReadAScalarFromImageStorage` 涵蓋兩種絕對編碼、唯讀資料和到達最後一位元組的存取。`MIPSAccessChecks.WordLogicRequiresBothFullWidthOperands` 要求按位元字邏輯的兩個運算元都是全寬字。`MIPSAccessChecks.WordLogicDoesNotCarryAddressAlignment` 檢查字邏輯結果不攜帶位址對齊。`MIPSAccessChecks.AnUnversionedRegisterCanReadAFreshUnknown` 檢查未版本化暫存器不能攜帶字證明。`MIPSWordChecks.LLVMSourceReusesOnlyProvedOperands` 檢查 LLVM 原始碼只複用已證明的運算元。`MIPSAccessChecks.AWordCheckOnSPDoesNotReadTheSaveAtSP` 檢查 n32 上對 SP 的字檢查不會把 `0(sp)` 的保存當作已讀。`MedParameterEntry.OnlyAnIntactSpillCarriesAPointerRole` 檢查只有完整溢出才能攜帶指標角色。`MedParameterEntry.AConstantFallthroughStillProvesALocalLeaf` 檢查常數落下仍能證明局部葉函式。`HighCIntegerWidths.ArmBarriersDoNotRequireNeon` 檢查 ARM 屏障不要求 NEON。`HighCIntegerWidths.DiscardedX87ConstantStillStoresTenBytes` 檢查丟棄的 x87 常數仍保存十個位元組。`HighCIntegerWidths.A32BitTargetInitializesASigned128BitObject` 和 `HighCIntegerWidths.A64BitTargetInitializesASigned128BitObject` 檢查有號 128 位元初始化。`HighCSourceCalls.LocalSymbolDoesNotInheritALongerVariadicPrefix` 檢查局部符號不繼承更長的可變參數前綴。`TypeRender.HeaderChecksDoNotDependOnGlibcPaddingNames` 檢查標頭核對不依賴 glibc 填充名。`HighCObservedReads.StackCheckKeepsTheReloadAndFailureEdge` 檢查直接 ELF 堆疊檢查保留重載和失敗邊。`CImageObjects.AReadOnlyWordABackingHoldsReadsAsItsValue` 檢查唯讀後備中的重定位字按載入值讀取。`MedLLVMDirectData.ARelocatedPointerAlreadyAddressesTheWritableTable` 檢查重定位指標已經指向可寫表。

`tabCloseFollowsThePointer` 與 `tabCloseIconKeepsItsSizeAndInset` 檢查懸停、按下和放開時關閉按鈕的叉號。`pdbPromptAlignsBothLocations` 與 `pdbPromptFitsThePolishedPathLines` 檢查長路徑對齊和更大閱讀字型。`localTypeFilterKeepsFocusWhileBrowsing` 涵蓋相符、未相符和完整清單，包括只依來源篩選。`typePickerWaitsForTheCurrentSearchAndRestoresThePreview` 與 `typeLibraryPickerKeepsTheVisibleChoice` 檢查對話方塊已開啟時切換配色。`queryCommandsFitThePane` 在選取文字時縮放，並檢查只有空窗格會提示。語意往返要求執行到達指定返回位址；逾時或停在別處會先被拒絕。對呼叫端可見 RAM，物件、HighC 和 LLVM-C 路線比較最終位元組，而不是儲存次數或寬度。`X86SEHDisplay.AReplacementMayKeepTheOriginalTarget` 檢查條件傳送和公共溢出，以及兩種前驅順序。`X86SEHDisplay.AProtectedCallKeepsThePositionOfImmediateWords` 把整數放在位址之前或之間。`X86SEHDisplay.ADirectArgumentIsPrivateEvenBeforeTheLeafReturns` 檢查直接傳遞、沒有已保存指標的位址。`MIPSCallTarget.N32ReadsTheCallbackThroughABoundObjectAddress` 檢查經繫結物件位址載入的 n32 回呼。`MIPSCallTarget.N32ZeroShiftKeepsTheRuntimeCallee` 檢查零移位仍保留執行階段 n32 被呼叫函式。`HighControlFlowSemantics.RejectingCallsGuardTheSuccessfulContinuation` 檢查連續拒絕呼叫成為成功返回周圍的守衛。`HighControlFlowSemantics.FinalLoopCanReleaseItsOnlyReturningArm` 檢查最後迴圈可以把終結出口放到迴圈之後。`HighValueForward.ReturnTheSelectedWordOnTheEdgeThatComputesIt` 檢查最終 if/else 在每條定義邊上返回所選全寬字。`HighValueForward.OnlyTheEmptyFinalVoidJoinCanFallThrough` 檢查只有空的最終 void 返回可以落到右大括號。`HighCPointerAddresses.ImmutableSlotLoadsConvertTheirAddressOnce` 把唯讀 GOT 槽的位址只轉換成整數一次。

`HighValueForward.EveryLeafMustDefineTheReturnedWord` 檢查某個葉沒有定義該字時，繼承來的值仍需要匯合。`ReturnContracts.OnlyTheImageEntryNamedByTheCortexMResetVectorIsVoid` 檢查只有已驗證 Cortex-M 重設向量命名的映像入口才是 void。`ReturnContracts.ClearingCallUsedRegistersIsNotAnIntegerResult` 檢查完整的 x86-64 呼叫端使用暫存器擦除不是整數結果。`MIPSScalarCalls.LocalGOTInitialCallbackForwardsAnUntouchedArgument` 檢查可寫局部 GOT 回呼會轉發未改動的整數參數。`LLVMCPointerAddresses.LocalMIPSGOTWordsReachTheSameMutableCallback` 檢查 LLVM C 讓局部 MIPS GOT 字到達同一可變回呼。`LLVMCValues.ZeroLengthStorageKeepsItsAddressWithoutAnElement` 檢查零長度全域陣列保留位址且沒有元素初始化。`LLVMCSourcePointers.TestTheRecordPointerBeforeReadingItsFirstMember` 檢查 LLVM C 在讀取記錄第一個成員前先檢查記錄指標。

`HighValueForward.AnAllowedSetKeepsTheAddressOfEachTest` 檢查互不相同的純量常數的巢狀拒絕會變成一次 switch，並保留每次比較的位址。`HighValueForward.ALoopGuardKeepsTheSentinelReadAfterTheNullCheck` 檢查短路的游標檢查仍先於哨兵讀取。`HighValueForward.ADirectFlagOrAnEagerOperatorIsNotACursorGuard` 拒絕把直接旗標或急切按位運算子當作這種守衛。`HighValueForward.AFinalFlagUpdateKeepsTheSameWordOnBothEdges` 檢查 void 函式可以顯示互補旗標更新的兩臂。`HighControlFlowSemantics.FallthroughKeepsOneFinalOutputStore` 在落下匯合處只保留一份共享輸出計算。`MIPSEntryGP.AnUnmappedDynamicLocalGOTPageNeedsStorageToo` 報告缺少可重定位儲存的動態局部 GOT 頁單元的已證明載入。`MIPSEntryGP.StaticGOTPageMustBeRebasedWhenItsCellIsRead` 要求靜態 GOT 頁單元具有同樣的儲存身分。`X86SEHDisplay.NormalAndHandlerReloadsCanReachOnePointerTest` 檢查正常路徑和處理常式上各自重載之後的公共比較。`LinuxKernelExecution.WaitEventChecksTaskStateAndQueueOwnership` 與 `LinuxI386Execution.WaitEventChecksTaskStateAndQueueOwnership` 檢查單個任務的條件等待。`LinuxKernelExecution.WaitEventResumesOnlyRecordedCalls` 與 `LinuxI386Execution.WaitEventResumesOnlyRecordedCalls` 回放事件喚醒和訊號喚醒，並要求隨後的中斷準備。缺少、意外或重複的 `schedule` 會停止執行。`LinuxKernelExecution.DriverPolicyOnlyAnswersExplicitRescheduleCheck` 與 i386 對應測試只在顯式 `need_resched` 為 false 時回答再排程檢查。

`ARM32_DirectCalls.AJoinConsultsAnUnnamedThumbCallee` 檢查匯合的 M-profile 返回暫存器可以詢問未命名 Thumb 被呼叫函式是否沒有輸入或只有一個 R0 輸入，以及次要參數暫存器匯合時顯式 R0 準備仍是下界。`HighControlFlowSemantics.PositiveBoundAndUnitLatchMakeOneSignedTest` 從正向有號上界和單位閂鎖恢復一次有號迴圈測試。`HighValueForward.ALoopLimitAndASampledBitKeepSeparateExits` 把逾時與對已擷取樣本的遮罩狀態測試分開。`HighSourceExpressions.SeparateVoidReturnsKeepTheirInstructionSites` 在不同指令位置保留兩個裸 void 返回。`HighSourceExpressions.CommonTerminalCallUsesTheValueActuallyPublished` 共享一次受守衛的發布呼叫，而不再讀取該槽。`MedParameterEntry.AByteCursorStartsAtOneIntactParameter` 檢查從一份完整入口參數開始的位元組游標可以把該輸入細化為位元組指標。`LinuxKernelExecution.GPIOTransactionsCheckLifetimeAndABI` 與 `LinuxI386Execution.GPIOTransactionsCheckLifetimeAndABI` 核對按序 GPIO 消費者呼叫、存活描述符以及託管或非託管釋放。`LinuxKernelExecution.DeviceProbeErrorsRetainErrnoAndReason` 與 `LinuxI386Execution.DeviceProbeErrorsRetainErrnoAndReason` 保留原來的錯誤碼、可選的 `-ENOMEM` 日誌和延遲探測原因。`LinuxKernelExecution.NetworkLogsRetainTheInterfaceAndPriority` 與 `LinuxI386Execution.NetworkLogsRetainTheInterfaceAndPriority` 保留原來的介面指標、優先順序和除錯描述符。`LinuxKernelExecution.DeviceTreeSharesRawCellsAcrossTypedHelpers`、`LinuxKernelExecution.DeviceTreeSharesReadOnlyStringsAcrossAPIs`、`LinuxKernelExecution.DeviceTreeBoundsOutputsAndKeepsNodesDistinct`、`LinuxI386Execution.DeviceTreeSharesRawCellsAcrossTypedHelpers`、`LinuxI386Execution.DeviceTreeSharesReadOnlyStringsAcrossAPIs`、`LinuxI386Execution.DeviceTreeBoundsOutputsAndKeepsNodesDistinct` 與 `LinuxI386Execution.DeviceTreeRejectsWideAndErrorHandles` 檢查裝置樹 ABI，包括 i386 的堆疊和指標寬度。

物件檢查器的 `test_unreal_prefix_evidence_is_shared_and_read_only` 與 `test_unreal_manifest_preserves_declared_version` 核對 Unreal 序列化前綴、清單宣告和唯讀報告。`HighSourceExpressions.AGuardedCursorKeepsTheFinalStoreOnZeroTrips` 在零次行程時仍保留最終終止儲存。`LLVMCSourcePointers.AddressArithmeticCanWrapBeforeTheNullTest` 檢查空指標測試之前的位址加法可以回繞而不讀取記錄。`NeverDArm64LinuxGKI` 檢查帶或不帶 EFI 存根的 arm64 映像恢復。`--list-dtbs` 在套用覆蓋層之前列出基樹和覆蓋層條目。

`MedParameterEntry.AStackArgumentCanAdvanceInItsIncomingSlot` 檢查堆疊參數可以在自己的進入槽中前進。`MedParameterEntry.AWordReadBackThroughAnIntegerUpdateHasOneElementType` 檢查經整數更新讀回的字只有一種元素型別。`FastPrototype.KernelStatusNeedsIndependentResultsAndFourBytes` 要求獨立結果和四位元組寬度才能識別核心狀態。`MedConstantPropagation.FixedMIPSAccessRebasesOnlyTheMemoryOperand` 只把固定 MIPS 存取的記憶體運算元重定位。`MIPSEntryGP.ALocalPageRetainsTheWritableWordAndItsStorage` 保留可寫 GOT 字及其儲存。`LinuxI386Execution.FSImportsPersistAcrossNestedCalls` 檢查巢狀呼叫之間的 FS 匯入。`UnicornI386.SavedFSBaseRetainsAll32Bits` 保留全部 32 位元 FS 基底。`I386CallContract.ARegisterCanReloadItsCallTargetAboveTheArguments` 在參數上方重載呼叫目標。`X86SEHDisplay.ALeafCanKeepThePointerItReadBeforeReplacingIt` 保留替換前讀到的指標。`X86SEHDisplay.AWrapperCallsOnlyTheCallbackGivenAtThisSite` 只呼叫本處給出的回呼。`CSourcePresentation.Win32PrintfConsumesBothWordsBeforeTheNextArgument` 在下一參數之前消耗 printf 的兩個字。`SEHSourceRuns.AnAlignedFilterSeesTheSlotAtTheFaultingLoad` 在 Win32 上執行對齊過濾器。`test_matching_a_package_counts_missing_and_ambiguous_files_without_loading_modules` 預覽模組包索引。`test_raw_dtb_block_padding_is_outside_the_last_tree` 把原始 DTB 區塊填充放在最後一棵樹之外。`test_kernel_and_properties_share_the_package_budget` 讓核心和裝置樹共享封存預算。`test_stack_offset_names_use_the_displayed_frame_slots` 按顯示的堆疊槽命名區域變數。

`ARM32_DirectCalls.ALoopTestCarriesThePreviousCallsClobber` 檢查迴圈測試可以把上一呼叫對 R1 的破壞帶到 R0 準備。`FastPrototype.AReadAfterACallRespectsTheRenderedVoidReturn` 要求呼叫之後的讀取尊重已渲染的 void 返回。`HighFrameStoreForwarding.RetainsTheHomeOfSuccessiveInPlaceUpdates` 保留連續就地更新的框架主槽。`HighControlFlowSemantics.OnlyOneLatchArmRetriesTheHeader` 在只有一臂重試時保留迴圈頭。`HighControlFlowSemantics.UpdatedResultKeepsItsSharedReload` 把共享重載留在匯合處。`HighValueForward.AGuardedRetryCallsOnlyForPresentCells` 只在單元存在時呼叫受守衛的重試。`HighValueForward.ALogicalDiamondMaterializesOneTruthValue` 把互補常數物化為一個真值。`MIPSSourceFrame.AShortLoadReadsTheStartOfTheStoredWord` 從已儲存字的起始位元組讀取短載入。`I386CallContract.AFormatArgumentCanBeReloadedFromAnAdjacentLocal` 從相鄰區域量重載格式參數。`CSourcePresentation.WindowsPrintfCanAlsoPrintTheFormatAddress` 同時列印格式字面量和完整陣列位址。`LinuxI386Execution.DriverRegistrationSerialDriverLifetime` 與 `LinuxI386Execution.DriverRegistrationUSBSerialArray` 檢查 i386 串口 TTY 和 USB 串口註冊。`test_request_names_prefer_real_modules_and_verify_alias_only_selections` 優先匹配真實模組名。`test_i386_tty_preparation_checks_guest_width_and_ordered_records` 按來賓寬度準備 i386 TTY。

`MedParameterEntry.AnIndexedByteScanCanStartAtASpilledParameter` 檢查索引位元組掃描可以從溢出參數開始。`HighControlFlowSemantics.CountdownRetriesDoNotConsumeAnItem` 把倒數重試留在消費邊之外。`HighValueForward.AZeroTestSelectsTheIntegerLiteralAtTheJoin` 在匯合處用零測試選擇整數字面量。`RegistrationInstructionRange.AFilterCanFollowAnIndependentCallee` 允許過濾器跟在獨立被呼叫函式之後。`MIPSN32Calls.PointerSpillsPreserveTheIncomingLinkAcrossCalls` 在證明失敗時核對 `tryConvert` 診斷。`MIPSSourceReturnTargets.PrivateSpillNeedsEveryCalleesStackBoundary` 檢查只預留空間的葉函式仍滿足堆疊界限。`LinuxKernelExecution.ClockTransactionsCheckReferencesAndABI` 與 `LinuxI386Execution.ClockTransactionsCheckReferencesAndABI` 回放時鐘消費者呼叫。`TTYBaudTests.test_requires_a_backend_and_the_kernel_encoder` 要求 `--tty-baud` 使用後端和核心編碼器。`test_documented_clock_enable_failure_releases_preparation` 在 `clk_enable` 失敗後釋放準備引用。`test_clock_observations_match_lifetime_and_guest_word_size` 核對壽命和來賓字寬。

`HighControlFlowSemantics.MixedTerminationIsLocalToTheProvenCall` 把終止證明限制在已證明的呼叫上。`HighControlFlowSemantics.ReturnCopiesCanEndAtTheirRegisterPhi` 允許返回複製停在暫存器 PHI。`HighControlFlowSemantics.ACheckedSentinelInitializesTheResult` 用已檢查哨兵初始化結果。`HighValueForward.AFailedGuardAndAnEmptyRangeKeepTheResultZero` 在守衛失敗和空範圍時保持結果為零。`HighValueForward.AGuardedStatusReadOnlyCallsOnTheFailurePath` 只在失敗路徑上呼叫受守衛的狀態讀取。`FastPrototype.PointerResultNeedsTheReturnedAddressAndAFullWrite` 要求返回位址和完整寫入才能識別指標結果。`X86SEHDisplay.ASecondCallbackCanRestoreTheInitialTarget` 區分第二次回呼可恢復的初始目標。`HighCIntegerWidths.SignedWordArithmeticNeedsOnlyIntegerTypes` 要求有號字算術只使用整數型別。`MIPSScalarCalls.DirectTailAtAnotherEntryKeepsThePhysicalLink` 在另一入口的直接尾呼叫保留實體連結。`LinuxFileNamespace.FallocateTracksReservedPagesSeparatelyFromData` 把預留頁與資料分開追蹤。`AndroidPoll.FallocateUsesBothBionicAliases` 使用兩個 Bionic 別名。`LinuxKernelExecution.RegulatorConsumersTrackOwnershipAndRanges` 與 `LinuxI386Execution.RegulatorConsumersTrackOwnershipAndRanges` 追蹤單路供電所有權和範圍。`LinuxKernelExecution.RegulatorBulkChecksSupplyArrayAndLifetime` 與 `LinuxI386Execution.RegulatorBulkChecksSupplyArrayAndLifetime` 檢查批量供電陣列和壽命。`test_documented_regulator_failure_keeps_the_group_disabled` 在啟用失敗後保持整組停用。

`HighValueForward.AFinalCallCannotFollowAProvedStop` 禁止最終呼叫跟在已證明停止之後。`HighValueForward.EachCheckedCallCanFinishItsOwnCleanup` 讓每次已檢查呼叫完成自己的清理。`HighValueForward.AStoreAndItsChangeFlagShareTheGuard` 讓儲存與變更旗標共用守衛。`HighValueForward.ProtectedResultsKeepTheTestAfterEveryLastValue` 在每個最終值之後保留保護測試。`HighValueForward.AFinalRetryReturnsItsChosenWord` 從最終重試返回所選字。`LinuxKernelExecution.BufferedFirmwareKeepsCallerOwnership` 與 `LinuxI386Execution.BufferedFirmwareKeepsCallerOwnership` 保持呼叫方對緩衝區韌體的所有權。`LinuxKernelExecution.FirmwareCallbacksResumeTheCorrectGate` 與 `LinuxI386Execution.FirmwareCallbacksResumeTheCorrectGate` 在正確的門上恢復韌體回呼。`test_firmware_reads_only_selected_files_and_slices` 只讀取選定檔案和切片。`test_firmware_file_is_embedded_before_guest_execution` 在來賓執行前嵌入韌體檔。`NeverDGameBoyAdvanceTests` 與 `GameBoyAdvancePipeline` 檢查卡帶識別和 ARM/Thumb 交換。`ObjectInspector.CartridgeHeaderUsesTheActualResetTarget` 使用實際復位目標。`ObjectInspector.UnrealImportSymbolEvidenceIsRowEvidence` 與 `ObjectInspector.UnrealExportSymbolEvidenceIsRowEvidence` 把 Unreal 符號證據留在列上。

`LinuxKernelExecution.ResetControlsCheckSharedCountsAndGetterABIs` 與 `LinuxI386Execution.ResetControlsCheckSharedCountsAndGetterABIs` 核對復位控制的共享計數和取得 ABI。`HighSourceExpressions.FirstTripEstablishesTheLastValue` 在零下標證明第一次退出不可達時恢復迴圈攜帶值的首次賦值。`FastAArch64.OnlyAVerifiedKernelWarningResumesInsideItsFunction` 只在已校驗的核心警告處恢復。

`AHandlerForwardsTheSamePairAsTheProtectedCall` 檢查反向 PHI 輸入的 Win32 匯合。`SEHSourceRuns.AdjustingTheResultKeepsTheArgumentsOfTheCallback` 在 Win32 和 Win64 上於三個最佳化級別執行。`AForwardedPairReturnsBothWordsAcrossAnIndirectCall`、`AForwardedPairKeepsAlignedActivationsSeparate` 和 `AForwardedPairCanUseReservedOutgoingWords` 檢查轉發結果對的參數順序、對齊啟用和預留傳出字。`LinuxFileNamespace.PathHandlesRespectTheLookupAndFlagContracts` 與 `LinuxFileNamespace.PathHandlesCannotBecomeDataDescriptors` 檢查路徑描述符的查找、旗標和資料操作拒絕。`LinuxPIDFDProcess.PathDescriptorsRetainNamesAndSkipDataOperations` 保持路徑名並跳過資料操作。`AndroidPoll.PathDescriptorsUseBionicOpenAndOpenAtAliases` 經 Bionic 的 open 與 openat 別名使用路徑描述符。

`HighSourceExpressions.ClonedLiteralKeepsTheOriginalReturn`、`HighSourceExpressions.TheEarlyReleaseReturnsOnItsOwnEdge` 和 `HighSourceExpressions.AGuardedActionSharesItsLiteralExit` 檢查字面量出口、提前釋放和受守衛動作。`HighSourceExpressions.AGuardedSentinelTestsTheWordJustRead` 保留哨兵遍歷的第一次和最後一次讀取。`ReturnContracts.ATailCanForwardAnOmittedStackCheck` 允許直接尾轉移交回被省略的棧檢查。`FastPrototype.KernelCheckedStatusSurvivesAnUnusedCall` 保留未被使用的 arm64 核心狀態結果。`GameBoyAdvance.MultibootRequiresTheRamPlacement` 要求多引導程式放在工作 RAM。`GameBoyAdvance.CartridgeIOCanOverrideTheROMBytes` 和 `FastARM.CartridgeDataPortIsNotAnImmutableNumber` 保持卡帶 GPIO 載入動態。`CSourcePresentation.RelocatedSlotsShareAnUnnamedWritableArray` 與 `SEHSourceRuns.ACallbackWritesThroughARelocatedTable` 檢查只能經重定位指標表到達的可寫 PE 資料。`LinuxFileNamespace.CreationQuerySurvivesNameLossAndDescriptorReuse`、`LinuxPIDFDProcess.CreationQueryTracksWhichOpenCreatedTheFile` 和 `AndroidPoll.CreationQueryFollowsTheSelectedKernel` 檢查 `F_CREATED_QUERY`。`LinuxFileNamespace.OrdinaryOpenFlagsCheckOnlyTheLastSymlink`、`LinuxPIDFDProcess.OrdinaryOpenFlagsPreserveLookupErrors` 和 `AndroidPoll.OrdinaryOpenFlagsKeepBionicErrnoAndStatus` 檢查普通開啟旗標。

`HighCIntegerWidths.ADeadFetchStillAddsExactlyOnce` 在丟棄舊值時仍只執行一次取後加。`ReturnContracts.AnImportedTailDefinesOnlyItsDeclaredResult` 讓匯入尾轉移只定義其宣告結果。`SysVCallContract.AProbedStackStillHasARegisterSaveArea` 在棧探測後仍保留暫存器保存區。`HighSourceExpressions.ExclusiveFinalizersReturnTheirOwnCall` 讓互斥終結路徑保留各自的呼叫。`FastPrototype.RecordMemberAccessDoesNotRetypeTheReceiver` 不因成員存取改寫接收者類型。`LLVMCSourcePointers.ConstantPointerStorageKeepsWritableTargets` 和 `LLVMCSourcePointers.ConstantObjectAddressesCrossOpaquePointerUses` 檢查 LLVM C 指標限定。`FastARM.DeviceReadsAndWritesAreSeparateStatements` 和 `GameBoyAdvance.DeviceMemoryRequiresAPlatformAndAnOverlappingByte` 保持 GBA 裝置存取可觀察。`LinuxFileNamespace.MemFDRequiresPositiveBoundedReservations`、`LinuxFileNamespace.MemFDNamesAreBoundedDisplaysAndNeverPaths`、`LinuxFileNamespace.MemFDWritesTouchTimesBeforeCheckingSeals`、`LinuxFileNamespace.MemFDSealsCoverVectorsAndPartialPages`、`LinuxPIDFDProcess.MemFDSealsAndAllocationFollowTheGuestPage` 和 `AndroidPoll.MemFDUsesRawAndVariadicSyscallRoutes` 檢查匿名記憶體檔案。`LinuxKernelExecution.RuntimePMReadsInlineUpdatesAndCommitsTogether` 和 `LinuxI386Execution.RuntimePMReadsInlineUpdatesAndCommitsTogether` 回放執行時電源管理。

`LinuxFileNamespace.OpenAt2ChecksSizedArgumentsBeforeNames`、`LinuxFileNamespace.OpenAt2WalksCatalogueLinksWithinTheSelectedRoot`、`LinuxPIDFDProcess.OpenAt2UsesTheGuestRootAndStrictArguments` 和 `AndroidPoll.OpenAt2SharesRawAndBionicSyscallResolution` 檢查 `openat2`。`FastARM.OnlyARM7RotatesTheAlignedWord` 和 `GameBoyAdvancePipeline.MemoryProfileFollowsTheSelectedImage` 檢查 ARM7TDMI 未對齊傳輸。`FastX86Vector.ConcurrentPagesKeepTheirOwnVectorWidths` 讓並行頁保持各自的向量寬度。`LLVMCSourcePointers.CallsTakeAnAddressInAQualifiedRecord` 讓呼叫取得限定記錄中的地址。

`FastARM.SignedHalfwordUsesOneByteAtAnOddAddress` 讓 ARM7TDMI 在奇地址只讀取一個有符號位元組。`FastARM.AVariableLaneKeepsEachDeviceRead` 讓可變通道保留每一次裝置讀取。`MedParameterEntry.ANullTestNeitherProvesNorConflictsWithAForwardedObject` 讓全寬空測試既不證明也不否定轉發物件。

`test_plain_cartridge` 檢查輕量入口是否自行處理有效卡匣。`test_cartridge_rotated_function_pointer`、`GameBoyAdvancePipeline.LiteralRangeCoversOnlyTheBusBytes` 和 `GameBoyAdvancePipeline.ExchangeUsesTheRotatedWordOfTheBusRead` 檢查經旋轉字面值的跳躍。`SysVCallContract.TheMessageAndItsSubstitutionHaveSeparateEvidence` 分別檢查訊息與替換參數的證據。`LocalTypesDebugContext.PointerFieldsKeepOnlyImmediatePointeeQualifiers` 和 `LLVMCSourcePointers.HighCCapturesAQualifiedMemberAcrossACall` 檢查帶限定的指標欄位。

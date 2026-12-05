**語言**：[English](../web-bun-profile.md) | [简体中文](../zh-CN/web-bun-profile.md) | [繁體中文](web-bun-profile.md) | [日本語](../ja/web-bun-profile.md) | [한국어](../ko/web-bun-profile.md) | [Français](../fr/web-bun-profile.md) | [Deutsch](../de/web-bun-profile.md) | [Español](../es/web-bun-profile.md) | [Italiano](../it/web-bun-profile.md) | [Русский](../ru/web-bun-profile.md) | [العربية](../ar/web-bun-profile.md)

[← 文件索引](README.md)

# Bun 獨立程式擷取設定

> 本頁是[英文指南](../web-bun-profile.md)的精簡版；固定的配置原始碼檔案、欄位層級的受理規則與驗證雜湊留在英文指南中。

C++ 離線讀取器支援這些 Bun 1.4.2 容器約定。執行 `neverd web bun FILE`，或對已受理的原始製品呼叫 `neverd_web_bun_extract_json`。分頁使用 `neverd_web_bun_records_json`，類別為 `modules` 或 `regions`，工作處理序提供 `web_bun_extract` 與 `web_bun_records`。`bun-71d0d439-prelinked-linux-x64-elf-v1` 另外受理官方 Claude Code 2.1.296 Linux x64 製品中出現的預先連結圖與執行階段選項擴充；是否選用取決於經過驗證的圖旗標，而不是檔名。

| 目標 | 容器 | 基準配置設定 |
|---|---|---|
| Linux x64 | ELF64 小端序 | `bun-1.4.2-linux-x64-elf-v1` |
| Linux ARM64 | ELF64 小端序 | `bun-1.4.2-linux-arm64-elf-v1` |
| macOS x64 | 單架構 Mach-O 64 小端序 | `bun-1.4.2-macos-x64-macho-v1` |
| macOS ARM64 | 單架構 Mach-O 64 小端序 | `bun-1.4.2-macos-arm64-macho-v1` |
| Windows x64 | PE32+ | `bun-1.4.2-windows-x64-pe-v1` |
| Windows ARM64 | PE32+ | `bun-1.4.2-windows-arm64-pe-v1` |

六個目標都支援清點、JS 與資產擷取，以及原始對應與快取的保留。對應解碼需要單獨的原生 Zstd 能力，位元組碼解碼不受支援。同一個圖讀取器會在 `bun-71d0d439-prelinked-<target>-v1` 設定下辨識預先連結與執行階段擴充，[八個已擷取的 Claude npm 平台套件](../web-claude-code-cross-platform-qualification.md)在這六個目標上驗證了它們。通用（Universal）Mach-O、32 位元與大端序容器、ARM64e、FreeBSD/Android 專用約定以及被剝除的 ELF 區段表均未經驗證。

這只是選定的配置設定，不是對生產者或其版本的認證，回應始終回報 `producer_version_verified:false`。NeverD 絕不會啟動 Bun、執行該可執行檔、載入 JSC 快取、解析虛擬路徑、檢查使用者的安裝，也不會下載缺少的製品。其配置遵循固定的 Bun 修訂版本 [`744846f844374847c902b5e7fd59b4342a51ef99`](https://github.com/oven-sh/bun/tree/744846f844374847c902b5e7fd59b4342a51ef99)（即 `bun-v1.4.2` 標籤所指的提交），擴充部分則遵循 [`71d0d439973bb327e57ff90032bfb72ba30c34ef`](https://github.com/oven-sh/bun/blob/71d0d439973bb327e57ff90032bfb72ba30c34ef/src/standalone_graph/StandaloneModuleGraph.rs)。這是 NeverD 對這些資料格式的 C++ 實作，沒有連結任何 Bun 程式碼、執行階段或 JavaScriptCore，上游授權聲明保存在 [LICENSES/bun](../../LICENSES/bun/LICENSE.md) 下。

## 受理與證據

每個容器讀取器都會限定標頭與表的範圍，並在讀取圖記錄之前檢查每個範圍。ELF64 小端序的 x86-64 或 AArch64 映像需要在可寫、不可執行的 PT_LOAD 中有唯一的 `.bun` PROGBITS 區段。Mach-O 映像需要在讀寫、不可執行的區段群組中有一個 `__BUN,__bun` 區段，PE 映像則需要一個唯讀的已初始化資料 `.bun` 區段，且圖完整地由檔案支撐。分析器既不載入原生程式庫，也不驗證程式碼簽章；存在別名的區段、不受支援的機器類型與含糊的對應都會在發布任何圖內容之前失敗。

區段以八位元組的圖長度開頭，以 32 位元組的偏移記錄與固定的 16 位元組尾端結尾，每筆模組記錄為 52 位元組。該設定要求寫入器設定連續原始碼、原始碼雜湊、內建表與啟動計數這些旗標，遇到未知旗標即失敗。內容不得與中繼資料或彼此重疊，雜湊只在驗證之後開始。旗標 11 增加不透明的預先連結資料區塊，旗標 12 增加不透明的八位元組執行階段選項記錄，二者都絕不會設定主機。旗標 13 的連結位元組碼配置是另一種不受支援的約定，會以 `bun_unsupported_graph_flags` 失敗。本機證據清單會提供 `startup_count`、`flags`、`side_id`、`prelinked_module_files`、`runtime_options_bytes` 與 `compile_exec_argv_file`。

上限為每個原始檔案 256 MiB、4096 個模組與內建項，每個工作階段四份快取的擷取結果，且不保證可取消，也不保證整個處理序的記憶體。模組分頁連結到原始內容、名稱、原始碼對應、快取、模組資訊與快取來源的範圍，區域分頁包含容器偏移、大小、SHA-256 與出現項識別。名稱、原始碼、編譯引數與快取位元組絕不會出現在一般 JSON 輸出中。虛擬的 `/$bunfs/` 與 Windows 的 `B:/~BUN/` 鍵都只是不透明的證據，絕不是主機路徑：即使儲存了 `..` 區段，也不會引發任何檔案系統查找或匯出。

## 本機證據匯出

`neverd web bun-export FILE NEW_DIRECTORY` 使用 `neverd_web_bun_export_json(session, revision, extraction_id, output_directory)`，並消費已擷取的原始檔案與經過驗證的擷取結果。這是明確的本機原始資料揭露，包括名稱與任何內嵌的機密，不授予任何網路上傳權限；工作處理序沒有匯出操作。`neverd web archive-bun-export ROOT FORMAT ARTIFACT_INDEX MEMBER_INDEX NEW_DIRECTORY` 從明確受理的 `tar`、`tgz` 或 `zip` 封存中選取一個可用成員，把它儲存為 `original.bin`，並在 `original_origin` 中保留其封存與成員識別。

寫入器建立私有目錄，使用產生的序號檔名並以獨佔、不跟隨連結的方式寫入，已存在的目的地（包括符號連結）會被拒絕。`original.bin` 保留整個原始檔案，`rNNNNN.bin` 保留每個精確區域，`mNNNNN.js` 則是嚴格解碼後的 UTF-8 原始碼。每個輸出都會重新讀取並檢查 SHA-256，`manifest.json` 在驗證之後才發布，因此失敗的匯出可能留下部分目錄或 `manifest.pending`。不受支援的投影會保留原始位元組並回報失敗碼，而不是寫入一個空的替代檔案。

`mNNNNN.readable.js` 只在剖析器認定的語彙單元邊界處插入空白，並依序保留每一個原始位元組、註解與授權條款。NeverD 在發布前會重新剖析它，狀態 `verified_same_parser_tree` 並不是執行階段等價性的證明。剖析失敗、預算耗盡或不一致都不會產生可讀檔案，只在清單中保留診斷碼。索引不含 JavaScript，並宣告 `default-src 'none'`。匯出絕不執行目標程式碼、安裝套件或呼叫格式化工具，也不會還原已刪除的名稱、註解、型別、原始 TypeScript 模組或原生/JSC 機器碼。真實製品的執行及其實測的復原邊界見 [Claude Code 驗證](../web-claude-code-qualification.md)。

## 原始碼與原生使用者

JavaScript 模組還有獨立的 `source_artifact_id`。原始碼 API 把 Latin-1 或 UTF-16LE 解碼為嚴格的 UTF-8，或檢查儲存的 UTF-8 用戶端程式碼；孤立的 UTF-16 代理項會使投影被拒絕，原始位元組維持不變。原始碼雜湊涵蓋解碼後的位元組，連結的原始區域保留原始雜湊與容器偏移，`source_anchor` 則把 UTF-8 選取範圍轉換回精確的原始範圍。命令 `bun-navigate`、`bun-view` 與 `bun-anchor` 依明確的模組索引與原始碼類型運作，不需要外部擷取器或暫存檔。

模組資訊、JSC 快取與共用表仍是不透明的帶雜湊範圍，不宣稱支援任何 JSC 快取 ABI 或 V8 位元組碼解譯。原始容器與原生資產成員可以透過[原生移交](web-analysis.md)進入獨立的原生工作階段，但編碼後的原始碼、對應與快取不能作為獨立的原生映像被選中。SEA/pkg/nexe 配接器有各自的[版本化約定](../web-native-javascript-matrix.md)。

## 序列化的原始碼對應

`bun-1.4.2-serialized-source-map-v1` 在明確請求時解碼已擷取模組的私有對應：把它的 `source_map_region_id` 傳給 `source_map_analyze`，或執行 `neverd web bun-map FILE MODULE_INDEX`（從零開始）。擷取本身不需要對應解碼，因此格式錯誤的對應仍可作為原始證據保留，而解碼請求會失敗。NeverD 會拒絕別名、空隙、重疊、無效的 UTF-8 與尾隨位元組，檢查每個視窗、通道與排序欄位，且從不把輸入位元組強制轉型為原生結構。

Zstd 解壓縮在同一處理序內使用 LLVM Support 的原生程式庫；如果 LLVM 不含 Zstd，則可選用確切的 Zstandard 1.5.7 靜態 SDK（`zstd::libzstd_static`），其 [BSD 聲明](../../LICENSES/zstd/README.md)隨二進位檔一同散布。不會下載任何內容，也不會執行任何命令列工具。每個影格都會依累計輸出預算做預檢，失敗會給出固定的診斷，而不是用空的原始碼替代，能力會回報為 `available_on_request` 或 `zstd_unavailable`。缺少解碼器時回傳 `bun_source_map_zstd_unavailable`。要測試這種缺少的情況，請設定 `-DCMAKE_DISABLE_FIND_PACKAGE_zstd=ON`；要選用已安裝的 SDK，請把 `zstd_DIR` 設為它的 CMake 套件目錄。上限為儲存的對應 8 MiB、10000 個來源、100000 個錨點，以及每個解碼後的來源 4 MiB、合計 8 MiB。

生產者會丟棄符號名稱與只有一個欄位的未對應區段，也不序列化 `sourceRoot`、`file` 或忽略清單，回應會回報這些缺漏。`mapping_coverage` 為 `retained_mapped_anchors_only`，`name_present` 與 `ignored_claim` 為 null，並不表示這些屬性不存在；查詢會回報 `mapping_scope: anchor_only_intervening_boundaries_unknown`，因為前一個錨點並不能確定其間文字的狀態。與模組已解碼原始碼的關聯是帶有 `provenance_verified:false` 的 `container_assertion`，而把另一份原始碼傳給查詢則是 `caller_assertion`。

## 驗證

自撰語料的記錄與重新產生所需的輸入位於 [`unittests/web/fixtures/bun`](../../unittests/web/fixtures/bun/README.md)。五個用固定的官方編譯器建置的真實 Linux x64 基準可執行檔在不執行的情況下被讀取，[跨容器語料](../../unittests/web/fixtures/bun/cross/README.md)又增加了 20 個完整的編譯器映像。預設的 C++ 測試使用明確標為合成的容器包裝以及惡意變異。完整容器測試需要另行提供的語料：一般本機執行會略過缺少的輸入，而[必要的生產者驗證](../web-producer-corpus-qualification.md)會把缺少的輸入變成失敗。

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceMapTests NeverDWebSDKTests
NEVERD_BUN_142_CORPUS=/path/to/pinned-corpus NEVERD_BUN_142_CROSS_CORPUS=/path/to/cross-images build-release/bin/NeverDWebArtifactTests --gtest_filter='WebBun.*'
build-release/bin/NeverDWebSDKTests --gtest_filter='WebSDK.Bun*'
build-release/bin/NeverDWebSourceMapTests --gtest_filter='WebBunSourceMap.*'
ctest --test-dir build-release/tools/neverd-worker -R NeverDWorkerWeb --output-on-failure
```

語料編譯器與記錄器從來不是分析、建置或測試的前提，CLI 與工作處理序測試使用無法使用的外部工具 PATH。完整語料在 macOS arm64 Release 讀取器上通過驗證，[Windows Server 2025 x64 產品](../web-windows-product.md)則另行驗證了原生擁有權與選定的 Bun 使用者。在 2026-10-12 的原生靜態 SDK 驗證中，選用的 Zstandard 1.5.7 SDK 解碼了十二個完整的 Bun 1.4.2 映像，`neverd web bun-map <image> 0` 在 `PATH=/neverd-no-external-tools` 下對全部映像都成功。報告雜湊留在英文指南中。

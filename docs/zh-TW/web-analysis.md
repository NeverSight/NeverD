**語言**：[English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← 文件索引](README.md)

# 離線 Web 分析

> 本頁是[英文指南](../web-analysis.md)的精簡版；完整的命令清單、呼叫順序、各設定的規則與上限表留在英文指南中。

`neverd web` 命令與獨立的 C API 檢查已受理的檔案，但從不執行它們。它們提供不可變的製品清點、JavaScript 語法與詞法繫結查詢、有界的原始值、保守的副作用中繼資料、重寫回條、模組證據、bundle 分割、經審閱的原始碼檢視，以及原始碼對應解碼。[Bun](web-bun-profile.md)、[ASAR](web-asar-profile.md) 與 [HTML](web-html-profile.md) 設定把原始碼、資產、對應與快取送入同一個分析 API。更廣泛的 JavaScript、套件、桌面與協定方面的工作仍在進行；請參閱[實作台帳](../web-analysis-implementation.md)與[支援矩陣](../web-support-matrix.md)。

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

英文指南列出了所有命令形式，包括套件、封存、桌面、Bun、ASAR、HTML 與原生相關的命令。成功的命令輸出以換行分隔的 JSON；遇到語法被拒絕的原始碼時，命令輸出診斷摘要並傳回非零結束狀態。一般輸出包含識別碼、雜湊、大小、語法種類與位置；在 `metadata-only-v1` 下，路徑、識別字、字面量、對應 URL 與內嵌的原始碼文字都會被省略。明確的 `view` 命令輸出的是結構化的顯示投影，用標籤取代名稱、值與註解，絕不會輸出可執行的轉換後 JavaScript。獨立的 `bun-export` 命令會把原始的原始碼與名稱明確揭露到一個新的本機目錄（請參閱[本機 Bun 匯出](web-bun-profile.md)）。

`rewrite` 與 `bun-rewrite` 分析一個明確指定的原始值重寫或詞法重新命名步驟，只列印中繼資料。`rewrite-export` 與 `bun-rewrite-export` 需要這份確切的預覽回條與一個新的本機目錄，且不會透過工作處理序或 MCP 暴露任何原始候選。局部替換檢查並不能證明整個程式或原始碼反射層面的等價。請參閱[原始值重寫設定](web-source-rewrite-profile.md)、[詞法重新命名設定](../web-scope-rename-profile.md)與[布林分支設定](../web-boolean-branches-profile.md)。

所有分析與配接器程式碼都是 C++，JavaScript 剖析內嵌了固定版本的 Hermes 剖析器/AST 子集。沒有 JavaScript 虛擬機器，不對目標求值，不安裝套件，不載入外掛，沒有子處理序分析器，也沒有自動的網路或檔案解析。輸入位元組只是資料，包括 `eval`、`require`、匯入、原始碼對應參照與可執行的設定檔。

其他設定各有自己的上限，涵蓋[串流](../web-stream-profile.md)、[介面](../web-interface-profile.md)、[套件](../web-package-profile.md)、[公告](../web-package-advisory-profile.md)、[評估與審閱](../web-package-assessment-profile.md)、[證明中繼資料](../web-package-attestation-profile.md)、[封存與完整性](../web-package-archive-profile.md)、[ZIP32](../web-zip-profile.md)、[桌面資訊清單](../web-desktop-manifest-profile.md)、[安裝追蹤](../web-package-install-profile.md)、[行為比較](../web-package-behavior-diff-profile.md)、[用戶端語法特徵](../web-client-feature-profile.md)、[設定檔](../web-configuration-file-profile.md)以及 [Web MCP 配接器](../web-mcp-profile.md)。它們都不會安裝套件，也不會啟動應用程式、擴充功能、執行階段或原生輔助程式，更不會給出良性、發布者或安全方面的結論。

## SDK 生命週期

請明確包含 [`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h)。不透明的 `neverd_web_session_t` 獨立於原生二進位工作階段，傳回的字串以 `neverd_free_string()` 釋放。不宣稱提供此領域的 Python 繫結。C++ 工作處理序以 `web_` 前綴公開相同的操作，並把 Web 與原生專案狀態分開保存（請參閱[工作處理序協定](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)）。

1. 建立工作階段並檢查 `neverd_web_capabilities_json()`。
2. 預覽明確選定的檔案或目錄；非空的選項需要 `schema_version: 1`。
3. 提交預覽權杖；讀取器會在發布前重新擷取輸入並比較快照識別碼。
4. 依確切的十進位字串修訂號查詢製品分頁，並把製品 ID 與明確的原始碼類型提交給 `source_analyze`，或把對應製品 ID 提交給 `source_map_analyze`。
5. 對已分析的原始碼執行 `source_bindings_analyze`、`source_semantics_analyze`、`source_modules_analyze` 或 `source_bundles_analyze`，並以每頁 1–512 筆分頁讀取它們的記錄。
6. 檢視原始碼時，先預覽政策，檢查其範圍中繼資料，提交其權杖，再讀取有界的文字區塊。
7. 釋放每個擁有的回應，並在所有進行中的呼叫結束後銷毀工作階段。

工作階段呼叫是同步且序列化的，沒有主動取消操作。剖析器的配置掛鉤限制其 arena 並檢查協作式截止時間，但沒有整個處理序的 RSS 上限。所有快取都限定在已發布的修訂版內，並在匯入成功時清空。

## 經審閱的原始碼檢視

`javascript-source-view-v1` 預設只保留固定的語法與 ASCII 空白，把識別字、字面量、註解與 hashbang 都取代掉。`binding_N` 標籤是顯示用的別名，不是保持語意的重新命名，結構、數量、位置與雜湊依然可見，因此這並不保證匿名。操作 `source_view_preview`、`source_view_records`、`source_view_commit` 與 `source_view_chunk` 同樣是工作處理序操作：預覽只傳回中繼資料與一個權杖，每次提交嘗試都會消耗待定候選，只有正確的權杖才會發布它。

要在本機揭露原始區域，請傳入帶有 `locally_reviewed: true` 與 `reviewed_ranges` 的 schema-1 政策（最多 64 個互不重疊的範圍，且須涵蓋完整的詞法或版面區域）。預覽本身不揭露任何內容，之後還必須提交。SDK 把本機審閱視為**呼叫端斷言**，既不證明有人核准過，也不證明取得了把該文字傳送給模型或網路服務的授權。傳回的文字標記為 `untrusted_target_source`，必須保持為惰性資料，CLI 只使用預設的結構化政策。

## 原始碼導覽與儲存錨點

`source_navigation_analyze` 建構有界的 `javascript-source-navigation-v1` 索引，`source_navigation_records` 分頁傳回 `functions`、`calls`、`references`、`features`、`desktop_bridges`、`config_merges` 與 `config_files`。每一列都保留其 AST 識別碼與原始 UTF-8 位元組範圍。包含關係描述的是原始碼語法，而不是執行階段啟用，記錄中明確寫有 `runtime_target: not_proven` 與 `runtime_call_graph: not_analyzed`。

`source_anchor` 只傳回中繼資料：從零開始的行號/UTF-16 欄號、原始儲存位置，以及到已提交檢視的選用投影。端點必須落在 UTF-8 純量與 CRLF 邊界上，也不會據此推斷任何原始碼對應關聯或生產者的真實性。

| 儲存對應 | 意義 |
|---|---|
| `byte_identity` | 原始已受理原始碼、可用的 ASAR 成員，或經 UTF-8 驗證的 Bun 用戶端成員中的精確位元組 |
| `unicode_boundary_conversion` | 使用與 Bun 原始碼擷取相同的 Latin-1/UTF-16LE 解碼器得到的精確原始範圍 |
| `containing_compressed_frame` | 完整的 Bun 原始碼對應 Zstd 影格；不存在逐字元的壓縮偏移 |
| `encoded_member_not_located` | 已解碼的 JSON `sourcesContent` 成員；原始編碼偏移為 null |

命令 `bun-navigate`、`bun-view` 與 `bun-anchor` 依明確的從零開始的模組索引與原始碼類型，在同一個處理序內管線中運作，不需要暫存檔或外部擷取器。

## Electron 證據

Electron 資訊清單與原始碼查詢（`electron-manifest`、`electron-source`、`asar-electron`、`bun-electron`）是相互獨立的、僅含中繼資料的使用者。原始碼中的名稱並不能認證 API，執行階段路由、處理序角色與整個應用程式的涵蓋範圍仍未得到證明。命令、上限與拒絕情形請參閱 [Electron 設定](web-electron-profile.md)。

## 明確的原生移交

`native_open` 選取一個原始檔案出現項、一個已擷取的 Bun 資產區域或一個可用的 ASAR 成員。Bun 執行階段必須以其完整的原始容器選取，因為原生前綴、JSC 快取、編碼後的原始碼與對應區域都不是獨立的原生映像。所選位元組會從不可變的 spool 複製到有界的原生輸入緩衝區（上限 256 MiB），並對照已擷取的出現項檢查完整的 SHA-256；不會重新開啟任何主機路徑。通用 Mach-O 會被拒絕，直到可以明確選取其中的某個切片。

C ABI 傳回一個新擁有的 `neverd_session_t`，以 `neverd_session_destroy` 銷毀。`native_metadata` 回報來源與計數，不含名稱或原始字串，`native_analyze` 明確執行現有的靜態原生管線，其 `pipeline_status` 與整個應用程式的涵蓋範圍彼此獨立。由快照支撐的原生工作階段沒有檔案路徑，因此依賴路徑的註解持久化與二進位修補都會明確失敗。`native`、`bun-native` 與 `asar-native` 命令只載入並回報，其 `-analyze` 變體才請求靜態分析。原生 SDK 查詢可能暴露原始符號與字串，因此呼叫端必須套用自己的揭露政策。

## 原始位元組儲存

POSIX 匯入會以串流方式寫入每個快照一個私有暫存 spool，以 `0600` 模式獨占建立，並在複製目標位元組之前取消連結。不會暴露任何暫存路徑或描述元，原始位元組切片會讓其儲存保持存活，因此之後的編輯、取代或刪除都無法改變證據。預設與最大上限為每個快照 512 MiB、每個原始成員 256 MiB，每個工作階段最多持有 1 GiB 的原始位元組。快照是暫時的，不是匯出，也不是持久的證據封存。Windows 為本機固定 NTFS 實作了 `windows-ntfs-handle-v1` 讀取器，由 [Windows 產品線](../web-windows-product.md)追蹤。

## 詞法繫結與副作用

繫結設定透過指令碼、模組、CommonJS、函式、區塊、迴圈、catch、switch 與類別範圍解析宣告識別碼。`lexical_binding` 把識別字出現項關聯到某個宣告族，不證明任何執行階段的值、初始化或可達性，而 `external` 僅表示該名稱不在所提供的原始碼中。`with` 查找與可能的直接 eval 宣告會得到動態分類。未知的節點語意或預算失敗不會發布部分圖，繫結狀態 `ok` 也不構成改寫原始碼的授權。

`javascript-primitive-values-v1` 對字面量與原始值操作求值，範圍由白名單限定；識別字、屬性、呼叫與物件都不求值，所得的值保持私有。`would_throw` 描述的是該節點的求值，並不證明執行會到達那裡。`javascript-conservative-effects-v1` 把即時求值的可能副作用與延遲執行的函式本體分開回報，它不是呼叫圖，並且始終宣告 `authorizes_source_rewrites: false`。對於這些分析，CLI 在結果完成或部分完成時傳回 0，在分析不可用、不受支援或預算耗盡時傳回 1。

## 模組、bundle 與原始碼對應

`javascript-module-evidence-v1` 記錄靜態 ESM 匯入、匯出、再匯出、動態 import 運算式，以及語法層面的 `require(...)` / `require.resolve(...)` 候選及其原始位元組範圍，任何請求都不能證明執行或可達性。`admitted-relative-file-v1` 只把字面量靜態 ESM 的 `./` 或 `../` 指定詞與目錄快照中已擷取的、區分大小寫的確切名稱比較。比對結果是 `exact_admitted_file_candidate`，並帶有 `runtime_target_verified: false`，它不證明載入器設定或成功連結。對於 HTML 內嵌原始碼，`html-inline-module-file-candidates-v2` 套用文件與 base 脈絡（請參閱 [HTML 約定](web-html-profile.md)）。

`webpack5-basic-loader-v1` 辨識帶有表、快取與載入器前綴的匿名同步頂層 IIFE，並依語法樹比對。攔截、`.call` 分派、拆分的 chunk 與一般的壓縮器改寫不在此設定範圍內。工廠記錄是未改動的已剖析單元的分割，帶有原始位元組範圍與 SHA-256 摘要，不會虛構檔名或可執行模組。任何 bundle 結果都不能授權改寫原始碼，也不能認證生產者。

原始碼對應解碼器遵循 [ECMA-426](https://tc39.es/ecma426/) 的已受理子集：版本 3 的基本對應與有界的內嵌索引分段。外部分段 URL 會被拒絕，`sourceRoot`、`file`、`sources` 與名稱都不會授權任何 I/O。解碼對應只證明其已受理的格式：`source_map_lookup` 接受明確的產生來源 ID 與位元組位置，其關聯仍是帶有 `provenance_verified: false` 的 `caller_assertion`。

## 建置與驗證

`NEVERD_ENABLE_WEB_ANALYSIS` 控制後端，其子選項 `NEVERD_ENABLE_WEB_JAVASCRIPT` 控制內嵌剖析器；停用時，C API 保留不可用的樁。`NEVERD_ENABLE_WEB_ASAR` 另外需要準備好的 ICU4C 77.1 安裝與 Unicode 16.0 資料，並且沒有外部工具後備。

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

SDK 測試用不可用的 `PATH` 啟動 C++ CLI，執行絕不能被執行的目標程式碼，並檢查敏感的金絲雀值沒有進入一般輸出。它們並不驗證每一種主機、容器、語法特性或資源上限；上限請參閱[支援矩陣](../web-support-matrix.md)。

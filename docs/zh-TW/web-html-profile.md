**語言**：[English](../web-html-profile.md) | [简体中文](../zh-CN/web-html-profile.md) | [繁體中文](web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](../ko/web-html-profile.md) | [Français](../fr/web-html-profile.md) | [Deutsch](../de/web-html-profile.md) | [Español](../es/web-html-profile.md) | [Italiano](../it/web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← 文件索引](README.md)

# 已擷取 HTML 的指令碼候選

> 本頁是[英文指南](../web-html-profile.md)的精簡版；完整的預算表與測試清單留在英文指南中。

`html-utf8-script-candidates-v1` 是一個有界的 C++ 原始碼掃描器，處理明確選定的已擷取 HTML。它清點指令碼與 base 宣告，把本機參照與已擷取的出現項比較，並把符合條件的內嵌位元組切片提供給現有的 JavaScript 原始碼 API。它不會建構 DOM、取得 URL、啟動瀏覽器或工具，也不會執行目標程式碼；清點與連結的成功摘要始終是 `partial`。

## 來源與上下文約定

由呼叫端選定 UTF-8 設定，因為位元組合法並不能說明瀏覽器會選擇什麼編碼。NUL、無效的 UTF-8、互相衝突的 charset 宣告，以及舊式的 `http-equiv=content-type` 宣告都會使文件被拒絕；不宣稱做過編碼嗅探、轉碼或輸入預先處理。內嵌本文是原始位元組的原樣內容，包括 CRLF 與實體寫法；重複的屬性保留第一個值並設定旗標。屬性解碼器使用全部 2231 個固定版本的 WHATWG 具名字元參照；[測試夾具與記錄器](../../unittests/web/fixtures/html/README.md)記錄了快照雜湊與[授權條款](../../LICENSES/whatwg/LICENSE)。

指令碼掃描區分資料態、跳脫態與雙重跳脫態，HTML 的結束指令碼標籤無論 JavaScript 如何加引號都會結束本文。註解、raw-text 與 RCDATA 容器、在啟用指令碼的候選假設下的 `noscript`，以及 `plaintext`，都不會憑空產生巢狀指令碼。範本與外來內容的記錄不能用於內嵌原始碼復原或進入點連結，不受支援的語彙單元結構會清空清點結果。經典 MIME 類型、模組、匯入對應、推測規則與資料區塊彼此不同：MIME 參數絕不會符合 JavaScript 的 MIME 本質，空白只在經典 MIME 檢查中被去除（`type=" module "` 是資料區塊），且 `type` 優先於 `language`。

## 已擷取的本機參照候選

每個指令碼都保留原始碼掃描中它之前第一個符合條件的 `base href`，並依已擷取文件的位置解析。這是依原始碼順序得到的候選，不是瀏覽器最終凍結的基底，也不是其準備順序：DOM 編輯、CSP、完整性驗證與執行時機都不在評估之列。

本機 URL 子集支援相對元件、點區段、UTF-8 百分比解碼與目錄基底，查詢字串與片段的值維持私有。已編碼的分隔符號、無效編碼、絕對、裝置或網路 URL、反斜線、不安全的名稱、控制字元、空的路徑元件，以及越出擷取根目錄的路徑走訪都會被拒絕，不受支援的基底絕不會退回到本機目錄。只有同一命名空間中精確且可用的成員才能提供目標；ASAR 成員使用其擷取結果的命名空間，包括明確關聯的封裝外檔案，位元組相同也不會取代 ASAR 的出現項。不做主機、副檔名、index、套件或基底名稱查找。獨立的 HTML 檔案或 Bun 資產沒有已擷取的目錄基底，但其符合條件的內嵌位元組仍可使用。

內嵌識別綁定文件出現項與設定、標籤位置、本文雜湊與原始碼類型，原始碼錨點把本文偏移加到儲存偏移上。內嵌識別既不授權原生移交，也不授權遞迴的 HTML 檢查。

## 內嵌模組檔案候選

`html-inline-module-file-candidates-v2` 重用本機 URL 與精確成員規則。符合條件的內嵌原始碼中的字面量靜態匯入、再匯出與動態匯入，使用其文件位置與之前的基底，並且原始碼必須已依指令碼記錄宣告的類型剖析。沒有符合條件的匯入對應時，裸名稱、絕對 URL、非字面量匯入與不受支援的本機 URL 都得不到目標，缺失或遠端的基底也不能退回到擷取根目錄。

上下文綁定 HTML 文件、指令碼出現項、原始碼與命名空間，因此不同文件或基底下位元組相同的內嵌原始碼保留不同的識別，並可能選中不同的檔案。透過 HTML 選中外部指令碼時，不會替該檔案自身的模組分析附加文件上下文，它仍維持 `admitted-relative-file-v1`。這些是檔案比較，帶有 `link_status: partial` 與 `runtime_base_verified: false`。沒有匯入對應時，`module_url_identity` 仍為 `not_modeled`，同一檔案的兩種 URL 寫法並不證明執行階段的模組識別相同：[HTML 模組解析器](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier)使用指令碼基底與匯入對應狀態，而本設定不重建這些。

## 已擷取的匯入對應候選

`import-map-url-evidence-v1` 在 C++ 中剖析已擷取的 JSON，並用內嵌、雜湊固定的 [Ada 4.0.0 原始碼](../../LICENSES/ada/README.md)正規化 URL。不會執行任何上游產生器、CLI、瀏覽器或 JavaScript 執行階段，且剖析器獨立於 JS 語法後端。

擁有者檢查頂層 `imports`、`scopes` 與 `integrity` 的物件形態。精確定義先於相符的前綴，最具體的作用域先於較不具體的作用域與頂層匯入。無效的位址成為阻斷項目，阻斷相符或前綴回溯會終止解析，且沒有後備。完整性宣告只做清點，不驗證取得或摘要；重複的已解碼 JSON 鍵、孤立代理項，以及在 URL 正規化後衝突的鍵會使該對應被拒絕，而不是去猜測已遺失的順序。

對 HTML 而言，每個一般上下文的對應都必須先於所有一般的經典指令碼或模組指令碼，對應依原始碼順序組合，先定義者優先。靠後或穿插的宣告會得到 `html_import_map_timing_unverified`，無效、外部或未關閉的對應不會悄然消失。這只是依原始碼順序得到的候選：DOM 建構、CSP、modulepreload、事件處理常式與動態插入都不會被重建。

對應的鍵與位址使用對應宣告之前的基底，而請求使用它自己指令碼的基底。絕對、網路或根相對的鍵或作用域，在真實來源未知的情況下可能遮蔽相對請求，因此會以 `html_import_map_origin_unverified` 拒絕關聯，這類對應位址也絕不會成為已擷取的檔案。只有另外通過可攜式已擷取檔案投影的 URL，才會取得 `module_url_candidate_id`；它依請求順序分配給每個不同的私有 URL，並綁定到其原始碼上下文，這類上下文會回報 `module_url_identity: capture_context_url_candidate`。這些識別不是瀏覽器的模組識別，也不會發布任何字串。外部原始碼的文件上下文、瀏覽器的合併歷程與完整的匯入閉包仍是後續工作。

## 介面

`neverd_web_html_analyze_json(session, revision, artifact_id)` 與 `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)` 沿用現有的帶長度 C ABI 與自有字串約定。記錄類別為 `scripts`、`bases` 與 `import_maps`。分頁包含識別、範圍、固定類別、存在旗標與候選製品 ID；在 `metadata-only-v1` 下，原始屬性、路徑、URL、本文文字、鍵、作用域、位址與完整性值絕不會出現。

工作處理序操作為 `web_html_analyze` 與 `web_html_records`，未知欄位會被拒絕。清點不需要 JS 剖析器，而剖析內嵌識別時則回傳 `capability_unavailable`。內嵌識別剖析之後，`source_modules_analyze` 與 `source_module_records` 會自動選用 HTML 設定，其 `link_context` 只攜帶識別與固定狀態，絕不含路徑或匯入對應文字。

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

這些索引僅作示範：先選擇已擷取製品或成員的序號，再選擇從零開始的指令碼記錄序號。`-source` 形式在同一工作階段中剖析一個符合條件的內嵌候選或精確的外部候選，`-` 表示不關聯封裝外資源，`-modules` 形式還會輸出模組摘要以及請求、匯入、匯出與屬性分頁。完成的部分比較回傳結束狀態 0，無法使用或已耗盡的分析回傳 1。

## 預算與驗證

主要的上限為：HTML 4 MiB、每個修訂版本 4 個快取文件、合計 10000 筆指令碼與 base 記錄、每個內嵌本文 1 MiB、記錄分頁 1–512。掃描失敗會丟棄全部宣告，連結預算失敗會丟棄全部連結但保留單獨受限的原始碼清點，內嵌模組連結、模組比較與匯入對應正規化各有自己的計費預算。清點無法使用或較早的預算失敗，絕不代表匯入對應不存在。這些是協作式的邏輯上限，而不是整個處理序的 CPU 或 RSS 保證，匯入替換會撤銷 HTML 記錄與衍生的內嵌識別。

C++ 測試對照固定版本的 JSON 檢查完整的具名字元參照表，並檢查語彙狀態、畸形輸入、真實的預算耗盡、本機 URL、基底選擇與匯入對應解析；SDK、CLI 與工作處理序案例涵蓋不可變擷取、私有輸出金絲雀值、封裝內與封裝外 ASAR 偏移、出現項隔離與快取失敗。建置設定的結果見[實作台帳](../web-analysis-implementation.md)。

這並不能證明完整的 Electron 進入點/匯入閉包、DOM 等價性、執行階段可達性，也不代表完成 #716。

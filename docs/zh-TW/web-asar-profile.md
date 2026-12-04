**語言**：[English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← 文件索引](README.md)

# ASAR 擷取設定

> 本頁是[英文指南](../web-asar-profile.md)的精簡版；精確的路徑策略留在英文指南中。

`asar-pickle-json-v1` 是一個離線、處理序內的 C++ 讀取器，只讀取明確選定的原始製品。其格式參考為 [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8)。與此佈局相容，並不能證明生產方的發行版本、Electron 身分或發行者的真實性。

## 受理與完整性

讀取器在解析之前會先檢查兩個 Pickle 標頭、邊界、對齊、零填充與 JSON 範圍。封裝內偏移量是相對於 `8 + headerSize` 的標準無號十進位數，檔案範圍的檢查不會溢位，非空的封裝內範圍不得重疊，未知的結構中繼資料與重複的 JSON 鍵會被拒絕。讀取任何成員內容之前都要先完成全部檢查，失敗時不發布任何擷取結果。

目錄、檔案與連結各有獨立的記錄。連結目標維持私有，絕不跟隨；輸入權限僅為中繼資料。成員路徑使用 `icu-77.1-nfc-casefold-portable-v1`（嚴格 UTF-8、可攜的路徑元件、NFC/完整大小寫摺疊/NFC 比較鍵，以及 Windows 裝置名稱規則）；比較鍵不會改寫證據，原始名稱始終是清單資料，絕不會成為輸出路徑。

SHA-256 完整性宣告是選用的。對受支援的演算法，整檔摘要與每個宣告的區塊都必須相符，格式錯誤的宣告會使擷取被拒絕。`verified_bytes` 代表與封存檔中的宣告一致，並非認證。

| 成員狀況 | 可用性 | 完整性狀態 |
|---|---|---|
| 位元組可讀，無宣告 | `available` | `missing` |
| 受支援的宣告相符 | `available` | `verified_bytes` |
| 受支援的宣告不一致 | `integrity_mismatch` | `mismatch` |
| 存在未知演算法，其餘位元組可用 | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| 未選定封裝外根目錄 | `unpacked_not_selected` | 宣告仍未驗證 |
| 缺失/型別錯誤/大小錯誤 | `missing_member` / `member_type_mismatch` / `size_mismatch` | 宣告仍未驗證 |
| 邏輯連結 | `link_not_followed` | 無可用內容 |
| 目錄 | `metadata_only` | 無可用內容 |

不可用的成員不會向原始碼、對應表或原生操作提供位元組。成功的中繼資料結果會以 `extraction_status:partial` 顯示它們的限制；`complete` 只涵蓋已宣告的成員，其中可能包含沒有完整性宣告的檔案。

## 封裝外關聯與使用者

封存檔及可選的封裝外目錄是同一個不可變快照中的不透明出現 ID。後端從不搜尋 `app.asar.unpacked`，也不會重新開啟主機路徑：依精確的相對名稱選取已擷取的項目，換一個目錄選擇就會得到不同的擷取識別。

封裝內成員是原始擷取緩衝區的不可變切片，封裝外成員參照選定的已擷取檔案；兩者都不會作為可執行檔寫出。原始碼、對應表與原生呼叫接收可用的 `member_id`，原始碼錨點對封裝內成員回報封存檔位元組範圍，對封裝外成員回報已擷取檔案的範圍。原始 ASAR 對應表成員在明確關聯之前維持 `unbound`。不會執行任何樣本或原生外掛。

## 介面與限制

C ABI 新增了 `neverd_web_asar_extract_json` 與 `neverd_web_asar_records_json`；工作處理序操作為 `web_asar_extract` 與 `web_asar_records`。一般輸出不包含成員名稱、連結目標與原始碼文字。

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

這些範例中的索引僅作示範：請使用 `inspect` 頁面中從零開始的位置，以及 ASAR 頁面中的 `member_index`；`-` 表示沒有封裝外關聯。獨立的 CLI 執行之間輸入必須保持不變；`asar-native-analyze` 還會要求現有的靜態原生分析流程。

| 資源 | 上限 |
|---|---:|
| 標頭 / JSON 深度 / JSON 節點數 / 單一字串 | 8 MiB / 64 / 200000 / 4 KiB |
| 宣告的成員數 / 目錄巢狀 | 10000 / 24 |
| 單一路徑 / 累計私有路徑（宣告加選定的封裝外索引） | 4 KiB / 8 MiB |
| 單一檔案 / 累計宣告的檔案位元組 | 256 MiB / 512 MiB |
| 完整性區塊大小 / 每個檔案的區塊數 | 8 MiB / 10000 |
| 快取的擷取結果 / 記錄頁項目數 | 4 / 512 |

這些上限疊加在擷取、原始碼、對應表與原生各項預算之上，絕不會提高那些預算。

`NEVERD_ENABLE_WEB_ASAR=ON` 需要原生 ICU4C 77.1（可用 `ICU_ROOT` 指向已備妥的安裝），執行階段需要 Unicode 16.0；缺少它們時，ASAR 會被回報為不可用，且沒有輔助程式後備。[Windows 產品](../web-windows-product.md)會封裝其經過驗證的 ICU 執行階段與授權聲明。

驗證範圍以及主機/發行邊界記錄在[支援矩陣](../web-support-matrix.md)中；[桌面配接器矩陣](../web-desktop-adapter-matrix.md)連結了 Electron、NW.js/VSIX、Tauri/Wails 與 CEF/WebView 的使用者。ASAR 擷取為檢查與後續分析提供不可變的成員，絕不會把整個應用程式目錄樹匯出到磁碟。

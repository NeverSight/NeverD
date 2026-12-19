**語言**：[English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← 文件索引](README.md)

# GUI 行程外掛

> 本頁是[英文指南](../gui-plugins.md)的精簡版，保留外掛管理員、資訊清單、行程通訊協定、工作生命週期、結果檢視與各項限制；原生 GUI 模組、快顯功能表設定、產生程式碼的匯入與範例逐步說明請見英文指南。

GUI 行程外掛不必把程式碼連結進 NeverD，就能為工作台新增外部命令。提供程式可以用任何實作了下述通訊協定的語言撰寫。工作台透過 [NPH](plugin-host.md) 執行提供程式，`neverd-plugin-host` CLI 使用的也是同一個宿主；引擎的 C++ 物件與 Qt 元件都不會跨越提供程式的邊界。它與[原生／Python 引擎外掛](plugins.md)彼此獨立。

## 外掛管理員與工作

選擇 **外掛 → 外掛管理員…**，再選擇 **匯入外掛…** 並選取資訊清單。管理員會列出已安裝的外掛及其版本、儲存的啟用設定與啟用狀態；選取一列可查看其穩定 ID、資訊清單路徑與診斷資訊。**停用** 會取消執行中與排隊中的工作並保留安裝，**啟用** 會繫結新的元件世代，**重試啟用** 會重新讀取修復後的資訊清單，**解除安裝** 會移除安裝記錄。讀取清單不會啟動提供程式行程。註冊資訊會在多次啟動之間保留，`--process-plugin`（或 `--plugin`）可在啟動時載入資訊清單。

**外掛工作與結果** 會重新開啟工作窗格。它預設隱藏，執行外掛命令時才會開啟。工作歷程依外掛名稱與穩定的外掛 ID 分組，**顯示記錄** 會顯示所選工作保留的記錄。

原生 GUI 外掛則可以在工作台內掛載自己的 Qt Widgets：匯入它的 `plugin.json`，選取後選擇 **啟用**。啟用會載入該模組，因此只應啟用你信任的模組。[GUI SDK 標頭檔](../../pluginsdk/gui/GuiPluginUi.h)宣告了 `neverd.gui-ui.v1` 合約；模組必須使用與工作台相同的 Qt、C++ 工具鏈、架構與建置組態來建置。

## 資訊清單 v1

根結構描述為 `neverd.gui-plugin.v1`：

| 欄位 | 約定 |
| --- | --- |
| `id`, `name`, `version` | 唯一的小寫 ID、顯示名稱、提供程式版本字串 |
| `program` | 絕對路徑的執行檔、相對於資訊清單的檔案，或匯入時在 PATH 中解析的執行檔名稱 |
| `arguments` | 明確的字串陣列，絕不是 shell 命令；工作目錄是資訊清單所在目錄 |
| `queries` | 宣告的子集，取自 `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` |
| `icon` | 選用的外掛群組圖示：`builtin:extensions`，或相對於資訊清單的本機檔案 |
| `actions` | 1–32 個項目，包含 `id,title,context`，另有選用的 `context_menu,icon,parameters,timeout_ms` |

動作的 `context` 為 `none`、`project`、`address` 或 `function`。動作會出現在「外掛」功能表與命令面板中，`context_menu:true` 還會把它們加入反組譯與程式碼的快顯功能表。動作 ID 會成為 `plugin.<plugin-id>:<action-id>`。參數欄位包含 `id,title,type,default`；型別有 `string`（最多 4096 個字元）、`boolean`、有界的 `integer` 與 `choice`（最多 32 個互不相同的字串）。

限制：資訊清單 64 KiB，已安裝外掛 16 個，引數或動作定義各 32 個，參數欄位 16 個，未完成的工作 8 個，記憶體中的歷程 64 列。

## 擷取的內容與查詢

`start.context` 帶有專案識別，並在可用時帶有目前位址、函式與選取的文字。提供程式以唯一的請求 ID 傳送已宣告的唯讀查詢，宿主依擷取的確切修訂版本把它們轉交給工作處理序（[工作處理序通訊協定](../../tools/neverd-worker/PROTOCOL.md)）。未宣告的操作會失敗，沒有註解、重新命名、修補或開啟命令，同時最多只能有 16 個未完成的查詢。工作階段或專案一旦變更，未完成的工作就會過期，其提供程式也會被停止。

## 行程通訊協定 v1

訊息由 4 位元組無號大端序長度加 UTF-8 JSON 組成，每個訊框最大 1 MiB。標準輸出只承載通訊協定訊息；診斷資訊請用 `log` 或 stderr。每則訊息都帶有 `protocol:1`。

1. 提供程式須在五秒內傳送 `{type:"hello",protocol:1}`，收到 `start` 之前不得開始任何工作。
2. 宿主傳送 `start`，其中包含 `task_id,action,context,parameters,output_dir`。
3. 提供程式可以傳送 `progress`、`log` 或 `query`；每則都帶有 `task_id`。
4. 提供程式只傳送一則 `result` 或 `error`，然後結束。只有在成功結束、訊框完整、工作階段歸屬仍然有效且產物檢查通過之後，結果才會發布。

| 訊息 | 除 `protocol,type,task_id` 外的欄位 |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`；計數為非負整數且 `done≤total`；總數未知時可省略 |
| `log` | `text`，最多 8192 個字元 |
| `query` | `id,operation,payload` |
| 宿主的 `query_reply` | `id,reply`，其中 reply 是工作處理序的回應信封 |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

一個工作最多可包含 10000 則訊息、16 MiB 通訊協定輸出，以及合計 64 KiB 的記錄與 stderr。預設的動作逾時為 60000 ms，資訊清單可選擇 100–3600000 ms。

## 工作與結果

工作依序執行：`queued → starting → running → succeeded/failed`，另有終止狀態 `cancelled`、`timed_out` 與 `stale`。第 1 版的取消會終止提供程式，在 Windows 上透過工作物件，在 Unix 上透過獨立的行程群組；沒有協作式取消訊息。關閉結果停駐窗格不會取消工作。

一個結果最多包含 16 個檢視：`text`（最長 262144 個字元的純文字）、`table`（最多 16 欄、512 列；按 Enter 或按兩下會跟隨選用的位址）與 `graph`（最多 128 個節點、512 條邊）。最多 16 個 `artifacts`，是 `{title,path,sha256}` 記錄，路徑相對於工作目錄。檔案最大 64 MiB，其位元組在發布與匯出前都會檢查，匯出會複製到新檔案並驗證其摘要。提供程式可以提供一個 `image_addition`，由使用者透過 **將程式碼匯入映像** 匯入；它透過[分析區段 API](analysis-sections.md) 套用。

## 開發與驗證

提供程式輔助程式與可執行的原始碼：[GUI SDK](../../pluginsdk/gui/README.md) 與 [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md)。

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

離屏測試無法證明真實桌面的鍵盤、螢幕閱讀器或平台封裝行為；這些需要另行驗證。

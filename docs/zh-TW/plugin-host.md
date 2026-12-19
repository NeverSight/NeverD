**語言**：[English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← 文件索引](README.md)

# NPH：NeverD 行程外掛宿主

> 本頁是[英文指南](../plugin-host.md)的精簡版，保留邊界、建置與測試命令、行程能力擴充、命令列與目前的限制；擁有者與租約規則、服務與事件的完整語意，以及內部測試清單請見英文指南。

NPH 是外部行程外掛的、不依賴 Qt 的擁有者與工作執行階段。`include/neverd/plugin` 中的 C++ 介面是宿主內部介面，不是穩定的二進位外掛 ABI，現有的原生外掛與內嵌 Python 引擎外掛仍使用各自的載入器。

## 邊界

| 目標 | 職責 | 相依性 |
| --- | --- | --- |
| `neverd_plugin_host` | 擁有者樹、分階段啟用、精確的註冊識別、呼叫租約、工作、行程管線與子行程關閉 | C++20、Threads 與作業系統行程 API |
| `neverd_plugin_protocol` | 資訊清單與參數驗證、動作分派、分訊框、產物與回條 | NPH、nlohmann JSON、作業系統加密程式庫（Linux 上為 OpenSSL Crypto） |

兩個程式庫都不會載入分析引擎、Qt 或 LLVM。二進位語意與專案修改仍由 SDK 與工作處理序負責。通訊協定驗證接受文字、表格與圖形檢視，以及產物與分析區段候選項；它不會把候選項安裝到輸入映像中。

工作在受理時擷取其專案內容、參數與設定。共用的解析器依外掛預設值、使用者偏好、專案設定檔與明確呼叫覆寫的順序依次套用，然後驗證完整的有效設定。行程提供程式交換有界的、帶長度前綴的 UTF-8 JSON 訊框，產物描述元把相對路徑與 SHA-256 摘要綁定到工作的輸出目錄。

## 建置與驗證

小型獨立建置可以在不載入引擎的情況下測試擁有者與工作：

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

獨立的 CLI 建置不會尋找 Qt，也不會建置分析引擎：

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## 服務與事件

`Services` 與 `Events` 是不依賴 Qt 的宿主登錄表，`HostServices` 為 GUI、CLI 與 Tools 呼叫端調適專案內容與現有的查詢操作。服務有穩定的 ID、精確的正整數主版本與一致性原則：`none`、`project` 或 `revision`。多個版本可以並存，解析絕不會退回到不同的主版本。內建的查詢對應為 `analysis.<query-name>@1`，例如 `analysis.functions` 與 `analysis.disasm`；`project.context@1` 是明確的目前狀態讀取，即使沒有載入輸入也能使用。

事件有 ID 與精確的主版本。內建事件來源均為版本 1，分別是 `project.context_changed`、`project.revision_changed`、`selection.changed`、`task.changed` 與 `plugin.installation_changed`。通知不提供持續性、重播或送達確認的約定。

### 行程能力擴充

現有的 v1 資訊清單接受選用的 `services` 與 `events` 宣告：

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

它們是對完整資訊清單的擴充，項目必須恰好包含 `id` 與 `version`。宣告只允許呼叫與訂閱，不授予作業系統沙箱權限。提供程式傳送帶有工作或請求 ID、操作與物件承載的 `type:host` 訊框，回應使用 `type:host_reply`。每個工作最多可持有 32 個有效的事件訂閱。

| 操作 | 承載 | 成功回覆的承載 |
| --- | --- | --- |
| `services.list` | `{}` | `services` 描述元與 `missing` 的已宣告版本 |
| `services.call` | `registration` 字串、`payload` 值 | 服務結果承載 |
| `events.list` | `{}` | `events` 描述元與 `missing` 的已宣告版本 |
| `events.subscribe` | `registration` 字串 | `subscription` 字串 |
| `events.unsubscribe` | `subscription` 字串 | 訂閱 ID 與 `active:false`；具冪等性 |

Python 的 `Task` 提供 `services()`、`service(id, version=1, **payload)`、`events()`、`subscribe(id, version=1)`、`next_event()` 與 `unsubscribe(id)`。獨立的 [Host Observer 範例](../../pluginsdk/common/examples/host-observer/README.md)示範了探索、內容讀取、事件投遞與匯出的報告。

## 命令列

準備 Workbench Explorer 範例，然後列出並執行它的動作：

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

標準輸出只有一筆 JSON 記錄；進度、診斷資訊與回條路徑輸出到 stderr。結束碼：0 表示成功，1 表示提供程式工作失敗或逾時，2 表示設定或啟動錯誤，130 表示取消。`--output` 必須是新目錄；省略時 CLI 會在 `neverd-plugin-results` 下建立一個。沒有工作處理序與輸入時，只有所需內容為 `none` 的動作才能執行。同一份資訊清單也能在 GUI 中使用，命令結構描述、參數與完成規則完全一致。

無介面管理安裝目錄的方式如下：

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

讀取目錄不會啟動任何提供程式，啟用失敗時會連同診斷資訊保存使用者要求的意圖，移除則保留提供程式檔案。`neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` 接受 JSON Lines 格式的 resolve、call、inspect、cancel 與 release 操作（見 [Tools](tools-layer.md)）；寫入專案需要 `--allow-project-writes` 與已宣告的命令。

## 目前的限制

本系列實作了外部行程外掛代管與不依賴模型的 Tools 程式庫。原生套件協商、LowIR、MedIR 與 HighIR 階段的註冊以及持續性的專案提供程式仍屬於另行進行的工作。工作台管理行程資訊清單（見 [GUI 行程外掛](gui-plugins.md)），尚不能探索 Tools 目錄。

NeverD Harness 和 `neverd-harness gateway --stdio` 使用同一個 Tools 程式庫。在 `neverd-harness-gui` 的[工具中心](harness-tools.md)新增行程外掛或 stdio MCP 伺服器後，需分別為 Harness 和外部用戶端授權。兩者都不會自動掃描專案或從工作台的工作窗格匯入外掛。

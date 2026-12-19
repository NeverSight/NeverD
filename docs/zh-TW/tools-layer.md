**語言**：[English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← 文件索引](README.md)

# Tools 層：與模型無關的外掛呼叫

> 本頁是[英文指南](../tools-layer.md)的精簡版，保留架構、註冊與呼叫規則、操作記錄、無介面通訊協定與驗證命令；延續呼叫、取消與關閉的詳細語意請見英文指南。

`neverd_tools` 是位於 NPH 之上的 C++20 程式庫。它會探索工具、凍結使用方的步驟、呼叫精確的動作註冊、保留操作記錄，並路由明確的後續呼叫。它不依賴 Qt、Harness、模型用戶端或分析引擎。`neverd-plugin-host tools` 和 `neverd-harness` 都使用此登錄表。

[Harness 工具中心與 MCP 閘道](harness-tools.md) — 集中設定本機 MCP 伺服器和程序外掛，分別授權 Harness 與外部用戶端

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## 已實作的能力

| 能力 | 目前實作 |
| --- | --- |
| 工具註冊 | NPH 擁有者資源與精確的動作權杖；啟用時一併發布全部註冊 |
| 探索 | 結構描述、已解析的預設值、所需服務、作用、無介面可用性與不可用原因 |
| 執行 | 同步或非同步動作、進度、檢查、協作式取消、已驗證的資料與產物 |
| 凍結的使用方步驟 | 精確的工具與動作世代、預設值、設定與專案內容 |
| 延續呼叫 | 明確的前序動作，加上已保留的成功父操作 |
| 去重 | 每個使用方工作階段、步驟與呼叫 ID 只對應一個存活的操作 |
| 外部提供程式 | 可選的 `tools.json` 目錄，參照一般資訊清單動作 |
| 專案配接器 | CLI 透過工作處理序讀取；明確啟用的重新命名命令使用修訂日誌 |

GUI 工作窗格尚無法探索 Tools 目錄，C++ 標頭是宿主程式庫介面，而不是凍結的原生外掛 ABI。

## 註冊與執行

[plugin/Actions.h](../../include/neverd/plugin/Actions.h)、[plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h)、[tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) 與 [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) 分別負責動作宣告、提供程式配接器、工具註冊表與不可分割的目錄安裝。

以 `Actions::add(owner, definition, handler, error)` 註冊處理常式，以 `ToolRegistry::add({toolId, actionToken, continuationOf}, error)` 註冊工具。元件啟用之前，使用方無法探索或呼叫其中的定義，`failActivation` 只會撤銷該元件自己的註冊。

`resolve(session, step, user, profile, error)` 會擷取一個不可變的工具集。NPH 解析器依序套用預設值 → 使用者偏好 → 專案參數 → 明確呼叫參數，並檢查每一層。行程輸入沿用現有 v1 的布林、整數、字串與選項欄位，不支援的輸出結構描述關鍵字會使註冊失敗。

`call(set, exactToolToken, callId, parameters, parentOperation, error)` 會在 NPH 叫用之前檢查目前原則、所需服務、擁有者與擷取的內容。原則是由使用方提供的函式，在解析時與受理時各檢查一次；宿主絕不會從外掛文字推斷模型的核准。權杖包含宿主身分，因此同名取代無法重新指向舊的工具集。所有變更與回呼都在 NPH 控制序列上執行，其他執行緒要透過它的分派器投遞完成通知。

## 操作與取消

- 索引鍵 `(consumer session, step ID, call ID)` 會在提供程式程式碼執行之前記錄。以相同資料重複該索引鍵會傳回現有操作，資料不同則傳回 `call_conflict`，新的索引鍵會啟動新的操作。
- 操作 ID 帶有全新的執行階段身分，每個無介面請求都必須重複它；找不到記錄時會傳回 `outcome_unknown`。任何不確定的寫入都不會自動重試。
- 延續呼叫需要來自同一使用方工作階段的成功父操作，且原始內容必須仍然相符，因此 r0 的報告在 r1 發生編輯後仍視為過期。
- 取消只是請求：在提供程式結束且已接受的命令回覆抵達之前，`cancelling` 一直維持非終態。被取消的行程仍可能有成功的重新命名回條，系統不會復原任何內容。
- 每個行程工作都有自己的命令游標，修訂衝突與持久提交仍以工作處理序為準。
- `ProcessActions::shutdown(done)` 是非同步的，因此在它完成之前，要讓 NPH 宿主、分派器與服務配接器保持存活。

## 外部外掛與無介面範例

獨立的 [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) 套件會檢查入口指令視窗，透過工作處理序的持久重新命名命令套用經過審閱的名稱，並透過全新的報告驗證已持久化的名稱。

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

範例呼叫端會啟用專案寫入，因此請使用可丟棄的輸入副本：專案名稱與歷程記錄會改變，而原始機器位元組維持不變。要嵌入其他呼叫端：

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

標準輸出的第一行是 `event:ready`，帶有 `runtime` 與 `context`。請在標準輸入傳送 JSON 行，每行都帶有 `id`、該 `runtime` 與 `op`：

| `op` | 其他請求欄位 | 結果 |
| --- | --- | --- |
| `resolve` | `session`、`step`，以及選用的 `user` 與 `profile` | `set`、`tools[]` 與 `context` |
| `plugins` | 無 | 已安裝的宣告、期望狀態與診斷資訊 |
| `call` | `set`、`registration`、`call_id`，以及選用的 `parameters` 與 `parent_operation` | `value` 中的操作快照 |
| `inspect` | `operation` | 已保留的快照，或未知 |
| `cancel` | `operation` | 已要求取消 |
| `release` | `set` | 工具集失效；操作保留 |

通知使用 `event:operation` 與 `value`，回覆會保留請求的 `id`。Ctrl+C 或標準輸入 EOF 會停止接收新輸入，並在清空已接受命令的同時取消提供程式。輸出目錄必須是新目錄，操作目錄包含已驗證的產物與以不可分割方式寫入的 `receipt.json`。提供程式仍使用分訊框的通訊協定 v1；只有行程動作配接器接受結果 `data` 或已宣告的 `command` 訊息，回覆使用 `command_reply`。

## 驗證

使用 [NPH 獨立建置設定](plugin-host.md)：

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` 使用真實引擎、複製的外部外掛、實際的重新命名回條以及重新開啟後的回讀，CTest 會在有真實工作處理序時註冊它。Windows 已驗證；Linux 與 macOS 的路徑仍需平台驗證。

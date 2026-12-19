**語言**：[English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← 文件索引](README.md)

# Harness 工具中心與 MCP 閘道

> [英文原文](../harness-tools.md)

在 Harness 登錄一次程式，每個外部 CLI 只需設定一個閘道入口，不必為每台 MCP 伺服器重複設定。**共用的是設定，不是處理程序或請求 ID。** 使用閘道時不需要一直開著 Qt 視窗。

## 新增工具來源

在 `neverd-harness-gui` 開啟**工作區設定 → 一般 → 工具中心**，或用 `--show-tool-center` 直接進入。選取本機執行檔，每個引數各填一欄，不加 shell 引號。程序外掛需要選取資訊清單和[工具目錄](tools-layer.md)。登錄時不會安裝套件或掃描專案。

新來源預設啟用，但雙方都沒有使用權限。視需要勾選 **NeverD Harness**（`agent`）、**外部用戶端**（`external`）或兩者，變更立即儲存。請先替換下例的實際路徑。文件伺服器開放給雙方，數學外掛則只供 Harness 使用：

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

Harness 資料目錄下的 `tools.json` 儲存來源與授權，並非外掛自己的工具目錄。若要隔離設定，請為桌面程式、管理命令和閘道指定相同的 `--data-dir`。授權以來源為單位；使用同一資料目錄的外部用戶端共用外部授權。

## 連接外部用戶端

在工具中心開啟**連接外部用戶端**。每列顯示用戶端的使用者設定路徑與註冊狀態，不測試即時連線。若在外部變更設定，請點選**重新整理**再次檢查。

在目標用戶端旁點選**連接**，然後重新啟動該用戶端。此操作只為目前使用者註冊一個 `neverd` 閘道，不會安裝 CLI、啟動工具或代替用戶端核准呼叫。例如，`codex exec` 仍可能需要額外核准。

- Codex CLI：寫入 `~/.codex/config.toml`（或 `$CODEX_HOME/config.toml`），用 `codex mcp get neverd` 檢查。
- Claude Code：寫入 `~/.claude.json`（或 `$CLAUDE_CONFIG_DIR/.claude.json`），不變更專案的 `.mcp.json`。用 `claude mcp get neverd` 檢查。

其他用戶端的預設使用者設定檔：

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

連接、測試連線和中斷連線都以該列顯示的路徑為準。若路徑變更，請重新整理後再確認。若 OpenCode 的 `opencode.json` 和 `opencode.jsonc` 同時存在，工具中心不會自行選擇。請用 `OPENCODE_CONFIG` 指定目標檔案的絕對路徑。

請讓 Qt 和用戶端使用相同的環境變數。工具中心不會改寫無效的設定檔（包括空白或含註解的 JSON）、符號連結指向的檔案或目錄，也不會拆開硬連結。重複連接會保留已停用的工具和核准規則。若 `neverd` 已指向其他位置，請另取名稱手動新增閘道。

只有工具中心註冊且未經變更的閘道才會顯示**中斷連線**。點選後，Harness 會重新讀取檔案，核對 `NEVERD_HARNESS_REGISTRATION` 標記、指令和資料目錄，只移除該用戶端的閘道。另一個用戶端、其他伺服器與工具授權均不變。請重新啟動剛中斷連線的用戶端。

手動新增或舊版註冊的項目沒有標記，即使指向相同閘道也會顯示為「已註冊 · 非代管」。自訂、停用或名稱衝突的項目也不會自動移除。只有在確認該項目並決定手動移除後，才使用 `codex mcp remove neverd` 或 `claude mcp remove --scope user neverd`。

### 備份歷程與還原預覽

**連接**、**中斷連線**或**還原**需要寫入時，Harness 會先備份整份設定檔，原先沒有檔案則記錄為「不存在」。每個註冊目標在 Harness 資料目錄下的 `client-backups` 預設保留最近 10 個版本，也能讀取舊版的單份備份。備份失敗就不寫入。重新整理、預覽、測試連線及未造成變更的操作都不會產生新版本。

點選用戶端旁的**備份歷程**，依時間與操作選擇版本，最新的排在最前面。每個版本記錄的是該操作**之前**的狀態。核對預覽中將新增（`+`）或移除（`-`）的 `neverd` 項目，再點選**還原**並重新啟動用戶端。預覽不顯示其他設定或環境變數。後來新增的伺服器和修改的偏好設定都會保留。如要復原還原操作，可選「還原前」。

若預覽後檔案又有變更，請重新整理並再次核對。如果閘道狀態已相符、項目受保護、檔案已手動刪除或備份無效，就不會寫入。只有復原最近一次操作且檔案未經修改時，才會逐位元組還原原檔，或刪除工具中心當時建立的檔案。

在**備份歷程**中將**保留份數**設為 1–50，點選**儲存**。若降低上限需要刪除舊版本，請先核對刪除份數再確認。**刪除此版本…**只刪除選取的備份，包括最後一份。**清理舊備份…**只保留最新一份，不變更保留上限。刪除無法復原。這些操作只管理目前註冊目標的備份，不變更用戶端設定，也不影響其他用戶端。若清單已變更，請重新核對。

**請妥善保管備份。** 設定檔可能含有認證資訊，Base64 編碼並非加密。請勿上傳備份或用它覆寫整份現有設定。

### 備份總覽

開啟**連接外部用戶端 → 備份總覽**，查看各用戶端目前註冊目標的備份份數、最近備份時間（本機時間）、保留上限及佔用空間。總計依索引與其中列出的封存檔大小計算，不含無關檔案及無法使用的註冊目標。即使沒有備份，保留原則仍可能佔用少量空間。

勾選用戶端或按**全選**。**設定上限…**可批次設定 1–50 份，首次備份前也能設定。**清理舊備份…**只保留每個所選用戶端的最新一份，不變更上限。預覽各項保留與刪除的份數及預計釋出的空間，再按**確認套用**。取消不會寫入。確認時會重新核對選取項目；若歷程有變更，請重新整理後再預覽。刪除無法復原，不會變更用戶端設定。

**批次還原。** 勾選用戶端，分別選擇歷史版本（預設為最新），按**預覽還原…**，一併核對各個 `neverd` 項目的增刪。沒有備份的用戶端不參與。取消可返回調整選擇。按**還原**後會逐項複查：若有衝突、狀態已相符，或預覽後設定檔或備份有變更，就略過該項，不影響其他用戶端。每次寫入前會儲存「還原前」版本，保留日後變更的其他設定。請核對結果，只重新啟動還原成功的用戶端。

**復原批次還原。** 開啟**還原紀錄**，依時間和用戶端選擇批次，按**預覽復原…**，一併核對 `neverd` 項目的反向差異。按**復原此批次**只會處理當時還原成功、尚未復原的用戶端。若有衝突、備份遺失、後續閘道操作或預覽後檔案變更，就略過該項，繼續處理其他用戶端。之後新增的伺服器和變更的偏好設定都會保留。解決衝突後，可再次預覽同一批次，重試剩餘項目。只需重新啟動這次復原成功的用戶端。

還原紀錄由新到舊保留最近 50 個實際產生變更的批次，只記錄操作結果等資訊，不儲存設定內容。刪除備份可能導致對應操作無法復原。此功能推出前的還原沒有批次紀錄，請使用個別用戶端的**備份歷程**。

**選擇性復原與中斷復原。** 預覽前，取消勾選要保留現狀的用戶端。只有當時還原成功且尚未復原的項目可以勾選。還原或復原中斷後，請重新啟動 Harness 並查看**還原記錄**。最近 50 個批次也可能包含中斷的操作。Harness 會比對待處理記錄、設定和備份，不會重新寫入用戶端設定。請手動核對未確認的結果；未執行的項目會略過。

**加密備份…** 需自行啟用。確認後會加密目前設定檔的既有備份，以及此 Harness 資料目錄日後的所有新備份。未啟用時仍可直接讀取舊備份。用戶端設定、操作記錄與其他設定檔的舊備份不在加密範圍內。請妥善保管系統認證和 `client-backups/protection` 檔案，遺失任一項都可能導致備份無法讀取。若已鎖定，請解鎖系統認證存放區後重新整理。轉換中斷後部分檔案可能仍是明文，點選**驗證加密…**即可繼續。金鑰無法使用時會停止寫入，不會改存明文備份。

啟用加密後，開啟**備份總覽 → 金鑰與移轉**。

- **建立復原金鑰**：趁還能存取備份時，將新的 `.ndkey` 檔案儲存在 Harness 資料目錄外，妥善保密並與備份分開存放。任何人同時取得兩者就能讀取備份。若遺失系統認證，請保留完整的保護檔，並使用對應金鑰**恢復存取**。若未事先建立復原金鑰，遺失系統認證後就無法補發金鑰解密。Windows 可直接輸入 `D:\Offline keys\recovery.ndkey` 這類本機路徑。請使用尚未存在的檔名，路徑中不要包含 `..`。
- **輪替加密金鑰**：重新加密受保護的歷史版本，並產生新的復原檔。若中斷，請保留新金鑰並選擇**繼續輪替**。先前匯出的備份仍須使用當時的金鑰。
- **匯出加密備份**：為目前的設定檔建立新的 `client-backups` 資料夾。請將整個資料夾與金鑰分開傳送。新電腦先啟用加密，再選擇**從其他裝置匯入**並預覽。已有歷史記錄的用戶端會略過。匯入只會以本機金鑰重新加密歷史版本，不會修改設定。還原時請另行預覽並確認，只會依本機路徑增刪受管理的 `neverd` 項目，遇到衝突會略過。

**跨系統移轉。** Harness 使用 macOS 鑰匙圈、Windows DPAPI 或 Linux Secret Service。在 macOS 上變更用戶端設定檔目錄時，請保留系統帳戶原有的 `HOME`。在 Linux 上，請確認目前桌面工作階段的 Secret Service 已啟動並解鎖。在 Windows 上，複製 `credentials` 目錄無法將解密權限轉給另一個帳戶。無論移轉方向，請使用匯出的加密備份及對應的 `.ndkey`，不要搬移系統認證。匯入後，若目的端還沒有復原金鑰，請另行建立。確認可以還原前請保留來源備份。

**驗證 GUI 還原流程。** 來源裝置的 `.ndkey` 只能解鎖對應的匯出檔，無法解鎖目標裝置的本機記錄。若要測試而不動到自己的設定，請執行 `gh workflow run harness-native-backups.yml --ref dev`。工作流程在三個系統上以暫時設定操作 `neverd-harness-gui`，建立備份、輪替金鑰，在系統認證遺失後重新啟動並恢復存取。六個跨系統方向都會先檢查匯入未變更現有設定，再另行預覽並確認還原。

**系統原生選擇器。** 在「金鑰與移轉」中，按一下「選擇金鑰檔案…」可指定新 `.ndkey` 的儲存位置，或開啟現有金鑰。按一下「選擇資料夾…」時，匯出請選上層目錄，匯入請選 `client-backups` 目錄本身。工作流程會核對填入的路徑，並檢查重新開啟選擇器後取消是否保留上次的選擇。測試必須使用 macOS 的 AppKit、Windows 的通用項目對話方塊或 Linux 的 GTK 3；改用 Qt Quick 選擇器不算通過。

**系統詢問是否取代金鑰檔案時**，按「取消」回到儲存視窗，改用尚未使用的檔名。即使確認取代，選擇器也只會回傳路徑。無論是建立復原金鑰或輪替加密金鑰，按「套用變更」時 Harness 都會拒絕覆寫，原金鑰保持不變。

**操作遭阻擋時。** 請確認金鑰與備份相符。儲存金鑰時請用尚未使用的檔名，匯出時請選擇可寫入且尚無 `client-backups` 的資料夾。GUI 測試會使用包含中文、空格、`#` 和字面值 `%23` 的檔名，以及超過 300 個字元的匯出路徑。測試會確認選錯金鑰後歷程仍鎖定，檔名重複或資料夾無法寫入時，既有檔案、備份歷程和用戶端設定均維持不變。

### 測試連線

在與目前閘道相符的用戶端旁點選**測試連線**。Harness 會啟動新的閘道，完成 MCP 交握並讀取 `tools/list`，顯示每個公開工具名稱與來源類型（MCP 伺服器或程序外掛程式）。只載入已啟用且允許外部存取的來源，不傳送模型提示詞或 `tools/call`。

結果會標示工具名稱是由用戶端、用戶端的 MCP 模組還是僅由閘道確認。Harness 會從 `PATH` 尋找用戶端，使用只包含這個閘道的暫時設定進行測試，不會安裝套件或複製您的認證資料。

- **Codex CLI、Claude Code、Grok Build、Cursor、GitHub Copilot CLI 和 Qwen Code** 直接回報工具名稱。Copilot 使用離線工作階段，Qwen 讀取本機 `/about` 指令的初始化事件。
- **OpenCode** 將備妥的工具清單交給暫時的本機介面，只回傳工具名稱。若未取得名稱，改用 `mcp list` 確認連線。
- **OMP（Oh My Pi）** 使用官方 MCP 模組。請確認 `PATH` 中有 `bun` 和 `omp`，且 `omp` 指向已安裝的 `@oh-my-pi/pi-coding-agent` 套件。只有獨立執行檔而沒有模組時，僅顯示閘道結果。
- **Gemini CLI** 使用 Node.js 及與 CLI 安裝在一起的 `@google/gemini-cli-core`。缺少模組時，`mcp list` 只驗證連線，不確認工具名稱。
- **VS Code** 會開啟暫時的視窗，使用獨立的設定檔和擴充功能目錄。Harness 只啟動 `neverd`，讀取 `vscode.lm.tools` 實際公布的工具名稱。需要相容的桌面版（`PATH` 中的 `code` 或 macOS 預設位置的應用程式）。可攜版也會使用獨立的暫存設定檔。
- **Kiro、Windsurf（Cascade）和 Claude Desktop**：在平常使用的用戶端重新整理 `neverd` 或重新啟動用戶端，保持連線後再次測試。對於工具中心註冊的閘道，Harness 會檢查是否有仍在線上的連線要求過與目前相同的 `tools/list`。VS Code 無法列舉時也會這樣檢查。不會讀取或複製登入資訊。這只能確認閘道送出的清單，**不代表**用戶端篩選或核准後的工具清單。找不到相符的連線時，僅顯示閘道結果。

**在桌面用戶端核對工具名稱。** 如需登入，請直接在用戶端完成。在 Kiro 的 MCP 伺服器面板、Windsurf 的 Cascade MCP 設定或 Claude Desktop 的連接器選單中展開 `neverd`，逐一比對工具中心列出的名稱與用戶端啟用狀態。例如，若 Harness 列出 `lab__stamp` 和 `math__square`，但用戶端停用了後者，則只計入 `lab__stamp`。若只能看到連線狀態或數量，工具名稱仍未驗證。請勿為了讓清單一致而變更權限。

暫時測試時，請在**啟動應用程式前**備份用戶端設定，使用獨立的設定檔，並確認實際使用的目錄。在 macOS 上，只修改 `HOME` 無法隔離 Claude Desktop。即使尚未登入，啟動時也可能改寫偏好設定。

無法驗證用戶端或驗證失敗時，介面會標示工具名稱來自閘道。若連線成功但清單為空，請檢查外部存取權後重新測試。實際工作階段仍受專案原則和用戶端核准設定限制。

### 手動設定

選取**連接外部用戶端 → 複製設定**。產生的設定包含實際的 CLI 路徑和資料目錄。支援 `mcpServers` 的用戶端使用預設資料目錄時，可寫成：

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

其他格式也使用相同的程式和引數陣列。切勿填入 `serve --stdio`，那是桌面端的私有通訊協定。[`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) 只提供 MCP 工具，不開放對話、專案操作、模型認證資訊或已連線的工作台工作階段，也不代理資源、提示範本或 HTTP。

## 一次呼叫如何到達工具

```text
neverd-harness-gui ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. 視窗透過既有連線呼叫 [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml)。桌面端與命令列共用 [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) 和 [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) 驗證設定並以不可分割的方式儲存。列出來源不會啟動程式，也不會顯示啟動引數。

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) 選出已啟用且授權給目前使用方的來源，註冊至該使用方的 [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp)。每個模型步驟或閘道連線透過 [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) 固定本次使用的註冊項目。例如，`docs` 伺服器的 `search` 對外名稱為 `docs__search`。名稱過長或含不相容字元時會加上摘要後綴，請使用實際列出的名稱。

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) 初始化程序，分頁讀取 `tools/list`，保留工具的輸入結構描述並轉送 `tools/call`。引數由提供者驗證。明確標記為破壞性或非唯讀的工具會被排除。獨立的 ND 配接器 [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) 仍負責檔案身分驗證及資源讀取。

4. 對於[程序外掛](plugin-host.md)，[`installProcessTools`](../../lib/tools/ProcessTools.cpp) 透過 [`ProcessActions`](../../lib/plugin/ProcessActions.cpp) 繫結動作。只開放可獨立執行、不需介面的 `read` 動作，且必須為 `context: "none"`、不依賴主機服務。傳回值 9 會包裝為 `{"data":9}`。取消操作由 NPH 處理；關閉一個用戶端只會清理它自己的工具程序。

## 授權與疑難排解

**只授權可信任的程式，別只看工具宣告。** 程式以目前使用者身分執行，不在沙箱內。沒有註解的 MCP 工具也可能可用。引數會儲存在本機，不要填入金鑰；結果可能進入模型輸入及對話記錄。

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **找不到工具：** 核對資料目錄、啟用狀態與授權。新增來源或授權後，啟動新的 Harness 工作或重新連線。撤銷授權、停用或變更設定項目後，即使舊清單仍顯示工具名稱，後續呼叫也會在重新檢查時遭拒。已開始的工作不會因此復原。

- **初始化失敗：** `doctor` 只檢查本機檔案和目錄標頭，不執行實際交握。修復或停用出錯的來源後重試。`remove` 只移除設定項目，不刪除程式檔案。

- **迴歸驗證：** 啟用測試並建置 CLI 與測試程式後，執行以下通訊協定、提供者和工作區測試，不需要付費模型。

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

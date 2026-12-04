**語言**：[English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← 文件索引](README.md)

# Electron 清單與原始碼證據

> 本頁是[英文指南](../web-electron-profile.md)的精簡版；路徑運算式規則與完整的預算表留在英文指南中。

這些是處理序內的 C++ 證據使用方，處理明確選定的已擷取製品與已解析的原始碼單元。它們是對 [ASAR 讀取器](web-asar-profile.md)的補充；不會認證 Electron 發行版，不推斷其執行階段版本，不執行應用程式程式碼，也不建構完整的應用程式圖。

## 清單進入點候選

`electron-40-package-entry-candidates-v1` 從原始檔案或可用的 ASAR 成員中讀取有界 JSON。`main` 缺失、為 null、false、零或空字串時，選用文件約定的 `index.js` 後備；非空字串視為一項宣告，其他型別的值維持不受支援。`.mjs`、`.cjs` 與 `type` 欄位只給出原始碼類型候選，絕不是經過驗證的執行階段模式。

清單的雜湊必須與其已擷取的出現項一致。進入路徑只與同一已擷取命名空間中、清單所在目錄下精確且可用的成員比較，其中 ASAR 成員使用擷取結果的虛擬命名空間，包括已關聯的封裝外檔案。不做副檔名、index 或套件查找，不退回到主機，也不遠端取得；含父層元件的路徑以及絕對、裝置或不安全路徑永遠不會授權另一次讀取。名稱、版本與產品名稱欄位只記錄是否存在；宣告了 Electron 相依項只是中繼資料，並不證明裝有特定執行階段；選擇結果會回報 `framework_evidence: caller_selected_profile`。

## 原始碼可見的邊界

`electron-static-boundaries-v1` 建立在共用的語法、繫結、模組與有限原始值擁有者之上，`javascript-module-origin-candidates-v2` 則提供語法層面的來源追溯：從 ESM 匯入與字面量 require 候選出發，經過未被寫入的初始設定式、解構與靜態成員存取。別名絕不能證明初始化、可達性、物件內容、getter 行為或執行階段函式值。被遮蔽的 require、被重新指派的繫結、可能的直接 eval、別名環、計算成員與跨程序傳播都不會憑空產生來源，僅憑原始碼中的名稱也無法確認某個 Electron API。

該使用方比對明確的 `electron`、`electron/main` 或 `electron/renderer` 模組語法（包括重新命名的匯入與 require 解構），分為四個固定類別：

- `BrowserWindow` 的建構、唯一宣告的 preload 選項，以及對已建構視窗的 `loadFile` / `loadURL` 呼叫；
- 已建構視窗的 `webContents.send` / `postMessage` 候選；
- `ipcMain` 的 handle/listen/移除，以及 `ipcRenderer` 的 invoke/send/listen/移除候選；
- `contextBridge.exposeInMainWorld` 與 `exposeInIsolatedWorld` 候選。

每個邊界都保留原始的節點與範圍、模組請求索引、分析 ID，以及建構、值與 API 節點，因此可以與模組頁、導覽、原始碼儲存錨點和已審閱的原始碼檢視關聯。通道、URL、路徑與公開的 API 鍵不屬於一般輸出，動態值維持明確。每份摘要都回報 `analysis_status: partial` 與 `runtime_targets_verified: false`：邊界數為零表示在此設定下沒有相符項，並不表示沒有 IPC，也不會給出任何關於權限、安全預設值、可利用性或執行階段訊息流的結論。

## 介面與預算

C API 新增了 `neverd_web_electron_manifest_analyze_json`、`neverd_web_electron_source_analyze_json` 與 `neverd_web_electron_source_records_json`；工作處理序操作使用相同的名稱，只是去掉 `neverd_` 前綴與 `_json` 後綴。未知欄位會被拒絕，結果使用精確的 Web 修訂版本與共用的 `metadata-only-v1` 策略；沒有 JavaScript 剖析器時清單分析仍然可用，而原始碼操作會回傳 `capability_unavailable`。

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

這些索引僅作示範：請選擇真實的已擷取製品、成員或 Bun 模組位置；`-` 表示不關聯 ASAR 的封裝外資源。過程中不會產生暫存的 JavaScript 檔案，不會執行外部可執行檔，也不會啟動目標。預算（例如清單 1 MiB、2000000 個分析步驟、10000 筆邊界記錄、每頁 1–512 筆）都是單次分析的上限，並不是對整個處理序記憶體或耗時的硬性保證。

## 明確的原始碼選擇與通道關聯

`electron-scoped-channel-candidates-v1` 接受一份已分析的清單以及 1–16 組明確選定的原始碼/證據，每個原始碼都是同一出現命名空間中、清單所在目錄下精確的已擷取成員。封裝外檔案與其 ASAR 出現項即使位元組相同，仍是不同的識別；分析器從不探索或匯入原始碼。私有的常數通道依精確的 UTF-16 相等性比較，其識別來自整個選定範圍與首次出現的序號。

結果會對 IPC 候選分組，並統計相容的配對（renderer invoke 與 main handle、renderer send 與 main listen、webContents send 與 renderer listen），但不會建構每一對。動態、缺失或非字串的引數保留未解析的端點，ContextBridge 的鍵不是 IPC 通道名稱。選項為 `{"schema_version":1,"source_ids":[...]}` 加上清單製品 ID，傳給 `neverd_web_electron_ipc_analyze_json` 與 `neverd_web_electron_ipc_records_json`，或工作處理序的 `web_electron_ipc_analyze` / `web_electron_ipc_records`。

所有結果都仍然是部分的：`scope_evidence` 為 `caller_selected_manifest_and_sources`，`selection_complete` 為 false，`runtime_routing_verified` / `process_roles_verified` 為 false。字串相等並不能證明這些呼叫會執行、所用 API 未被修改、兩端處於相容的處理序中，或訊息能到達作用中的處理常式。

## 已擷取的 preload 與轉譯處理序進入點候選

`electron-captured-entry-candidates-v1` 重用同一個受理擁有者。它需要已快取的清單與原始碼證據，但不需要 IPC 分析，只與已擷取命名空間中精確且可用的成員比較：不做基底名稱搜尋、副檔名後備、檔案系統查找、自動 HTML 分析或匯入閉包。

`javascript-captured-portable-path-candidates-v1` 負責私有的路徑運算式。其根為未被寫入的 CommonJS `__dirname`/`__filename`、`app.getAppPath()` 與 `import.meta.url`；簡單別名、字串串接、範本、原生 `path`/`node:path` 的 join、resolve、normalize 與 dirname 呼叫，以及 `url`/`node:url` 的 fileURLToPath 與 URL 建構函式，在虛擬的已擷取根命名空間中遵循有限規則。外部絕對字面量、未知的工作目錄、越出根目錄、不安全的路徑元件、動態查找、直接 eval 與跨程序結果都會被拒絕，查詢字串、片段與絕對 URL 參照不在此設定範圍內。

進入點會連結到邊界、路徑根與操作，並帶有固定的拒絕原因或精確成員狀態，但路徑與 URL 絕不會出現在輸出中。相關操作為 `neverd_web_electron_entries_analyze_json`、`neverd_web_electron_entry_records_json`、`web_electron_entries_analyze` 與 `web_electron_entry_records`。摘要仍是部分的，其中 `runtime_entries_verified`、`runtime_path_bases_verified` 與 `selection_complete` 為 false，且 `html_analysis: not_analyzed`。

## 邊界與相關配接器

獨立的 [HTML 設定](web-html-profile.md)檢查明確選定的 HTML 與指令碼候選，進入點關聯不會建構完整的 HTML 或匯入閉包。執行階段的通道路由、通用包裝器與資料流、發行版認證以及執行階段版本驗證仍未納入驗證範圍。NW.js/VSIX、Tauri/Wails 與 CEF/WebView 各有自己的[桌面配接器設定](../web-desktop-adapter-matrix.md)；已執行的驗證記錄在[台帳](../web-analysis-implementation.md)中，整個議題的驗收則記錄在[驗收稽核](../web-epic-acceptance.md)中。

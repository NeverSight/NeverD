**語言**：[English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← 文件索引](README.md)

# 向目前分析映像新增程式碼或資料

> 本頁是[英文指南](../analysis-sections.md)的精簡版，保留模型、工作台流程、C ABI 及其範例、限制、工作處理序操作、CLI 與驗證命令；清單回歸的詳細記錄以及快取與持久化的細節請見英文指南。

分析區段會把呼叫端提供的位元組對應到已載入的原生映像中。它們重用 `BinaryImage` 的區段、節與符號，再沿用現有的解碼器、函式分析與 LowIR → MedIR → HighIR → HighC 管線，因此原始匯入、符號與全域變數仍在同一個映像裡。新增這些區段不涉及 LLVM IR 轉換，也不需要新的反編譯器。

這是一項分析資料庫操作：它不會改寫 PE/ELF/Mach-O 標頭、修補原始函式、重新定位所提供的機器碼，也不會匯出可執行的修改後二進位檔。產生方必須依請求的虛擬位址編碼位元組，包括 PC 相對的參照；`source_address` 只記錄宣告的來源，並不證明與來源函式等價。

## 工作台

開啟原生二進位檔，選擇 **編輯 → 新增分析區段…**。選取一個原始二進位檔，輸入未使用的十六進位虛擬位址、區段名稱與權限（`r`、`rw`、`rx` 或 `rwx`），還可以宣告一個涵蓋這些位元組的函式。成功後工作台會跳轉到該處，一般的函式清單、反組譯、CFG 與 F5 虛擬碼檢視都可正常使用。驗證失敗時對話方塊會保持開啟並顯示引擎診斷資訊；較舊的引擎會停用該操作，唯讀專案則不能新增或移除區段。

**儲存** 會把位元組與宣告寫入 `<input>.neverd/analysis-sections.json`，並綁定原始輸入的 SHA-256；**檔案 → 打包資料庫** 會把這個附屬檔案一併放進 `.nddb`。開啟輸入檔或專案時會還原已儲存的區段，雜湊不符或區段格式錯誤則會使開啟失敗，且不會取代目前的工作階段。輸入位元組維持不變，**重新載入輸入檔案** 會捨棄未儲存的新增內容。

## 公開 C ABI

宣告位於 `include/neverd/sdk/NeverDCAPISession.h`，並由 `NeverDCAPI.h` 包含：

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

新增與移除 **成功時回傳 1，失敗時回傳 0**；失敗後請讀取 `neverd_last_error()`，並以 `neverd_free_string()` 釋放回傳的字串。位元組指標只在呼叫期間借用，對同一工作階段的呼叫必須像其他映像編輯一樣序列化。一次新增會以不可分割的方式宣告一個區段以及其中任意數量的函式。已載入 x64 工作階段的範例：

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

請選用映像中實際未被占用的位址，資料區段則省略 `functions`。大小是正的位元組數，而位址、位移與來源位址是 **十六進位字串**，這樣 64 位元值經過 JSON 也不會遺失。函式範圍必須落在所提供的資料之內，且不得與其他宣告重疊。

查詢回傳 `schema: "neverd.analysis-sections.v1"` 與一個 `sections` 陣列；每個區段會多出 `size`，非零的 `include_data` 還會加入 `data_hex` 與根部的 `sample_sha256`。把匯出的描述傳給新增操作之前，請先移除 `size` 與 `data_hex`，並另行傳入解碼後的位元組。`neverd_analysis_sections_import_json()` 會驗證完整的匯出及其來源 SHA-256，然後以不可分割的方式取代目前的區段；後面某個區段格式錯誤時，即時映像維持不變。C ABI 從不讀寫附屬檔案，因此持久化由呼叫端或工作處理序明確負責。

## 驗證與限制

驗證涵蓋與已對應區段和節的名稱及範圍衝突、位址溢位與目標位元寬度、權限字串、符號衝突、函式範圍，以及第一個指令能否解碼；AArch64 的進入點需要 4 位元組對齊。支援的架構是 **x86、x64 與 AArch64**，其他架構會明確失敗。通過驗證的函式仍可能在之後遇到不受支援的語意，一般分析會透過現有的錯誤回報它們。

每個工作階段最多允許 128 次新增、64 MiB 已具體化位元組與 4096 個已宣告函式，沒有隱含的零填充，也沒有原始檔案位移。移除僅限於透過此 API 建立的區段。區段查詢會為這些位元組單獨回報 `materialized_sz`，與 `file_sz: 0` 無關，因此清單使用方能區分新增的程式碼或資料與未初始化的儲存空間。成功的編輯會使管線、探索、字串與搜尋快取失效，驗證失敗則不會發布任何映像變更。與某個區段衝突的 PDB、DWARF 或 MAP 檔案會被拒絕，並保持工作階段不變。

## 工作處理序與 GUI 整合

工作處理序提供三個操作：

| 操作 | 承載 | 結果 |
| --- | --- | --- |
| `analysis_sections` | `{}` | 帶版本的區段描述，不含位元組 |
| `analysis_section_add` | 描述，外加恰好一個 `path` 或 `data_hex` | 更新後的中繼資料 |
| `analysis_section_remove` | `{"name":".recovered"}` | 更新後的中繼資料 |

`path` 是原始位元組的 UTF-8 路徑，大小可達工作階段上限且不經過 IPC；內嵌十六進位仍受現有 8 MiB 訊框上限限制。批次函式使用與 C ABI 相同的 `functions` 陣列。新增與移除需要寫入工作階段，並發布一個修訂；被拒絕的請求不會改變修訂。`metadata.analysis_sections_supported` 回報引擎是否支援，因此較舊的引擎仍可使用原有的瀏覽操作。GUI 端的呼叫端使用 `Session::addAnalysisSection()` 與 `Session::removeAnalysisSection()`。

背景分析快照會把目前的新增內容（包括未儲存的程式碼）以十六進位形式放在一個工作處理序訊框裡，帶入唯讀的分析工作處理序；對訊框來說過大的新增內容會在編碼任何位元組之前，以 `budget_exceeded` 使背景分析失敗。

## CLI

獨立 CLI 與工作台使用相同的程式庫與附屬檔案：

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` 就是上文所示的 `neverd.analysis-section.v1` 描述。不帶編輯旗標時，命令會列出已有的新增內容；新增需要同時提供描述與原始位元組檔案，新增與移除互斥。成功的編輯會以不可分割的方式發布輸入檔的附屬檔案，失敗的編輯則保持已儲存狀態不變。

CLI 會在還原已儲存狀態 **之前** 取得專案寫入鎖，因此當 GUI 或工作處理序持有該租約時，它會拒絕編輯；讀取命令不需要租約。既有的 `.nddb` 仍是它自己的已儲存快照，此命令既不建立也不編輯它。

## 驗證命令

`NeverDWorkerAnalysisSections` 直接並透過 IPC 測試真實的共用程式庫，`NeverDGuiAnalysisSections` 針對真實的工作處理序驅動正式的新增區段對話方塊，`NeverDAnalysisSectionsCLI` 則在 PE32、PE64 與 ELF（x64 與 AArch64）上執行真實的新增、列出與移除子處理序。

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```

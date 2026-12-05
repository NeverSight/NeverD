**語言**：[English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← 文件索引](README.md)

# 函式庫識別與原始碼檢視

> 本頁是[英文指南](../library-recognition.md)的精簡版；各測試樣本的細節與摺疊的邊界情況留在英文指南中。

函式庫特徵套件會為既有的函式與指令附上證據，在 HighC 與 LLVMC 中提供可讀的識別與可還原的原始碼摺疊。識別不會取代函式本體，不會為行內操作引入被呼叫函式，不會變更呼叫引數，也不會授權改寫二進位檔。

## 支援的設定

固定版本的 `signatures/features` 目錄樹含有 59 條規則；其涵蓋表（`signatures/features/COVERAGE.md`）、清單與封存的編譯器輸出記錄了來源、雜湊、工具集與設定。

| 設定 | 操作（規則數） |
| --- | --- |
| libc++ `cc7be199`、Clang 22.1.6、arm64 Mach-O、C++17、O2 | `basic_string<char/wchar_t>` 與 `vector<uint32_t/uint64_t>` 的 size、empty、data、capacity（16 條） |
| MSVC STL 14.44.35207、x64 PE/COFF、`/MT`、C++17、O2 | 相同的字串與 vector 存取器（16 條） |
| MSVC 設定上的 ATL/MFC 字串，`StrTraitATL<ChTraitsCRT>` | 建構、複製、指派、GetBuffer、ReleaseBuffer（10 條整函式位元組規則）；length、empty、data（6 條運算式規則） |
| MSVC 設定上的 ATL COM，`CComPtr<IUnknown>` | 建構、複製、指派、釋放、解構（6 條） |
| musl 1.2.5、Clang 22.1.6、x64 ELF | memcpy、memmove、memset、memcmp、strlen（5 條整函式位元組規則） |

每條規則都需要獨立證據：成員符號或經過驗證的接收者型別，加上佈局與資料流（STL、ATL/MFC 字串）；接收者身分，加上虛擬函式槽位、守衛條件、儲存指令與 AddRef/Release 的順序（COM）；或經過完整檢查的位元組模式（libc）。CString 與 libc 規則只宣告整函式涵蓋。

光憑 C++ 建構函式、解構函式與指派運算子的名稱，無法判定屬於哪個函式庫；原始碼修訂版本標明的是規則的來源，而不是建置目標時所用的版本。其他佈局、配置器或特徵類別、`vector<bool>`、除錯或強化設定、其他架構、LTO，以及缺少獨立接收者身分、已移除符號的相似結構，都維持未分類。

## 載入與檢視

使用單一特徵檔，或從簽章目錄樹自動選取：

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` 回傳 `schema_version:1` 與一個 C 原始碼頁陣列。它需要 `--func` 並使用預設的 C 語言（可加 `--llvm`），不能與 `--no-opt` 或去虛擬化合用。上限：每頁 2 MiB、每個函式 32 MiB、CLI 的 JSON 結果 64 MiB，超出即報錯。

在工作台中開啟二進位檔，選擇 **檔案 → 載入檔案 → FLIRT 簽章檔案...**，再選取 `.json` 特徵套件或 `.pat` 檔案。在 C 與 LLVMC 窗格中，**摺疊程式庫程式碼** 開關會把每個已識別的函式庫操作顯示為單行摘要；按一下摘要或按數字鍵台的 + 即可還原其原始碼。複製與匯出一律保留完整原始碼。載入另一個套件會使分析與摺疊狀態失效，被拒絕的套件則保留先前有效的快照。

## 識別與對應約定

工作階段會把原始名稱、連結名稱、顯示名稱與輸出的 C 識別字分開保存。優先順序依序為使用者命名，然後是除錯資訊、符號、匯入/匯出與連結器 MAP 資料；只有在沒有權威名稱時，唯一的整函式相符結果才會成為顯示名稱。識別不會產生 STL 型別庫，因此帶有 PDB 資訊的檢視即使引用 `vector` 或 `basic_string` 這類外部記錄型別，本身仍無法單獨編譯。

`neverd_resolve_addr` 提供選用的 `display_name`、`linkage_name`、名稱與顯示的來源、`recognition_state` 與 `library_annotations`；函式清單、交叉參照、呼叫圖與原始碼頁共用這個識別。分析前的查詢回傳 `pending`，而不是「無相符」。

`neverd_ir_view_json` 為 C 頁面加入 `function_identity` 與 `library_regions`。每個區域帶有範圍（`whole-function`、`inline-expression`、`inline-region` 或 `call-site`）、原始出現位置、規則/設定/證據的雜湊，以及 UTF-8 位元組範圍；呼叫點區域另帶有原始的 `callee` 位址與 `callee_identity`。C ABI 結構沒有增長，現有用戶端可以忽略這些選用欄位。請參閱[工作處理序通訊協定](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping)。

識別與可摺疊是兩個獨立的結果。摺疊要求每個保留的出現位置都完整對應到實際輸出的原始碼，且帶標記的輸出必須與一般 C 逐位元組一致，才會發布任何範圍；已刪除或有歧義的觀測維持未知，重疊的區域維持展開，除非已證明的外層操作擁有巢狀摺疊。例外處理不在宣告範圍內：未知的清理目標、不完整的中繼資料與不支援的例外路徑，都不能證明 COM 策略。

## 驗證

依[測試指南](testing.md)的說明建置並執行 `NeverDLibraryRecognitionTests` 與 `NeverDSessionCAPITests`。它們使用特徵儲存庫的原始編譯器輸出，涵蓋全部五種設定、近似但不相符的情形、衝突、命名優先順序與可還原的原始碼對應。[使用方回條](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md)記錄了所測引擎的修訂版本、確切數量、基準失敗與略過的涵蓋範圍；設定矩陣通過，並不代表整個儲存庫的測試彙總全數通過，也不代表支援未經測試的執行階段設定。

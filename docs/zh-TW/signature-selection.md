**語言**：[English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← 文件索引](README.md)

# 自動簽章選擇

> 本頁是[英文指南](../signature-selection.md)的精簡版，保留選擇步驟、依據表、報告欄位和測試入口；各個內建函式庫的取捨依據留在英文指南中。

`neverd sigs INPUT --auto --sig-base signatures` 會在開啟、解析或對應快取項目之前選出模式檔案。SDK 與 GUI 使用同一套 `SignatureDB` 選擇邏輯。明確指定的 `--sig-file` 與 `--sig-dir` 載入維持呼叫端所選的內容。目錄選擇涵蓋一般的 `.pat` 與 NeverD 的 `.npat` 模式，兩者共用函式庫名稱主幹與編號分卷。`.npat` 檔案帶有明確的情境限制，舊版讀取器會忽略這些檔案，只保留一般簽章包。

工作台預設不在開啟檔案時自動套用簽章。啟用後，優先使用程式旁的 `signature/` 目錄；該處的懸空符號連結視為缺失。若未找到，則依次嘗試 `NEVERD_SIGNATURE_DIR`，只有以憑證簽署的 macOS 發行版才會繼續查找使用者資料目錄（macOS 為 `~/Library/Application Support/NeverD/signature`，若存在也會使用 `/Library/Application Support/NeverD/signature`）。CLI 的 `--auto` 在 `neverd` 旁的 `signature/` 與舊版 `signatures/` 之後使用同一後援；`--sig-base` 覆寫搜尋。後援目錄須包含 `pe`、`elf`、`macho` 和 `features`。macOS 發行包不再內建簽章樹。`neverd sigs --fetch` 查詢 NeverSight/NeverD 的 GitHub Releases，下載最新的 `*-signatures.tar.xz`（含每日 nightly 預發行），在該發行提供時核對 `SHA256SUMS`，並安裝到程式旁的 `signature/`（macOS 上在 `.app` 旁）。只有以憑證簽署的 macOS 發行版才寫入使用者的 Application Support。工作台在找不到本機樹時提供同樣的下載。`NEVERD_SIGNATURE_URL` 和 `NEVERD_SIGNATURE_TAG` 可固定某一封存。`NEVERD_SIGNATURE_SUMS_URL`、`NEVERD_SIGNATURE_SHA256` 和 `NEVERD_SIGNATURE_RELEASES_API_URL` 可覆寫測試用的校驗清單與發行查詢。若無法讀取發行清單，則回退到 `v<version>` 發行上的 `neverd-<version>-signatures.tar.xz`。離線使用者也可自行解壓到該目錄。已辨識的 Linux 核心使用獨立的 `linux-kernel` 簽章樹；壓縮的 x86 開機映像需先解壓縮。

## 選擇步驟

1. 映像格式、架構與指標寬度決定現有的 `pe`、`elf` 或 `macho` 樹狀目錄。
2. `loader/ImageProfile` 利用載入器已保留的中繼資料，判定映像宣告的作業系統、執行領域與 C 執行階段。`sigs/SignatureScopes.def` 描述已審核的內建函式庫。只有當某個已知的映像維度與檔案記錄的範圍相矛盾時，才會略過該檔案。
3. 校驗和有效的 PE Rich 標頭會選出現有的 `vs<year>` 發行版檔案；若該發行版不可用，則保留與平台相容的候選。同一個函式庫的各分卷共用其選擇結果。

| 映像 | 使用的依據 |
| --- | --- |
| Windows 使用者程式 | GUI/主控台子系統，或使用者執行階段匯入 |
| Windows 核心/驅動程式 | Native 子系統加系統映像旗標，或核心提供者匯入 |
| Windows CE / UEFI | 各自獨立的 PE 子系統 |
| Android 原生映像 | Android 識別註記，或確切的 Android 連結器路徑 |
| Linux / FreeBSD | 明確的 OS ABI、GNU/FreeBSD ABI 註記，或可辨識的執行階段 |
| glibc / musl | 可辨識的直譯器；glibc 也可由 `libc.so.6` 指明 |
| Linux 核心模組 | 帶模組描述元與以 `vermagic` 記錄結尾的 ELF 可重定位目的檔 |
| macOS / iOS / 模擬器 | Mach-O 建置平台，或受支援的舊式最低版本命令 |
| Apple 核心擴充 | Mach-O `MH_KEXT_BUNDLE` 檔案類型 |

## 分類的限制

- 僅憑 PE native 子系統無法區分驅動程式與原生使用者行程，僅憑 System V ELF 也無法確定 Linux、glibc 或使用者模式。因此一般目的檔、無標記的靜態映像或已剝除符號的核心可能維持未知。中繼資料彼此衝突時，候選全數保留。
- 檔名與位址啟發式都不提供平台依據。分類描述的是建置目標，並不證明目前的 CPU 特權層級，也不授權執行。`user`/`kernel` 對應 x86 上預期的 ring 3/ring 0 區分，不把 ring 術語套用到 ARM。
- WDK 與 Windows SDK 套件把平台相關程式碼與通用輔助函式混在一起，WDK 還包含使用者模式函式庫，所以它們的彙總檔案沒有核心/使用者排除規則。通用的 MSVC、Intel math、Watcom 與 libgcc 輔助函式不會因為映像使用其他編譯器或屬於核心而被捨棄。
- GCC/Clang 的產生器字串無法標示每個靜態連結函式庫的版本，因此絕不會據此選定確切的執行階段發行版。未知的函式庫名稱維持可選；新增範圍必須審閱該內建函式庫的實際內容，而不是只看檔名前綴。
- Linux 與 Android 同屬一個核心家族。執行階段依據用來區分 bionic、glibc 與 musl 套件，通用的 libgcc 輔助函式則維持可選。僅憑 Linux ABI 註記，無法判斷映像使用的是哪種使用者環境。

選擇只是[簽章品質與效能約定（英文）](../signature-quality.md)的一部分：新增簽章包需要有實測的淨涵蓋率、最終名稱準確率，以及執行時間與記憶體比較，而不只是記錄更多。

## 報告

`neverd info INPUT --json` 會回報 `target_profile`，包括依據、衝突與可用的 Visual Studio 年份；文字檢視顯示系統、領域與執行階段。自動載入後，工作階段的標頭 JSON 還會回報 `signature_selection`，給出可用、已選與已略過的檔案數；文字 `sigs` 指令同樣顯示這些數量，其 JSON 比對陣列契約不變。載入失敗會保留原有資料庫及其選擇統計，手動變更成功後則會清除這些統計。

## 測試

`NeverDSignatureTests` 涵蓋未知與衝突的輸入、混合的 WDK 內容、分卷包、不可用的 MSVC 發行版、自訂名稱、Linux 模組中繼資料，以及真實的 PE/ELF/Mach-O 標頭讀取器。一個刻意損壞且被排除的模式用來證明：選擇發生在模式 I/O 之前。畸形或重複的 `PT_INTERP` 記錄會在 ELF 載入器中失敗。`NeverDSessionSignatureProfileTests` 從真實的 PE 標頭出發，經過自動選擇、JSON 報告與手動載入重設，演練公開 SDK。

格式參考：[Microsoft PE 規範](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)、[Linux 模組讀取器](https://github.com/torvalds/linux/blob/master/kernel/module/main.c)與 [Apple Mach-O 宣告](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h)。

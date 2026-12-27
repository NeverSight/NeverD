**語言**：[English](../python-recovery.md) | [简体中文](../zh-CN/python-recovery.md) | [繁體中文](python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](../ko/python-recovery.md) | [Français](../fr/python-recovery.md) | [Deutsch](../de/python-recovery.md) | [Español](../es/python-recovery.md) | [Italiano](../it/python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← 文件索引](README.md)

# Python 產物還原

直接將檔案拖進[工作台](gui.md)，即可比對原始碼與原始指令。

> 本頁是[英文指南](../python-recovery.md)的精簡版，保留指令、支援的輸入、CPython 版本表、報告欄位與限制，以及驗證指令；各測試樣本的涵蓋細節請見英文指南。

使用 **命令選擇區 → 還原 Python 原始碼…** 或 `neverd python` 檢查單一檔案或 PyInstaller 目錄。兩者使用同一個離線 C++ 讀取器，產生同一份 `language-recovery-v1` 報告。讀取器把程式碼物件當作資料處理，因此還原過程不需要 Python 直譯器或封裝工具。

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

元件 ID 從清單中讀取；函式 ID 屬於所選元件或進入點指令碼的報告。預設的套件檢視會顯示進入點指令碼，並選取執行順序中的最後一個指令碼。選取某個模組可要求它自己的函式；選取某條指令，則在有重建行時跳到該行。**證據** 提供與 JSON 相同的診斷與對應資訊。複製與匯出原始碼作用於所選函式，匯出報告包含本次要求的完整清單，所有檔案匯出都要求使用新路徑。按 Ctrl+C 或 **取消** 可停止工作。

只要所要求的函式本體可用，Python 原始碼匯出就會成功；對於完整的原始碼、反組譯與清單報告，JSON 匯出同樣成功。部分完成或失敗的工作也會寫出診斷 JSON 並回傳非零狀態。原生指令會在重新核對所選位元組的 SHA-256 後匯出它們，開啟一般的原生分析工作階段，並印出其中發現的函式；**在原生程式分析中開啟…** 會在工作台中開啟檔案之前執行同樣的身分核對。

## 輸入

| 檔案 | 依據與結果 |
| --- | --- |
| 原始 `.py` | `extracted_source`。匯出保留原始位元組，包括 BOM 與換行字元。UTF-8、ASCII 與 Latin-1 有文字檢視；其他編碼保留可匯出的位元組與一則顯示診斷。 |
| `.pyc` | 魔數決定程式碼物件、運算碼與行表的結構，時間戳記或雜湊標頭保留各自的欄位。判斷原始檔是否仍是最新，需要對應的原始檔案。 |
| 原始 marshal 程式碼 | `.marshal` 檔案需要明確指定經過驗證的 CPython 設定檔。封裝後的程式碼從外層 cookie 或 PYZ 魔數取得版本，證據衝突時給出診斷。 |
| PyInstaller onefile、onedir、CArchive 與 PYZ | 展開 zlib 成員之前，先驗證成員名稱、範圍與重疊。清單涵蓋進入點指令碼、模組、套件、資料與原生映像；外部相依項目保留各自的套件名稱與成員名稱，未解析的項目標為 `missing_member`。 |
| Cython、Nuitka 與其他原生映像 | 有效的 Mach-O、ELF 與 PE 物件會交給原生後端處理，`PyInit_` 符號標示擴充模組的證據。已移除符號的映像可能只保留原生格式。 |
| Ren’Py | `renpy` 設定檔接受帶有版本證據的受支援 Python 原始碼、磁碟位元組碼與 PyInstaller 成員。Ren’Py 指令碼容器（`.rpyc`）不受支援。 |

## CPython 版本對照表

每一列都使用由所記錄的 CPython 直譯器產生的位元組碼檔案。測試樣本包含一個模組、兩個巢狀的程式碼物件、算術運算與一個條件分支；編譯器反組譯提供獨立的位元組位移與助憶符，在同一直譯器上執行還原出的模組，則檢查兩個分支與函式結果。魔數標示磁碟結構，多個修補版本可以共用同一個魔數。

| CPython | 測試用產生端 | 魔數位元組（依檔案中的順序） |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1 與 1.2 的磁碟簽章與指令結構相同：自動偵測會同時回報兩個候選，明確指定設定檔則選中所記錄的產生端。CPython 0.9.8 省略了程式碼名稱，所以函式名稱取自已證明的外層指派。
- 巢狀函式可以單獨選取，它們的報告會說明參數預設值來自外層函式繫結，還是只能得到程式碼物件的參數名稱。缺少運算元、不支援的指令或未能證明的清理區域，會附上該函式自己的診斷，其他已驗證的同層函式仍可存取。
- CPython 3.11 及更新版本保留磁碟快取範圍、位置資料與例外表區域。超出已驗證原始碼規則的函式保留其解碼後的指令證據。

## 閱讀報告

- `components` 儲存邏輯成員名稱、父層、ID、大小、內容 SHA-256 與後端；壓縮成員還記錄儲存大小與雜湊。`stored_offset` 相對於直接容器，已知後備檔案中的實體位置時，會提供 `stored_file_offset` 與 `data_file_offset`。onedir 根節點對有序的名稱與檔案識別求雜湊。
- `functions` 給出展開後的元件中程式碼物件與位元組碼的位移；解碼完成時，每條指令都有位元組 PC、元件位移、編碼長度與經過驗證的控制流程後繼。`original_line` 指編譯器的行表，`source_line` 指所顯示的函式。對 3.11，`opcode_pc` 標出任何運算元前綴之後的運算碼，`cache_units` 統計尾端的兩位元組單元，`exception_regions` 給出受保護的左閉右開位元組區間、處理常式目標、回溯深度與已儲存指令旗標。
- 運算元指向程式碼物件表項的指令帶有 `argument`：以 Python 寫法表示的常數，名稱、區域變數、cell 或自由變數，比較運算，或 `BINARY_OP`、`IS_OP`、`CONTAINS_OP` 的運算子。超過 48 位元組的表項以其位置表示，例如 `constants[6]`。每個函式列出其運算元索引的表：`constants`（每項最多顯示 1,024 位元組並標明截斷處；超出整個作業 256 KiB 常數文字後為 `null`，並帶 `constants_complete: false`）、`names`、`locals`，3.11 之前還有 `cells` 與 `free`。
- `reconstructed_source` 與 `extracted_source` 發布來源不同的原始碼，`disassembly_only` 發布解碼證據。`available` 標示可選取的已封裝模組，`metadata_only` 描述清單或原生路徑。部分完成、格式錯誤、不支援、缺少、已取消、I/O 與預算耗盡等結果都有明確的狀態。對於保留位元組的擷取，`source_base64` 優先於選用的顯示文字。
- 單一工作最多接受 256 MiB 輸入、每個解壓後的成員 32 MiB，以及累計 128 MiB 的展開量。其他上限包括 4,096 個元件、深度 64、131,072 個 marshal 物件與槽位、1,024 個程式碼物件、16,384 個指令字、1 MiB 的原始碼產生工作預算，以及 4 MiB 的序列化報告。預算診斷會指出未能完成的工作。

## 重現驗證

- `unittests/python/fixtures` 下的自有原始碼與清單記錄了產生端版本、平台、架構、建置旗標、摘要、位元組與獨立的指令觀測。一般 CTest 使用儲存的產物，不需要任何產生端；行為比對只適用於這些受控程式。
- 使用 CPython 3.10.16 時，`python unittests/python/qualify.py --neverd /path/to/neverd` 會比較兩次重新編譯所得的觀測：一次來自自有的原始程式，一次來自還原出的文字，最佳化層級相同。加上 `--check-producer`（需要 PyInstaller 6.16.0 與 Clang）可重新產生清單輸入，加上 `--bundles` 可建置完整的 onefile 與 onedir 發行套件。使用 CPython 3.11.11 時，`python unittests/python/qualify311.py` 會重現磁碟結構與回溯基準。
- 對 `fixtures/releases.json` 中的每個項目，執行 `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd`。它會重新產生自有位元組碼，比對指令位移與名稱，並且只執行還原出的測試程式。

位元組碼、位置、例外與封裝的結構都與版本相關。參考資料：[CPython 3.10 反組譯](https://docs.python.org/3.10/library/dis.html)、[CPython 3.11 反組譯](https://docs.python.org/3.11/library/dis.html)、[3.11 位置編碼](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md)、[3.11 例外表](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt)、[PEP 552](https://peps.python.org/pep-0552/)、[PEP 626](https://peps.python.org/pep-0626/) 與 [PyInstaller 封存格式](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives)。

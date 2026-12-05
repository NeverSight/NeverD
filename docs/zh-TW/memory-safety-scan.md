**語言**：[English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← 文件索引](README.md)

# 原生記憶體安全掃描

> 本頁是[英文指南](../memory-safety-scan.md)的精簡版，保留指令、報告欄位、結束碼、支援的 ELF 目標與限制；Audit 的詳細計數器與證明規則請見英文指南。

請僅對自己擁有或獲授權評估的二進位檔執行靜態掃描。預設會檢查物件生命週期、初始化、邊界與格式字串。

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

複製 macOS 建置時，請讓 `neverd` 與其對應的 `libneverd.dylib` 放在一起。CLI 會在自身所在目錄中尋找 SDK，因此複製過去的這一對檔案可直接執行。

在桌面工作台中開啟二進位檔，選擇 **選項 → 分析 → 記憶體安全掃描**，選好分析器後按 **掃描**。每個分析器的狀態列會顯示其涵蓋情形。選取某個發現項目即可查看其範圍、證據與原始碼。相同輸入與設定下，CLI 與工作台產生的報告相同。

## 資料指標

`neverd scan binary --data-ptr` 會把 `neverd.data-ptr-scan` v1 JSON 報告寫到標準輸出或 `-o file`。原生載入器會選定 ISA、ABI、指標寬度與位元組順序。PE/COFF 與 ELF 使用 `.data`，Mach-O 使用 `__data`。

- `code_references` 統計帶有已還原的讀取、寫入或位址參照並指向 `.data` 的不同指令；既讀又寫同一物件的指令只算一次。`incomplete_functions` 統計解碼不完整或含有未提升指令的已走訪函式，它們已還原的參照仍會計入。
- `data_pointers` 統計 `.data` 中整寬度、由檔案支撐，且重定位解析到可讀、不可執行資料區段內的槽位。不同槽位可以指向同一個物件；移除重定位會減少這個計數，即使儲存的位元組完全不變。

程式碼參照要求在已發現的函式中存在可還原的位址。經由可變指標表的載入（例如 MIPS 與 PowerPC PIC 程式碼中以 GOT 為基礎的存取）可能讓最終位址未知，被剝除的映像也可能遺失函式邊界。請把 `functions_scanned` 與各項計數一併參考。對於 MIPS、RISC-V 與 PowerPC，請掃描已連結的 ELF 映像。

成功時回傳 0。缺少資料區段、掃描被取消或記憶體安全選項不相容時回傳 1。SDK 呼叫端可使用 `neverd_session_data_ptr_scan_json` 或 Python 的 `Session.scan_data_pointers()`。

## 閱讀報告

頂層的 `schema` 為 `neverd.memory-safety-scan`，`schema_version` 為 `1`。報告記錄映像格式與架構、彙總判定、兩個分析器的摘要，以及分組後的發現項目清單。請參閱 [JSON Schema](../memory-safety-scan-v1.schema.json)。

`findings[].observations` 下的每筆觀察都會標明其 `analyzer`，並帶有完整的 `finding`，包括符號來源、可達性與證據。各群組標示一個 `property`、載入映像中的一個 `location`，以及所分析的 `scope`。同一條指令上不同的屬性或範圍會各自成組。

| 分析器狀態 | 意義 |
| --- | --- |
| `completed` | 分析器已完成其清點。個別屬性仍可能是 `UNKNOWN`。 |
| `disabled` | 呼叫端選擇了另一個分析器。 |
| `canceled` | 取消檢查點使分析器停止。 |
| `unsupported` | 輸入或還原出的提升結果無法支援所要求的分析，摘要會附上原因。 |
| `budget_exhausted` | 提升或分析的某項限制使涵蓋範圍提前結束。 |
| `failed` | 要求或分析器失敗，摘要附有診斷資訊。 |

`coverage_complete` 表示所有 **選定的** 分析器都在預算內完成了清點。`ok` 表示至少有一個分析器完成了其走訪，或在停止前產生了觀察。只要成立任何 `UNSAFE` 發現，就回傳結束碼 **2**，即使另一個分析器已停止。沒有這類發現時，若有結論未定的觀察，或選定的分析器未完成，則判定為 `UNKNOWN`，結束碼為 **1**。否則在所選靜態檢查範圍內判定為 `SAFE`，結束碼為 **0**。參數、檔案載入與輸出錯誤同樣回傳 **1**。

當 Audit 進入記憶體走訪階段時，`analyzers.audit.direct_read_initialization` 會統計它走訪過的直接讀取，每個讀取恰好計入一列。`outside_or_unresolved` 不為零，表示 Audit 既無法證明整個讀取已被前一次儲存初始化，也無法把它視為區域堆疊槽位，例如讀取呼叫端的儲存空間或未解析的位址。它可以與 `SAFE` 及 `coverage_complete: true` 同時出現，並使這些位元組的初始化問題保持開放。對於執行階段索引的讀取，`analyzers.audit.indexed_read_output` 會報告這些位元組是否在讀取前已被寫入，以及是否到達函式輸出。

## MIPS、PowerPC 與 RISC-V ELF

同一個 `neverd scan` 指令會從 ELF 讀取架構、位元組順序與 ABI。CLI、桌面工作處理序與 SDK 共用這項選擇邏輯。

| ELF 目標 | 已連結的堆疊讀取對照樣本 |
| --- | --- |
| MIPS32r2 o32 與 MIPS64r2 n64，大端序與小端序 | `UNSAFE`：辨識出未初始化的讀取及其所在函式。 |
| MIPS64r2 n32，大端序與小端序 | `UNSAFE`：另外檢查 64 位元堆疊暫存器上的 32 位元有號字組條件。 |
| MIPS III o32，大端序與小端序 | 需要執行階段 MMU 轉譯的存取判定為 `UNKNOWN`，原因為 `unresolved-memory-translation`。 |
| PowerPC32 與 PowerPC64 ELFv1/ELFv2，大端序與小端序 | `UNSAFE`：辨識出未初始化的讀取及其所在函式。 |
| RISC-V ILP32、LP64、ILP32D 與 LP64D，小端序 | `UNSAFE`：辨識出未初始化的讀取及其所在函式。 |

若要重建這些已連結的對照樣本，請使用 Clang/LLD 22 與 GNU PowerPC64 binutils 2.40 執行 `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld`。ELFv1 函式描述元由 GNU ld 提供。

## 堆積所有權與除錯附屬檔案

對 `malloc` 的呼叫即使在 `void` 函式中，也可能把指標留在 ABI 回傳暫存器裡。有了相符的宣告，掃描就能區分這種洩漏與把所有權交給呼叫端的函式。在 x64 與 ARM64 的 PE 上，掃描會檢查 PDB 識別、該程序的程式碼貢獻與 CodeView 回傳型別。對於外部的 Mach-O dSYM，映像與附屬檔案的架構和建置 UUID 必須一致；僅有對應檔只能提供名稱。回傳慣例無法解析時，掃描對這種模式回報 `UNKNOWN`。

## 限制與證據

一次掃描只使用一個已載入映像、一次原生提升，以及一組程序間事實和已比對目錄的呼叫點。每個分析器都沿用各自慣常的路徑、步數、迴圈、呼叫深度、不動點與求解器預算，掃描接受符號、目錄與預算選項。在 CLI 中按 Ctrl-C，或在工作台中按 **取消掃描**，都會要求協作式停止；目前的走訪可能先完成再到下一個檢查點，已完成工作的證據仍保留在報告中。如果桌面工作處理序的回覆超過 8 MiB 的傳輸上限，它會回報錯誤；若要寫出較大的報告，請使用 `neverd scan program -o scan.json`。

掃描既不需要執行目標，也不需要安裝 Lean。版本 1 的報告只提供靜態觀察，不簽發證明憑證，因此尚未解決的證明義務維持 `UNKNOWN` 判定。請參閱[共用證據與 M3 試行，#1675](https://github.com/NeverSight/NeverD/issues/1675)。

## SDK

在 C 中，呼叫 `neverd_session_scan_json(session, NULL)` 即可使用預設值。若只選一個分析器，請將 `neverd_scan_options` 清零初始化，設定 `struct_size`，並在 `analyzers` 中指定 `NEVERD_SCAN_AUDIT` 或 `NEVERD_SCAN_HUNT`。需要覆寫目錄或預算時，在 `analysis` 中提供借用的 `neverd_safety_options`。可選的 `cancel` 回呼及其 `context` 在回傳前保持借用。以 `neverd_free_string` 釋放 JSON。在 Python 中，`Session.scan(analyzer="both")` 會以對應表形式回傳同一份報告，包括部分結果。請參閱[分析限制與證據欄位](memory-safety.md)。

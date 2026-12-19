**語言**：[English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← 文件索引](README.md)

# NeverD Harness 與工作台架構

> [英文原文](../harness-architecture.md)

**這是一份提案，不會變更預設行為。** 桌面版維持單一發行套件，提供兩個入口。問題涉及多個檔案或跨越多次工作階段時，從 Harness 開始調查。分析人員已知道要檢查的位置，或想編輯專案時，則直接開啟工作台。兩者都應能獨立作業，不必一直開著另一個視窗。

## 目前提供的功能

| 入口 | 職責 | 分工界線 |
|---|---|---|
| `neverd-harness-gui` 和 `neverd-harness run` | 管理跨分析物件的調查，涵蓋目標、對話、證據和變更提案的審閱。 | 專案由 [Harness 執行環境](../../tools/neverd-harness/README.md)管理。兩個入口都使用專案中選取的對話，但不共用執行中的處理程序。 |
| `neverd-gui` 和 `neverd-harness-ui` | 檢視程式碼、圖表、參照和型別。就目前選取的內容詢問 Harness，並從回答跳回對應位址。 | [外掛](gui-plugins.md)是用戶端，不是執行環境。外掛的對話獨立儲存。切換專案會取消連至目前工作階段的請求。 |
| `neverd`、`neverd-worker` 和 `libneverd` | 分別負責命令列分析、worker 工作階段和二進位語意分析。 | Harness 通常為每個分析物件使用一個 worker 來讀取資料。工作台外掛透過本機橋接介面讀取目前工作階段的資料。指令語意並非由模型定義。 |

[桌面版套件](../../tools/neverd-gui/PACKAGING.md)可選擇不包含 Harness。兩個圖形介面用戶端會以不同的工作階段模式啟動 `neverd-harness serve --stdio`。使用相同的執行檔，不代表共用對話、寫入鎖或授權。

## 共用工具不等於共用專案

本機 MCP 伺服器與符合條件的程序外掛，只需在[工具中心](harness-tools.md)登錄一次。`ToolHub` 使用既有的 [Tools 層](tools-layer.md)，分別為 Harness 和外部用戶端選取工具來源。雙方預設都沒有使用權限。安裝工作台外掛也不會授予任何一方權限。

外部用戶端可以在不開啟視窗的情況下使用 `neverd-harness gateway --stdio`。共用的是工具目錄，不是執行中的工具提供者、認證資訊或對話。若要檢查特定輸入或明確共用的工作台工作階段，請使用 [NeverD MCP](../../tools/neverd-mcp/README.md)，並指定 `--file` 或 `--attach`。閘道和直接連線預設都以 `neverd` 為登錄名稱。若在同一份用戶端設定中同時使用兩者，請用 `--name` 為直接連線另取名稱。

## 跨視窗操作（無需模型）

1. **從證據定位。** 在[證據檢視器](../../tools/neverd-harness-gui/ui/EvidenceView.qml)以原生 worker 按函式名稱讀取結果，選擇「在 NeverD 工作台開啟」。[位置連結](gui.md)使用解析後的相對位址和檢視，不把查詢文字當成位址。檔案移動或多個專案位元組相同時，須明確選擇。不同組建會被拒絕；位置或修訂無法核實則保留歷史證據。
2. **傳回一筆觀察。** 在已連結的工作台選取程式碼，在外掛輸入問題，按 ↗ 而非傳送鍵。核對調查、對話、位址、選取內容及來源證據 ID。確認後只加入該對話的草稿，不會傳送給模型。取消或切換專案不會轉交，也不會複製私人對話、憑證或授權。
3. **審閱重新命名。** 在函式入口的證據頁提議新名稱，再進入「變更 → 在工作台審閱」。附加的對話仍無法呼叫 `propose_change`。[審閱命令](https://github.com/NeverSight/NeverD/issues/2206)僅適用於以輸入旁的檔案儲存、版本相符且無待儲存編輯的專案。核准前比對新舊名稱和證據。暫存註解須另行處理並更新證據。若遺失回執，「核對回執」只會讀取歷程和名稱。僅能復原仍在歷程頂端的相符變更。

例如，某個函式只接受值為 1 或 2 的位元組，並不足以證明這個位元組代表「版本」。應區分實際觀察到的檢查條件與對它的解讀。有效的引用只能確認來源，不能證明分析人員的結論正確。

## 驗收與產品決策

測試兩個入口之間的完整往返流程，涵蓋輸入檔改名、建置版本不同、兩個專案的輸入位元組完全相同、中途出現其他編輯，以及回覆遺失的情況。確認拒絕變更後專案維持原狀、已核准的變更在目前歷程末端與儲存時一致時可以復原，而且閘道用戶端不會因此獲得存取調查內容的權限。

比較四種方式：只使用工作台分析、使用內建助理、使用搭配相同引擎的外部代理程式，以及使用與工作台連動的 Harness 工作區。衡量取得正確答案並完成獨立驗證所需的時間、誤採納的變更數量、隔天接續作業所需的時間，以及模型使用費用。單一函式與跨物件任務的結果應分開報告。只有在結果支持變更時，才調整預設入口。這項提案不需要新的引擎、全系統常駐服務、第二個專案寫入程序或獨立的安裝程式。

為每位參與者複製一份[空白 CSV 紀錄表](../../tools/neverd-harness/tests/fixtures/handoff-study-template.csv)，指派不同的匿名組別編號。使用 [HandoffStudy.py](../../tools/neverd-harness/tests/HandoffStudy.py) 彙整紀錄。缺少的測量值顯示為 `NA`，表內不含真人試用結果。

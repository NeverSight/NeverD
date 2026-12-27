**語言**：[English](../jvm-recovery.md) | [简体中文](../zh-CN/jvm-recovery.md) | [繁體中文](jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](../ko/jvm-recovery.md) | [Français](../fr/jvm-recovery.md) | [Deutsch](../de/jvm-recovery.md) | [Español](../es/jvm-recovery.md) | [Italiano](../it/jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← 文件索引](README.md)

# Java 類別檔與 JAR 還原

直接將檔案拖進[工作台](gui.md)，即可比對原始碼與原始指令。

> 本頁是[英文指南](../jvm-recovery.md)的精簡譯本，保留命令、版本涵蓋範圍、成員選擇、結果狀態、SDK 入口與限制；各版本的證據、驗證流程與量測數據以英文指南為準。

`neverd java` 讀取類別檔、JAR 與附帶的 UTF-8 Java 原始碼。引擎依輸入中的類別檔版本運作，不需要安裝 JVM。CLI、C SDK、worker 行程與桌面工作台共用 `language-recovery-v1` 報告，以及同一套逐方法診斷。

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## 版本涵蓋範圍

| 類別檔版本 | 涵蓋範圍 |
| --- | --- |
| 45.0–45.3（Java 1.0 / 1.1） | 早期較短的 `Code` 長度與真實編譯器輸出（含堆疊對應表出現之前的位元組碼）；範例中的算術、控制流程與具型別 catch 可還原為 Java |
| 46–65（Java 1.2–21） | 每個主版本各有一個編譯器類別，包括原生 8、11、17 與 21 的輸出；具型別 IR、逐方法 Java 提升與行為驗證 |
| 66–71（Java 22–27） | 每個主版本各有一個編譯器類別，子集與驗證方式相同 |
| 預覽功能 | 自主版本 56 起，次版本號 65535 需要相符的明確執行環境版本與 `--enable-preview`；次版本號 0 選擇一般位元組碼 |
| Kotlin 中繼資料 1.9.0 與 2.4.0 | 主版本 61 的類別中記錄了兩個中繼資料版本；方法檢視採用 JVM 語意與 Java 呈現 |

類別檔版本標示的是格式，而非語言版本：45.3 標頭既可表示 Java 1.0，也可表示 Java 1.1，較新的編譯器也可以針對較舊的格式。辨識、清單、解碼、具型別提升與 Java 還原各有獨立結果；未來的主版本會產生版本診斷。正式規則見 [JVM 規格](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html)。

## 成員選擇與證據

- 預設的 JAR 檢視選擇基礎項目。指定明確的執行環境且主資訊清單啟用 `Multi-Release` 屬性時，每個邏輯路徑選擇最高的可用變體，因此 Java 17 請求可以選中 `META-INF/versions/11/` 中的項目。所有實體變體連同成員路徑與儲存範圍都保持可見，每個可讀檔案都有其解壓縮後位元組的 SHA-256。元件選擇器可以檢查未被選中的項目。封存檔處理遵循 [JAR 規格](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html)。
- 類別的識別由輸入、所屬產物、實體成員、變體、請求的執行環境與內部名稱衍生；方法使用原始名稱與描述子。指令列帶有方法內 PC、實體位移、後繼與已對應的 Java 行。編譯器原有的行號表、區域變數表與泛型簽章仍可單獨取得，而呈現出的參數與區域變數名稱是確定性的佔位符。
- 重複使用 `--dependency` 選項可提供有序的本機類別檔或 JAR。元件圖記錄缺少的定義、有歧義的候選及其順序；所需定義缺少或有歧義時，具型別前端會保留可指派性問題而不下結論。反射、程式庫載入與動態連結仍是明確的未解析邊。啟動方法、靜態初始化器與類別載入器從不執行。

## 方法檢視與結果

- 位元組碼檢視顯示解碼後的指令、常數池參照、依分派順序排列的處理常式與原始位置。具型別 IR 追蹤區域變數、配置與建構子身分、合併點，以及正常與例外後繼。格式錯誤或不支援的方法保留自己的診斷與最後可用的檢視，其他方法仍可存取。
- Java 呈現器可處理限定運算式、欄位效應、建構子、結構化分支與迴圈、switch 區域、單一具型別 catch，以及支援的整數 SAM lambda 與字串串接。一般監視器區域、舊式子常式、複雜匯合、多處理常式清理、try-with-resources 與不支援的動態呼叫仍保留位元組碼或 IR 涵蓋。
- `reconstructed_source` 列保存某個方法產生的 Java，`extracted_source` 保存附帶的原始文字，`disassembly_only` 保存解碼證據（可能附帶具型別 IR）。元件或工作可回報 `partial_reconstruction`、`malformed`、`budget_exceeded`、`unsupported` 或 `cancelled`，並盡可能附上原因與輸入位移。Kotlin 註解保留各自的中繼資料版本與值，請參閱 [Kotlin 中繼資料文件](https://kotlinlang.org/docs/metadata-jvm.html)。
- 在桌面工作台中開啟 **命令選擇區 → 檢視 JVM 類別與 JAR 檔案…**，選擇發行版本，再選擇實體成員與原始方法鍵。分頁顯示 Java、位元組碼、具型別 IR 與產物證據。選取一條指令會定位其原始碼行，選取原始碼行會醒目標示對應指令。複製作用於目前分頁，匯出會建立新檔案，完整報告匯出包含尚未開啟的分頁。

## SDK 與限制

- C 入口為 `neverd_jvm_recover_json_v1(path, options_json, stop, context)`，回傳的字串以 `neverd_free_string` 釋放。worker 操作為 `jvm_recover`，參數為路徑與相同的選項。選擇器包括 `release`、`preview`、`inventory`、`class`、`method`、`component` 與有序的 `dependencies`。當內容摘要、輸入名稱與順序、執行環境檢視與准入限制都一致時，有界的行程內索引可服務連續的方法請求。
- 預設限制為：含相依項目在內的輸入共 32 MiB，展開後的封存檔 64 MiB，單一類別或原始碼成員 4 MiB，4,096 個元件，32 個相依項目，報告 4 MiB。SDK 選項可調低 `max_member_bytes`、`max_expanded_bytes`、`max_method_work` 與 `max_job_items`。
- 封存檔讀取器支援單碟 ZIP32 框架、僅儲存項目與 deflate。ZIP64 與多碟容器會給出明確診斷，巢狀封存檔保持不透明。全域容器錯誤會拒絕整個容器，單一成員的錯誤則保留各自獨立的結果。取消會在檔案與剖析邊界以及位元組碼分析期間檢查。
- `unittests/jvm/fixtures` 中的測試樣本記錄了自有原始碼、編譯器參數、雜湊與獨立的 `javap -v -p -c -s` 觀測。`qualify.py` 以本機工具鏈重新產生它們（`--jdk8`、`--jdk11`、`--jdk17`、`--jdk21`、`--current`、`--ecj`，以及可重複的 `--kotlin`），`qualify_behavior.py` 讓原始建置與還原後的建置通過同一測試框架。正式分析只讀取產物位元組。

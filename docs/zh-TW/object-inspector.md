**語言**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← 文件索引](README.md)

# 物件檢查器

> 本指南涵蓋日常檢查與受控編輯。各設定檔的能力矩陣、參考規範及完整實測資料收錄在[英文指南](../object-inspector.md)。

物件檢查器在程式分析開始前讀取本機成品的磁碟結構。CLI、版本 1 C API 與 Qt 工作臺共用查詢、欄位 ID、座標、診斷和驗證規則。 (`neverd_object_inspector_json_v1`)

## Unreal Engine 版本證據

在 **物件檢查器 → 標頭** 中開啟資源或 `Build.version`。對 Windows 模組選擇 **版本資訊**。CLI 和物件檢查器 C API 提供同樣的列。

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` 標識[指紋資料庫](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json)中的精確 SHA-256 檔案匹配。UE1 和 UE2 對照標為 `out_of_scope`。匹配一個檔案從不標識其目錄中的其他檔案。
- `summary.unreal_serialization` 列出小端套件版本前綴的候選系列。多個版本共用或來源表有爭議的值仍保持歧義。僅憑標籤不能確立 UDK 身分。該讀取器不驗證資源的其餘部分。
- `summary.unreal_build` 記錄清單宣告，包括以物件鍵開頭的緊湊 JSON。零變更清單顯示為 null。PE 版本頁上的 `summary.unreal_module` 把固定檔案版本與單個版本資源中的發行分支比較。不一致即為衝突。僅有數字產品字串不能標識 Unreal。

- 當修飾名以 Unreal 符號表中編目的 MSVC 類/名前綴開頭時，PE 匯入列可帶 `evidence.unreal_symbol`，匯出可帶 `evidence.unreal_symbols`。`import_prefix` 匹配只證明該模組透過匯入表參照該符號。`export_prefix` 匹配只證明該模組發布該名稱。二者都不定位已剝離二進位中的實作，不選擇 ABI，也不產生機器碼模式。

設定 CMake 前先初始化固定的 `signatures` 子模組，以便把表嵌入檢查器。缺失子模組初始化後需重新設定。沒有這些表時，套件和清單報告顯示 `unreal_database: false`，並保留已儲存欄位而不推斷系列。這些唯讀結果從不選擇 ABI，也不套用函式名稱。

## 檢查成品

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

摘要列出選定輸入的可用表格。使用 `--section` 或 `--segment` 縮小結構範圍，使用 `--range=KIND:START:SIZE` 比對儲存或目標範圍，並以 `--bytes=START:SIZE` 讀取有界的實體位元組。JSON 以十六進位字串表示座標，以保留完整精確度。

選擇 **檢視 → 審查工具 → 物件檢查器**。檢查器會隨工作台的版面配置還原，顯示目前開啟的主程式或指令碼。切換檔案時會更新，關閉專案後會清空。專案開啟期間，不能讓檢查器單獨顯示其他檔案或資料夾。重新開啟隱藏的分頁時，會保留原來的表格和篩選條件。還原版面配置不會自動開啟最近使用的檔案。

未開啟專案時，可將獨立的物件檔或資料夾直接拖曳到分頁，也可在 **命令選擇區** 中選擇 **檢查物件檔案…** 或 **檢查成品資料夾…**。分頁內沒有選取檔案或資料夾的按鈕。

先篩選結構表，再輸入欄位篩選條件並按 Enter，或按一下欄標題排序。依名稱排序時若忽略大小寫後名稱相同，或依數值排序時數值相等，即使主要排序為遞減，這些列仍依欄位 ID 的字典順序遞增排列。**欄位十六進位**顯示欄位編碼，**目標十六進位**顯示欄位參照的檔案資料。**反組譯**需要在工作臺載入的輸入中，唯一對應至指令的位置。

一般資料夾只列出目前這一層。依名稱篩選後，按兩下或按 Enter 開啟項目。選擇 **返回資料夾** 可回到剛才的篩選結果。應用程式套件（`.app`）仍視為單一成品開啟。

**尋找可編輯欄位** 會檢查目前頁面和各個可見資料表的第一頁。未找到時，仍可翻到後續頁面查看。

在要修改的列上按一下滑鼠右鍵，選擇 **編輯值** 即可就地編輯。也可以按兩下該列，或選取後按 F2 或 Enter。固定長度的文字須維持可列印 ASCII 字元數不變。使用 **以十六進位編輯** 時，每兩個十六進位數字表示一個位元組，位元組總數不變。按 Enter 確認，按 Esc 取消這次輸入。已確認的變更可復原、重做，也可在快顯選單中選擇 **還原原值**。

在 PE 的資料目錄中，每個 8 位元組的項目分成兩個 4 位元組的數值：位址（通常是 RVA，憑證表則是檔案位移）和大小。例如，`00 50 00 00 b0 01 00 00` 代表 RVA `0x5000`、大小 `0x1b0`（432 位元組）。按兩下位址或大小只會修改該欄。若要修改整筆記錄，請在可編輯的列上按一下滑鼠右鍵，選取**編輯全部 8 個位元組**。開啟副本前，目標範圍仍以原始檔案為準。

欄位詳細資料以 `−` 標示原始位元組，以 `+` 標示變更後的位元組。兩列都可單獨選取位元組，不必連同符號一起複製。選擇 **另存新檔…** 即可將通過驗證的副本存成新檔，不會覆寫原始檔。即使已隱藏分頁，結束工作台時仍會提示處理未儲存的變更。

在結構樹上方篩選資料表時，可以輸入介面上的名稱、英文原名或資料表 ID。例如在 Mach-O 檔案中，輸入「動態函式庫」、`Dynamic Libraries` 或 `dylibs` 都能找到同一張資料表。

送出欄位篩選條件後，檢查器會清除原先的結果和欄位詳細資料。連續送出多次時，只會顯示最後一次篩選的結果。詳細資料窗格會顯示第一個相符的欄位，沒有相符項目時則保持空白。

| 位置 | 意義 |
| --- | --- |
| 檔案 | 輸入或指名且獨立儲存的成員中的實體位元組 |
| 切片、成員 | 相對於容器內所選項目的位移 |
| 解碼 | 在解碼後成員或來源表示中的位移 |
| RVA、VA、VM | PE 相對、虛擬或設定檔特有的虛擬位址 |
| PC | 選定的位元組碼區域內的指令座標 |

ELF 的零填充範圍只有虛擬位置。PE 憑證目錄項目的編碼與憑證本身各有獨立的檔案範圍。壓縮成員的實體儲存範圍與解碼後的欄位位移使用不同座標。兩個 Mach-O 切片內相同的位移可能對應不同的檔案位置。

## 命令列中的編輯計畫與匯出

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

版本 1 計畫綁定原始檔的 SHA-256、設定檔及適用的切片、EVM 合約與硬分叉。等寬欄位操作包含穩定的 `field`、`old_bytes` 與 `new_bytes`，後兩項採十六進位。`mapped_bytes` 操作也需要 `va`，並通過現有位元組覆疊的對應與重定位檢查。

工作台在編輯欄位時會自動產生所需的計畫資料，不必另外暫存。CLI 和工作程序仍使用編輯計畫通訊協定，工作台不提供計畫匯入、匯出或預覽命令。匯出器回讀暫存輸出，原始檔維持原狀。`changes` 列出確切差異，包含需要重新計算的非零 PE 檢查碼。空的位元組保留計畫會完整複製填充和尾端資料。

對於符合編輯條件且未簽署的 PE 檔案，選用標頭中的 `MajorImageVersion` 和 `MinorImageVersion` 接受 0 到 65535 之間的整數。符合條件的版本資源還可修改固定版本欄位 `FileVersion` 和 `ProductVersion`，格式為 `a.b.c.d`，每段的數值範圍相同。同名文字欄位不會變更。

有 `copy_edit` 的欄位可以等寬編輯。整數可用十進位或 0x 開頭的十六進位表示，依檔案的位元組順序儲存。修改的是記錄本身，不是所指向的區域。工作程序依資料表和欄位 ID 定位，另存前會重新讀取驗證。PE 含憑證表時，每次另存都須確認副本的簽章可能失效。原始檔和憑證資料不變。另存後可選 **與原始檔比較** 比對支援的原生檔案。

原生結構編輯限於已驗證的未簽署 PE 與 Mach-O 中繼資料、COFF 中可由連結器移除的中繼資料節，以及未配置的 ELF 記錄。SBF v0 記錄匯出後會比對舊版 VM、入口、函式及重定位。EVM 編譯器 JSON 允許有界的本機註解，保留建立與執行階段位元組碼及承諾狀態。

獨立 GGUF 用明確的 `gguf_reconstruction` 模式選擇 `keep`、`remove` 或 `replace`。配置稽核描述前後的位移、填充及未參照範圍，匯出時驗證各張量的中繼資料與有效負載摘要。一般張量清單只讀取中繼資料。JavaScript 使用現有的離線重寫驗證並匯出到新目錄。

## 能力與限制

`neverd objdump --capabilities` 依輸入類別、容器、設定檔、架構及檔案類型列出檢查、擷取、預覽與寫入能力。結構式寫入範圍以該設定檔為準。分割 GGUF 及 SBF v1–v4 的結構編輯維持唯讀。

原始輸入需要明確的記憶體對應。歸檔必須選取無歧義的內嵌成員，薄歸檔顯示外部參照。可檢查 APK 內的 DEX，及 `.app` 或受支援 IPA 中選定的 Mach-O。Web 封裝檔需要精確的產生器設定檔，匯出須指定新目錄。展開及偵錯表、dyld 快取獨立匯出、韌體外層容器與原生節重配置均有個別能力項目。

[發布能力矩陣](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## 驗收

Release 驗收使用真實 Qt 工作程序，涵蓋範圍、交易式匯出與現有載入器。macOS ARM64 的 125 項測試皆通過，18 份計畫通過 Qt 與 CLI 雙向回放及獨立回讀。Windows、Linux 及 Intel macOS 的原生驗收仍待完成。

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## 測量回應時間

固定語料由各含 24,000 個符號的 PE、ELF 與 Mach-O 組成。離屏 Qt 透過真實工作程序測量第一個可用表頁、穩態篩選延遲與峰值 RSS。用下列命令重現，輸入摘要與歷史數據見英文基線。 [回應時間基線](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```

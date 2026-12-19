**語言**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← 文件索引](README.md)

# 物件檢查器

> 本指南涵蓋日常檢查與受控編輯。各設定檔的能力矩陣、參考規範及完整實測資料收錄在[英文指南](../object-inspector.md)。

物件檢查器在程式分析開始前讀取本機成品的磁碟結構。CLI、版本 1 C API 與 Qt 工作臺共用查詢、欄位 ID、座標、診斷和編輯計畫。 (`neverd_object_inspector_json_v1`)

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

在工作臺選擇 **檔案 → 檢查物件檔案…** 或 **檢視 → 開啟子檢視 → 物件檢查器**。先篩選結構表，再輸入欄位篩選條件並按 Enter，或按一下欄標題排序。依名稱排序時若忽略大小寫後名稱相同，或依數值排序時數值相等，即使主要排序為遞減，這些列仍依欄位 ID 的字典順序遞增排列。**欄位十六進位**顯示欄位編碼，**目標十六進位**顯示欄位參照的檔案資料。**反組譯**需要在工作臺載入的輸入中，唯一對應至指令的位置。

送出欄位篩選條件後，檢查器會清除原先的結果和欄位詳細資料。連續送出多次時，只會顯示最後一次篩選的結果。詳細資料窗格會顯示第一個相符的欄位，沒有相符項目時則保持空白。

| 位置 | 意義 |
| --- | --- |
| 檔案 | 輸入或指名且獨立儲存的成員中的實體位元組 |
| 切片、成員 | 相對於容器內所選項目的位移 |
| 解碼 | 在解碼後成員或來源表示中的位移 |
| RVA、VA、VM | PE 相對、虛擬或設定檔特有的虛擬位址 |
| PC | 選定的位元組碼區域內的指令座標 |

ELF 的零填充範圍只有虛擬位置。PE 憑證目錄項目的編碼與憑證本身各有獨立的檔案範圍。壓縮成員的實體儲存範圍與解碼後的欄位位移使用不同座標。兩個 Mach-O 切片內相同的位移可能對應不同的檔案位置。

## 編輯計畫與匯出

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

版本 1 計畫綁定原始檔的 SHA-256、設定檔及適用的切片、EVM 合約與硬分叉。等寬欄位操作包含穩定的 `field`、`old_bytes` 與 `new_bytes`，後兩項採十六進位。`mapped_bytes` 操作也需要 `va`，並通過現有位元組覆疊的對應與重定位檢查。

在 Qt 中暫存符合資格的欄位，以復原或重做更新暫存的操作。匯入計畫後先重新預覽，再匯出到新路徑。匯出器回讀暫存輸出，原始檔維持原狀。`changes` 列出確切差異，包含需要重新計算的非零 PE 檢查碼。空的位元組保留計畫會完整複製填充和尾端資料。

原生結構編輯限於已驗證的未簽署 PE 與 Mach-O 中繼資料、COFF 中可由連結器移除的中繼資料節，以及未配置的 ELF 記錄。SBF v0 記錄匯出後會比對舊版 VM、入口、函式及重定位。EVM 編譯器 JSON 允許有界的本機註解，保留建立與執行階段位元組碼及承諾狀態。

獨立 GGUF 用明確的 `gguf_reconstruction` 模式選擇 `keep`、`remove` 或 `replace`。配置稽核描述前後的位移、填充及未參照範圍，匯出時驗證各張量的中繼資料與有效負載摘要。一般張量清單只讀取中繼資料。JavaScript 使用現有的離線重寫驗證並匯出到新目錄。

## 能力與限制

`neverd objdump --capabilities` 依輸入類別、容器、設定檔、架構及檔案類型列出檢查、擷取、預覽與寫入能力。結構式寫入範圍以該設定檔為準。已簽署的原生成品、分割 GGUF 及 SBF v1–v4 的結構編輯維持唯讀。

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

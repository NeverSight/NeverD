**語言**：[English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](../ko/model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](../es/model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← 文件索引](README.md)

# 離線模型安全掃描

> 本頁是[英文指南](../model-scan.md)的精簡版，保留指令、報告欄位、結束碼、主要限制與經過驗證的 GGUF 重建；各格式的細節與實測結果請見英文指南。

`neverd scan --gguf` 會檢查本機的 GGUF 檔案或本機模型套件。它以唯讀方式開啟一般檔案，並以 `neverd.model-scan.v1` JSON 回報證據。一般的 `neverd scan` 會選用原生記憶體安全分析，因此模型檢查必須明確加上這個選項。

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

只要檔案內容帶有 GGUF 檔頭，檔名可以任意。模型套件目錄會選取其中的模型成員與已辨識的附屬檔案；若目錄只含模型子目錄，則依排序順序逐一選取其直屬套件。具編號的 GGUF 分卷會歸為一組，並對照其拆分宣告檢查。選取某個 Safetensors 分片時，會讀取該檔案及其附屬檔案；若要驗證完整的分片對應，請選取索引檔或目錄。`-o` 的目標必須是新檔案，預設輸出到標準輸出。

在工作台中開啟 **選項 → 分析 → 模型安全掃描**，選取檔案或資料夾，再按 **掃描**。選取某一列證據即可查看其 JSON。選用的基準欄位、分頁、取消與報告匯出，和 CLI 使用同一個工作處理序作業與 C API。進階 JSON 欄位接受與 `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'` 相同的選項，明確指定的 CLI 選項優先於內嵌選項。

## 閱讀報告

套件內的相對路徑在所有主機上都使用 UTF-8 編碼與 `/` 分隔字元。由外部 ONNX 檔案支撐的張量，其路徑與它在 `members` 中的項目相同。

| 欄位或檢視 | 證據 |
| --- | --- |
| `artifacts` | 來源識別、格式、檔案大小與依格式而異的目錄細節，其中 GGUF 含位元組順序、版本與對齊，Safetensors 含標頭雜湊。 |
| `metadata`、`templates` | 帶檔案座標與值摘要的 GGUF 具型別中繼資料，以及範本來源、變體、長度與解碼後文字的雜湊。範本內容與任意字串值會被遮蔽。 |
| `tensors` | 套件內相對的產物路徑、精確的張量名稱、宣告的維度、元素數、儲存型別、絕對位元組偏移與儲存長度。長度為 null 表示該範圍未經驗證。 |
| `declared_architectures`、`named_layer_tensor_counts` | 產生者的宣告，以及依帶編號的張量名稱部分推斷出的分組。 |
| `graphs` | 明確的 ONNX 圖與函式範圍、運算子、輸入與輸出值名稱、連接埠，以及初始值座標。 |
| `findings`、`coverage_gaps` | 規則、類別、來源、證據、可信度與審查脈絡。缺口的原因包括成員格式錯誤、不支援的儲存、越界路徑與預算耗盡。 |
| `file_bytes`、`bytes_read`、`tensor_payload_bytes_read` | 已開啟的套件成員大小總和、交給讀取器的位元組數，以及從權重讀取的位元組數。 |
| `comparison` | 針對明確選定的本機基準的計數與逐張量結果、已比較與已略過的位元組數，以及相容性或預算方面的限制。 |

結束碼 **0** 表示所要求的檢查已完成，且沒有需要審查的發現項目；**2** 表示已完成，但有需要審查的發現項目；**1** 涵蓋覆蓋不完整、取消、基準比較不相容或不完整，以及輸入或指令錯誤。請把狀態、發現項目與覆蓋情形合併判讀；靜態報告不會對模型行為或訓練植入的後門做出任何預測。

使用 `--model-text` 可得到終端機文字清單。以 `{"search":"attention"}` 搜尋張量與運算子，以 `graph_scope` 選擇圖，並以 `graph_offset`（圖清單）與 `offset`（符合的節點與張量）分頁。匯出會寫出後端序列化的 JSON，並保留 64 位元偏移。

## 檢查與限制

- **GGUF** 支援小端序 v2，以及小端序或大端序 v3。讀取器會驗證具型別中繼資料、巢狀陣列、名稱唯一性、對齊、張量維度、儲存長度，以及重疊或被截斷的範圍，並以獨立座標回報填充與尾端資料。未被參照位元組的預設預算為每次請求 4 MiB，可用 `--gap-bytes` 調整。
- **選用的量化檢查** 會在不超過 `--scale-bytes` 的已驗證範圍內讀取完整的 Q4_0 與 Q8_0 區塊，並記錄縮放係數為零時仍有變化的量化碼。預設預算為零。
- **附屬範本** 包括 `chat_template.jinja`、`chat_template.json` 與 `tokenizer_config.json`。這是有界的語法審查，掃描器不會呼叫任何轉譯器或模型執行環境。
- **Safetensors** 會驗證標頭邊界、重複鍵、形狀、dtype 大小、連續涵蓋與分片對應，並回報宣告自訂載入器或要求遠端程式碼的設定。參照與檔名一律視為資料。
- **ONNX** 會讀取 protobuf 的圖、節點、連接埠、初始值與函式欄位，並略過以長度分隔的權重。使用 `--onnx-external-data` 時，讀取器會先驗證每個本機檔案、偏移、長度與封裝形狀，再開放對應範圍；僅做清點不會讀取任何外部權重位元組。
- **基準比較** 預設依精確的張量名稱配對，也接受綁定到兩個快照的一對一人工對應。浮點張量回報有限值的配對數與最大有限絕對差，量化張量則以序列化位元組比較。兩側的每個位元組都只計入一次預設的 64 MiB 權重預算，放不進預算的整個張量會被略過。
- **資源計量** 包括每次請求 64 MiB 的中繼資料預算、16 MiB 的 JSON 標頭上限、1 MiB 的範本上限、64 層的深度上限，以及 4 MiB 的序列化報告上限。預設頁面大小為 32，最大為 512；`--model-offset` 與 `--model-limit` 會對張量、GGUF 中繼資料與 ONNX 節點檢視分頁。

若要審查被重新命名的張量，請在下列選項中填入兩個目前的 `snapshot_id` 值。

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

ZIP 檢查點會先經過驗證，只有被放行的 pickle 成員才會被解碼，並受大小、工作量、膨脹比與 CRC 檢查約束。Pickle 指令、全域參照與外部緩衝區參照都帶有操作碼與位元組座標。相依檢視會記錄載入器參照、遠端參照與宣告的相依需求；沒有驗證結果的簽章會標為 `present-unverified`。

## 經過驗證的 GGUF 重建

選取獨立的 GGUF 檔案並按 **重建 GGUF…** 按鈕，或在 `--gguf` 之外再傳入 `--rebuild-gguf=NEWFILE`。必填的 JSON 欄位 `template_policy` 為 `keep`、`remove` 或 `replace`。移除與取代預設作用於既有的內嵌 `tokenizer.chat_template` 欄位，可用 `template_key` 選擇具名變體，取代則使用呼叫端提供的精確 UTF-8 `template_text`。

重建會把每個可辨識的張量以串流方式寫入經過檢查的對齊範圍，捨棄已驗證的未參照儲存，並以零填補。接著第二次剖析會檢查中繼資料、張量名稱、維度、型別、偏移與每個承載的摘要。發佈時必須使用支援硬連結的檔案系統上的新路徑，輸入與輸出各有 64 GiB 的上限。拆分輸入、不支援的儲存、遭修改、取消、驗證失敗或稽核過大，都會阻止發佈。

C 進入點為 `neverd_model_scan_json_v1` 與 `neverd_model_rebuild_gguf_json_v1`，兩者都會回傳由呼叫端持有的 UTF-8 報告，並以 `neverd_free_string` 釋放。工作處理序作業為 `model_scan` 與 `model_rebuild_gguf`。

各格式的規範分別維護於 [GGUF 規格](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md)、[GGML 儲存定義](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py)、[Safetensors 規格](https://github.com/safetensors/safetensors)與 [ONNX 傳輸格式定義](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3)。

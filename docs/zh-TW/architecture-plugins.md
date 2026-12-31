**語言**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← 文件索引](README.md) · [Python SDK](python-plugins.md)

# 撰寫架構外掛：從位元組到虛擬碼

處理器外掛負責檔案格式、暫存器配置、指令邊界、反組譯文字及 LowIR 語意。
不必修改 NeverD 核心。註冊一次，就能在原來的工作台開檔、看反組譯、
按空白鍵切換控制流程圖，再用 F5 產生虛擬碼。

`neverd arch` 只載入您用 `--plugin` 指定的 Python 檔案，不會掃描外掛目錄，
也不會先把輸入當成原生執行檔載入。**只使用信任的程式碼**：
即使執行 `--list` 也會匯入外掛，使用的權限和您相同。

<!-- i18n-section: examples -->
## 試用兩個範例

在儲存庫根目錄操作，請先確認輸出檔名尚未使用。
依[建置說明](../../CONTRIBUTING.md#choose-a-build-profile)設定 Release，
開啟 `NEVERD_BUILD_SHARED=ON`、`NEVERD_ENABLE_PYTHON_PLUGINS=ON`，
並安裝 CPython 3.10 以上的開發檔案。工作台另需 `NEVERD_BUILD_GUI=ON`；
若只用命令列，可省略 `neverd-gui` 和 `neverd-worker` 目標。若已安裝套件，
請略過建置，將 `nd` 和 `sdk` 改成配套的執行檔和 Python SDK 路徑。

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) 將 41 寫入 `acc`，加 1 後返回。
[第二個範例](../../pluginsdk/python/fixtures/architecture_demo.py) 是**合成的剖析測試資料，
不是 CPU 更新檔**。從 `uc_1fc0` 開始，`rdx = rax - 42`，`uc_zf` 記錄結果是否為零。
若為零則 `rcx = rax ^ 0x55`，否則 `rcx = rax + 1`。運算結果取低 64 位元。
回傳值表示狀態 ABI 的完成狀態，並非 `rcx`。

線性反組譯列出 320 筆記錄，包含未使用的欄位。對映的 2304 個位元組中只有 72 個可達，
分成 3 個基本區塊、10 條指令（含兩個序列字）。控制流程如下：

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## 在工作台開啟範例

1. 啟動同一版本的 NeverD，選擇 **外掛 → 外掛管理員… → 註冊處理器…**。
   選取 `sdk/python/examples/zenella.py`，核對路徑後確認信任。這不是匯入 GUI
   行程外掛的資訊清單。只需產生的樣本，不用先匯出報告或另開檢視器。
2. 透過 **檔案 → 開啟** 選取 `zen2-demo.bin`。檔頭會讓 NeverD 選用
   **Zenella — amd_zen2_ucode**。保留預設位移和進入點。在「函式」中開啟
   `uc_1fc0`，確認 `0x380` 顯示 `mov.q rcx, rax`。
3. 在反組譯中按 **空白鍵**。包含 `0x390` 的區塊分別通往 `0x398` 和 `0x3a4`。
   按 **F5**，檢查兩條路徑上的加一和與 `0x55` 互斥或運算。圖與虛擬碼都使用
   已驗證的指令語意，不是剖析反組譯文字。將游標移至 XOR 敘述，按 **Tab**
   可回到 `0x3a4` 的指令。
4. 也可以註冊 `examples/tiny_arch.py`，開啟 `tiny8.bin` 時手動選擇
   **Tiny8 — tiny8**。`0x0` 是有效的 PC。F5 應顯示 `state->acc` 變成 `0x2A`。

註冊項目記住的是**本機路徑**。分析行程在辨識檔案時就可能執行已啟用的腳本，
沒有沙箱隔離。停用或移除註冊不會刪除檔案。修改外掛後請重新開檔。
專案的 `load.json` 只記錄外掛名稱、架構 ID、檔案位移和選填的邏輯進入點，
不會記錄 Python 路徑。換電腦時請先註冊信任的副本。檔案位移指向容器起點，
進入點則是邏輯 PC，例如第二個指令包為 `0x3a4`，不用加上檔案位移。

支援指令清單、可達 CFG、LowIR 與原始碼檢視，不套用內建 ABI、快速反編譯或組譯修補。
僅提供反組譯的處理器無法產生 CFG 或虛擬碼。若解碼中途失敗，清單會保留已解碼的部分
並說明原因，不推測缺少的語意。兩個範例只使用 NeverD SDK 與 Python 標準函式庫。
移植時應實作檔案對映、解碼與語意，不是匯入 Binary Ninja 模組。

<!-- i18n-section: authoring -->
## 撰寫自己的處理器

將 [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) 複製到儲存庫根目錄，命名為 `mine.py`。
將外掛名稱 `Tiny8` 改為 `TinySub`，架構 ID `tiny8` 改為 `tiny_sub`。
在 `decode` 的 `if opcode not in` 後方元組加入 `0x21`，
並緊接在 `n = data[1]` 之後插入下列兩行，保留四格縮排。

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

這段資料代表 `41 - 1`。註冊 `mine.py`，開啟 `tiny-sub.bin` 時選用
**TinySub — tiny_sub**。命令列與 F5 都應顯示 `state->acc` 為 `0x28`。
接著可換成自己的 `load` 和 `decode`，不用重新建置或安裝 Binary Ninja。

1. 繼承 `ArchitecturePlugin`，套用 `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`。
   `architectures` 是由一個或多個 `Architecture` 組成的元組，ID 不得重複。
   僅反組譯時可省略暫存器。只有在內容可確實辨識架構時才實作 `probe(data)`；
   回傳已註冊的 ID 或 `None`。無檔頭的架構仍可手動選擇。
2. 依位元組位移遞增宣告 `Register(name, offset, size)`，名稱使用不重複且非關鍵字的
   C 識別字。欄位寬 1、2、4 或 8 個位元組，不可重疊；最後一欄的終點決定狀態區大小。
   `reg.view(2, 1)` 只讀寫編號 1、2 的位元組，不影響其餘部分。需要清除高位時請明確擴展。
3. `load(data, architecture)` 取得從指定檔案位移開始的資料和選填的架構 ID。檢查容器並拒絕
   不明確的選擇，再回傳 `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`。
   `base` 是 `code[0]` 的邏輯 PC，標籤也對應邏輯 PC。若 `code` 是 `data` 的連續切片，
   以 `file_offset=...` 指定相對起點。SDK 會核對位元組，完整未變更的輸入會推定為 0。
   轉換過的程式碼請省略此參數。中繼資料須可轉成 JSON。
   `regions=(FileRegion(name, offset, size, kind), ...)` 可描述相對於 `data`、
   依序且不重疊的檔案區段。`info` 會加上容器位移，顯示絕對位置。
4. `decode(window, pc)` 最多取得目前範圍內的 4096 個位元組，回傳
   `Instruction(size, text, (op(...), ...))`。解碼順序不一定連續；用 PC 和對映資料
   查詢相鄰編碼，不依賴上次回呼。指令按架構的位元組順序讀取，狀態區固定為小端序。
5. `const(value, size)` 指定無號位元模式；`temp(byte_offset, size)` 是指令內的暫存值。
   `COND_BR` 使用八位元組的直接目標和一位元組的條件，`RETURN` 結束路徑。
   參閱[操作規約](../bytecode-profiles.md#semantic-contract)。只知道長度時回傳
   `Instruction(size, text, unsupported=reason)`；長度也不明時拋出 `ValueError`，不可用 NOP 代替。
6. 預設函式從進入點延伸到對映末端。多個函式以不重疊的半開區間
   `functions=(FunctionRange(entry, end, name), ...)` 描述。用 `bindings={pc: name}`
   命名外部直接呼叫。選定一個進入點後，其他已宣告的函式視為有名稱的被呼叫端。

SDK 與[外部位元組碼設定檔](../bytecode-profiles.md)共用解碼介面。
NeverD 驗證寬度、暫存值的資料流、分支目標、編碼重疊與呼叫繫結，建立可達的 LowIR
區塊，再將暫存器操作轉換成狀態 ABI。輸出反映外掛宣告的語意，並不證明符合硬體。

<!-- i18n-section: interfaces -->
## 檢視與介面

| 選項 | 用途 |
| --- | --- |
| `--list` | 列出架構 ID、位元組順序及反組譯／語意轉換能力，不需輸入檔 |
| `--view info` | 檔案區段、對映、欄位、標籤、函式範圍與容器中繼資料 |
| `--view disasm` | 線性反組譯，並列出已知長度但不支援的原因 |
| `--view check` | 驗證可達指令和控制流程並統計數量，不執行輸入 |
| `--view lowir` | 經驗證的可達指令及外掛提供的純量操作 |
| `--view cfg` | 轉換為 ABI 前的半開區塊及後繼邏輯 PC |
| `--view xrefs` | 依來源指令 PC 列出直接跳躍和呼叫，不含隱含的循序執行 |
| `--view pseudocode`（預設） | 含暫存器欄位的 HighC，供閱讀而非編譯 |
| `--view report --json` | 一次走訪取得虛擬碼、CFG、直接參照與可達反組譯 |
| `--view highc` / `--view llvmc` | 使用呼叫端提供的位元組狀態區產生 C；只有 `llvmc` 支援 `--optimize` |

`--arch ID` 選擇架構，`--offset N` 指定容器位移，`--entry PC` 指定邏輯進入點
（十進位或 `0x`）。`--entry 0x3a4` 可單獨查看第二個指令包。`--json` 產生結構化結果，
`-o PATH` 只建立新檔。若可達操作不受支援，整次還原失敗，不輸出部分程式碼。
輸入上限為 64 MiB。不執行指令或產生的 C。C 的 `LOAD`／`STORE` 使用呼叫端提供的
**主機位址**，不是模擬記憶體；詳見[狀態語意](../bytecode-profiles.md#semantic-contract)。

Python 的 `plugin.analyze(data, view="report", ...)` 回傳字典。`list`、`probe`、
`info`、`disasm` 只需 SDK。還原時使用內嵌宿主，或從 `neverd_plugin.ffi` 匯入
`HostAPI` 並傳入 `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`。
[C 介面](../../include/neverd/sdk/NeverDCAPIPlugin.h)在 `neverd_plugins_load_file` 和
`neverd_plugins_init` 後呼叫 `neverd_plugins_architecture_json_v1`。請求為
`{"schemaVersion":1,"view":"report"}`，可加 `architecture`、`entry`、`offset`、`optimize`。
空指標表示宿主錯誤，請查 `neverd_last_error`。否則讀取 JSON 的 `ok` 和 `text` 或 `error`。
用 `neverd_free_string` 釋放字串，最後終止外掛。

若使用工作台的**檔案工作階段**，先在同一工作階段載入並初始化外掛，再把
`{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}`
傳給 `neverd_session_set_load_options`，接著呼叫 `neverd_session_load`。
使用邏輯 PC 呼叫 `neverd_function_disasm_json`、`neverd_cfg_json` 和 `neverd_decompile`。
所有查詢完成前不要終止外掛。

<!-- i18n-section: zenella -->
## Zenella 範例與限制

介面卡 [zenella.py](../../pluginsdk/python/examples/zenella.py) 使用隨附的 [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) 解碼器（GPL-3.0-only）。保留 Python SDK 中與 `examples` 同層的 [neverd_zenella](../../pluginsdk/python/neverd_zenella/NOTICE) 目錄。只需註冊介面卡，不必安裝 Binary Ninja。

用**檔案 → 開啟**載入產生的範例。若更新嵌在另一個檔案中，在檔案偏移欄輸入標頭位置。**外掛程式 → Zenella** 顯示目前工作階段的唯讀報告。表格對應到資料，切換檔案時清除報告。

- `amd_zen1_ucode`、`amd_zen2_ucode`：在函式清單選擇 64 個指令包中的任一入口。空白鍵與 F5 沿可達路徑分析，包含跳到較早的指令包。`listing` 列出 ZenUtils 指令及 44 個邏輯比對暫存器。392 位元組狀態含 32 個暫存器、16 個區段基底與兩組旗標。條件 MOVXY、可變位移及循環位移都產生 LowIR。遇到未知效果、SCL/SCR 或外部 ROM 跳轉便停止還原。
- `amd_prezen_ucode`：K8/K10。比對 `0x40` 的原始三元組與 `0x15000` 的解碼鏡像。按空白鍵查看分支及處理常式路徑。資料運算語意未知，不提供 F5。
- `amd_zen5_ucode`：用 `layout` 和 `structure` 查看 CPUID、比對表、遮罩表、推測的運算元、NOP 連續區及結尾區。`flow` 和 `flow-detail` 為實驗性的序列順序報告，不是 CFG 或虛擬碼。加密內容只顯示原始結構。

「處理器選項」留空即依載入器決定配置（0x8015：31+31 個字，主體從 0x420 開始；0x8010：搜尋等分邊界）。要比較其他假設，重新開啟時填入下列選項。命令列把相同字串放在架構 ID 與冒號後。合成範例不會安裝或執行更新。

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

撰寫外掛時，`roots` 宣告共用程式碼範圍的標記入口，`data_base` 對應檔案資料，`reports` 提供具名文字。`graph_only=True` 時填寫 `transfers`：省略代表依序執行，`()` 代表停止，二元組依序指定跳轉目標及下一指令。`configuration` 提示可啟用 `load_configured`。

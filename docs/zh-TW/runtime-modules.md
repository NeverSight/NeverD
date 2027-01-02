**語言**：[English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← 文件索引](README.md)

# 明確的二進位模組與除錯資訊

> 本頁是[英文指南](../runtime-modules.md)的精簡版；完整契約、上限與所有操作請見英文指南。

`NeverDModules` 維護一份與格式無關的清單，登記呼叫端提供的二進位與除錯檔案；系統檔案與私有建置的模組使用同一介面。準備可以即時或延遲進行，除錯身分嚴格驗證，客體映射具有交易性，資源可在經過驗證的 CPU 停止點修復。C SDK、Python 繫結與 JSON Lines CLI 共用持久執行介面，支援 `buffer` 與 `linux-kernel` 兩種環境。Windows 驅動程式與 Ring3 配接器彼此獨立。

## 宣告並準備輸入

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

[設定結構描述](../../resources/modules/schema/modules.schema.json)規範此檔案。明確的絕對基準目錄用於解析相對路徑。註冊不存取任何檔案，因此檔案可以稍後再提供；未知欄位、重複 ID、無效策略與過多宣告會在讀取任何檔案之前失敗。

`prepareEager()` 把所有即時宣告當作一次清單更新來準備，只要有一個輸入失敗，整批都不會發布。模組的 `load` 會覆寫預設值 `eager`，`lookupSymbol(id, name)` 會依需求準備其模組；這些操作都不會映射客體位址空間，也不會執行初始化。`reviseUnprepared(id, image, optionalDebug)` 修正輸入從未發布過觀察結果的宣告，`attachDebug` 為既有觀察結果追加除錯資訊，`moduleOptionsFromFile(path)` 讀取有大小上限的 JSON 檔案，並用其 `base_directory`（否則用該檔案的父目錄）解析相對路徑。

## C SDK 與模組 CLI

包含 [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h)。`neverd_module_set_t` 是行程內的不透明 64 位元識別碼（0 無效，且絕不重複使用），不需要反編譯工作階段或 CPU 模擬。`neverd_module_set_create_v1` 接受大小精確的具版本結構，`neverd_module_set_from_file` 讀取具名設定，其餘操作（`add_json`、`revise_unprepared_json`、`prepare`、`prepare_eager`、`attach_debug_json`、`inspect_json`、`lookup_symbol_json`、`destroy`）都帶有 `neverd_module_set_` 前綴。失敗時回傳 0 或 NULL，並附帶歸呼叫端所有的 UTF-8 診斷（最長 64 KiB）；JSON 結果同樣歸呼叫端所有（最大 64 MiB），都用 `neverd_free_string` 釋放。對同一清單的並行操作會回報忙碌。

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

CLI 只呼叫這些函式：`inspect` 回報宣告而不準備輸入，`validate` 準備即時輸入，`lookup` 只準備被查詢的來源。結束碼 0 表示成功或找到，1 表示設定無效或操作失敗，2 表示查詢成功但無相符項目；JSON 輸出到 stdout，診斷輸出到 stderr。

## 檔案身分與生命週期

準備時會讀取有大小上限的來源位元組並保留私有唯讀副本，因此剖析、延遲的符號讀取與後續執行共用同一份快照。替換呼叫端的檔案不會改變已準備的觀察結果，副本會隨最後一個觀察結果一併刪除。`ModuleImage` 提供原始位元組、不可變的 `BinaryImage`、SHA-256 識別與除錯提供者，不擁有任何客體、行程、工作階段、CPU 或 OS 物件，而 `ModuleInstance` 提供特定於執行的繫結。呼叫端必須序列化操作；不會執行任何主機程式庫，也不會下載任何檔案。

## 明確的除錯檔案

`debug.kind` 選擇 `pdb`、`dwarf` 或 `map`。沒有宣告時模組只含映像，絕不搜尋建置路徑與相鄰檔案。已宣告的配套檔案具有權威性，也絕不退回其他格式：PDB 使用共用的 PE/PDB 身分載入器，拆分 DWARF 保留配套檔案的信任，MAP 只提供名稱，不含經驗證的 ABI 或配置宣告。`attachDebug(id, input)` 發布共用同一二進位快照的新觀察結果，附加失敗則不改變任何狀態。`lookupSymbol()` 回傳原始映像位址與符號種類，絕不回傳隱含選定的客體位址，有歧義的名稱會失敗。符號名稱與除錯資訊的存在都不授權原生執行。

## 檢查與上限

`inspect()` 與 `moduleSetJSON()` 從不實體化延遲輸入，並回報路徑、載入策略、準備狀態、大小、雜湊、格式、原始基底、CodeView 身分與提供者能力。`debug_loaded` 表示提供者已成功載入，而 `debug_identity_verified` 目前只適用於相符的 PDB。預設值為 256 個模組、每個映像 256 MiB、每個除錯檔案 512 MiB、保留的來源位元組共 1 GiB，以及每次查詢 1000000 個符號觀察結果；`limits` 可設定不超過結構描述上限的有限值，設定 JSON 限制為 2 MiB。

## 執行模組實例

`NeverDEmulationModules` 提供 `ModuleBindings`、`ModuleBinding`、`ModuleInstance` 與共用的資源請求路徑，不依賴 Windows。繫結會指定一個資源、一個實例 ID、客體名稱、範圍、位址空間，以及可選的基底與範圍，宣告它不讀取任何檔案。`materialize(batch, builder)` 先準備好每個觀察結果與映射計畫，再一併發布 RAM、實例狀態與匯出，`adopt(batch, validator)` 讓環境對其已擁有的映射固定觀察結果。沒有預設的 OS 載入器：重新定位、匯入、特權與執行階段資料的知識都由呼叫端的建構器負責。由 `lookupSymbol(instance, name)` 或 `lookupExport` 取得的匯出位址只是中繼資料，不授予讀取或執行權限。

## 資源請求與發布

`requestModule`、`requestDependency` 與 `requestAddress` 為每個繫結擁有者建立一個待處理請求。只有涵蓋該存取的、已宣告但未映射的範圍才會指明模組 ID，未知位址維持為不帶猜測檔名的 `UnmappedCandidate`，已完全映射的記憶體（含保護失敗）絕不會被重新歸類為缺失模組。`supply(token, batch, builder)` 在任何檔案 IO 之前驗證擁有者、版本與序號；提供失敗會保留請求與狀態，成功則一次性消耗權杖，已映射的實例絕不會被替換。`resolveModuleRequest` 在停止邊界上只執行一次解析器，絕不啟動執行、下載檔案或搜尋主機目錄。`ModulePublicationPreparer` 與 `ModuleMappingFinalizer` 讓配接器準備中繼資料並連結整批內容，`ModuleExport::Forwarded` 標記由環境解析的外部目標，`AddressSpace::prepareMappings` 無需暫時可寫映射即可發布最終權限，而來源、連結或修補準備失敗時不會發布任何內容。

## 經驗證的 CPU 資源停止

`BackendHooks::ResourcePause` 是可選的純粹受理策略，不得進行檔案 IO、解析模組或執行 CPU。只有隨後帶型別的 `ExecutionExitKind::ResourcePause` 才會發布最終的後端驗證，而 `ResourcePause` 記錄錯誤、存取、實際的 `ResumePC`、重新啟動種類與完整的所需權限遮罩。軟體 Unicorn x64 配接器受理取指邊界、純量整數 MOV/MOVZX/MOVSX/MOVSXD 載入，以及精確的 `REP MOVSB` 迭代，其他形態維持現有行為。暫停擱置期間會拒絕 CPU 修改與快照，`ExecutionSession::acknowledgeResourcePause()` 保留一個強制的接續 PC，下一次執行必須使用它。`ExecutionEnvironment::prepareExecution` 完成配接器中繼資料，`ExecutionEnvironment::prepareCPUEntry` 在每次進入 CPU 之前重新整理已提交 RAM 的 OS 投影，`SessionModelHooks` 則透過 `Stop`、`Emulate` 與 `Defer` 增加獨立的 OS 受理邊界。

ARM64 的 Unicorn 支援在對齊的位址恢復取指。對於 LDR 或 LDUR 系列的整數載入，若只讀取一個自然對齊的整數且不回寫基底暫存器，則可重試。

## 跨暫停的時間策略

`ExecutionBudget::create()` 維持絕對截止時間策略，`createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` 透過 `enterWork()` 範圍累計作用中的工作時間，因此停止的間隔不消耗時間。指令與事件額度會保留，且永不補充。這並不是對任意主機回呼的嚴格牆上時鐘上限。

## 持久執行 C API

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) 提供 15 個獨立於分析工作階段的執行匯出。大小精確的 `neverd_execution_options_v1` 包含 `struct_size`、有效的 `module_set` 控制代碼與必要的 `configuration_json`，呼叫端銷毀該控制代碼後，執行仍保有其來源狀態。設定包含明確的 `environment`，以及可選的 `run` 控制項與 `bindings`。`buffer` 類型接受呼叫端提供的指令與資料位元組，無需 OS 載入器。[`linux-kernel`](../linux-kernel.md) 環境可執行核心函式與模組。指定未知類型會回報錯誤。

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

區域必須是非空、頁面對齊且互不相交的 RAM 範圍，且位於記憶體上限之內；其 `permissions` 包含互不重複的 `r/w/x/u` 字母，`bytes_hex` 初始化有界的前綴。建立會映射初始 RAM，但不執行任何內容。到達 `stop_pc` 時，若已選擇則產生 `stopped` 階段，可選的有限呼叫計畫需要 `stack_base`、`stack_size` 與 `return_pc`。

| 操作 | 契約 |
|---|---|
| `create_v1`、`destroy` | 保留或釋放一個工作負載；過期或類型錯誤的識別會失敗 |
| `run_json` | 驅動執行直到下一個事件；失敗的客體是有效報告，而 API 失敗回傳 NULL |
| `state_json`、`request_pause` | 可在執行期間呼叫；暫停是協作式的 |
| `resume` | 從 Paused 變為 Ready，不執行也不補充配額 |
| `inspect_json`、`instances_json` | 狀態與已發布實例的停止快照 |
| `declare_binding_json`、`supply_json` | 宣告一個實例，或提供保留的權杖 |
| `invoke_json` | 以明確的 ABI 安裝一次有界呼叫 |
| `read_memory`、`write_memory` | 呼叫端擁有的有界緩衝區；已終止的執行拒絕寫入 |
| `lookup_symbol_json` | 回傳已映射實例的客體位址；無相符項目仍算成功 |
| `command_json` | 驗證一個命令封包，並透過相同的原語分派 |

所有操作名稱都帶有 `neverd_execution_` 前綴。呼叫期間輸入只是借用，錯誤與 JSON 結果是用 `neverd_free_string` 釋放的、歸呼叫端所有的字串。其他並行操作（包括呼叫期間的 destroy）會回傳忙碌，而 `state_json` 與 `request_pause` 略過忙碌保護。透過模組 API 新增來源不會改變任何客體實例，也不會恢復 CPU。緩衝區映射器只接受固定連結位址的映像，不含匯入、重新定位或重設基底請求，OS 重新定位、匯入與模型策略屬於另行註冊的配接器。停用 CPU 模擬時，這些匯出仍可連結，並回報執行已停用（見[停用功能的建置說明](../testing.md#runtime-module-resources-and-persistent-buffers)）。

## 互動式執行 CLI

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

CLI 先發出一筆帶初始停止快照的 `created` 記錄，然後每個 stdin 行讀取一筆 JSON 命令；`--modules` 可選。每筆命令需要非空的 `id` 與一個 `op`，回應帶有該 ID、`schema_version: 1`、`ok: true` 與一個 `result` 物件。ID 只用於關聯回應，絕不取代資源請求的權杖。操作失敗時發出 `ok: false` 與 `error` 字串，並保留工作負載。CLI 把原始位元組轉送給 `neverd_execution_command_json`，因此只有 SDK 負責受理與分派。

| `op` | 附加欄位 |
|---|---|
| `state`、`pause`、`resume`、`run`、`inspect`、`instances`、`modules`、`quit` | 無 |
| `declare` | `binding`：一個模組實例物件 |
| `supply` | `supply`：保留的 `token` 與 `bindings` 批次 |
| `invoke` | `invocation`：下文所述的有限呼叫物件 |
| `read` | `address`、`size` |
| `write` | `address`、`bytes_hex` |
| `lookup` | `instance_id`、`symbol` |
| `module_add`、`module_revise` | `module`：與模組 C API 相同的來源輸入 |
| `module_debug` | `module_id`、`debug`：明確的配套檔案描述元 |

收到上一筆回應後，再傳送下一筆相關命令：

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

使用上面的設定時，原始 Win64 函式把兩個引數相加並回傳 42。遇到 `awaiting_resource` 事件時，新增或修正來源，用該事件的確切權杖與明確繫結傳送 `supply`，然後再傳送一次 `run`。

一次 `run` 在工作執行緒上執行，使 `state` 與 `pause` 保持可用，因此回應可能亂序到達，必須依 ID 比對。`quit` 或 EOF 會請求協作式暫停並釋放兩個控制代碼，不會隱含恢復或重試。結束碼 0 表示傳輸工作階段成功，因此應從 `result.state` 讀取客體結果；啟動或 IO 錯誤的結束碼為 1，可復原的命令錯誤會使工作階段結束時的結束碼為 2。

## 共用的執行 JSON 協定

C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) 編解碼器位於 `NeverDEmulationWorkload`，是持久 C API 與 CLI 共用的協定邊界，`executionRunOptionsFromJSON` 只解碼控制選項。

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

時間策略為 `active_work` 或 `absolute_deadline`，解碼它既不建立也不重設預算。`executionSupplyFromJSON` 只接受 `token` 與 `bindings`，權杖由 `owner`、`version` 與 `sequence` 構成。`guestInvocationFromJSON` 需要明確的進入點與純量 ABI，即 `win64`、`linux_kernel_i386`、`linux_kernel_i386_cdecl`（所有引數皆透過堆疊傳遞）、`sysv_amd64` 或 `aapcs64`：空的 `instance_id` 選擇絕對客體位址，非空則使 `entry` 成為 RVA，緩衝區指標使用 `buffer` 與可選的 `offset`。所有輸入至多 2 MiB，未知或重複欄位、小數與 uint64 溢位會明確失敗，無號欄位接受 JSON 整數或十進位/`0x` 字串。編碼器回傳 `schema_version: 1`，並把每個 uint64 值寫成十六進位字串。

在 i386 核心中，每個客體位址與引數槽都佔 32 位元。用 `{"u64":"0x1234567800000001"}` 傳入 64 位元整數，並在呼叫物件中設定 `"return_u64":true` 以合併回傳的兩個字。為了將兩個字一起放入堆疊而略過的暫存器，也計入 64 個字的上限。

## 持久工作負載與環境

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) 持有一個 CPU、一個 `ExecutionSession`、預算、模組實例表與一個 [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h)。環境擁有規範的 OS 物件與階段狀態，只有執行本身執行 CPU，因此環境不得替換掛鉤、執行另一個 CPU 迴圈或確認資源停止。執行在建立時驗證階段清單與呼叫端的 `PauseStages`，`StageBoundary` 僅在被選中時暫停。同步生命週期如下：

- `create` 對環境初始化一次並回傳 `Ready`。
- `run` 要求處於 `Ready`，並回傳 `Paused`、`AwaitingResource`、`Completed` 或 `Failed` 事件。
- `resume` 把 `Paused` 變為 `Ready`。
- `supply(token, bindings)` 或成功的 `resolve` 把 `AwaitingResource` 變為 `Ready`，且不執行客體指令。
- `Completed` 與 `Failed` 拒絕恢復、提供以及客體記憶體修改。

檔案準備失敗會保留待執行的動作與請求，因此修正輸入不會重複已完成的工作。修復成功會確認停止並從 `ResumePC` 繼續，無效輸入或權杖會保留請求以便重試，無法復原的失敗與預算耗盡會終止執行。`state` 與 `requestPause` 是執行緒安全的，其他所有呼叫都需要呼叫端序列化。

## 選定階段的有限客體呼叫

`ExecutionRun::invoke(GuestInvocationRequest)` 在暫停於選定階段時啟動一次呼叫，並在不執行指令的情況下回傳 `Ready`；隨後由 `run`、資源提供、使用者暫停與 `resume` 驅動它。請求給出明確的 `IntegerCallingConvention`、絕對客體 `Entry` 或 `InstanceID` 加 RVA、純量引數、有界緩衝區與有限的上限，且不會猜測任何檔案位址或 ABI。環境的 `planInvocation` 提供私有的、已映射的 RAM 堆疊與可執行的返回邊界，`beginInvocation` 進入巢狀框架，到達保留的返回點時由 `finishInvocation` 恢復擁有權。隨後執行回傳 `Paused`，原因為 `InvocationComplete`，並附帶含有純量回傳值、緩衝區與計量資訊的 `GuestInvocationResult`。安裝後失敗、返回不平衡、上限耗盡或客體終止性錯誤會終止工作負載，而不是還原到更早的 CPU 快照。

## 驗證

使用 `NEVERD_ENABLE_CPU_EMULATION=ON` 與 `NEVERD_ENABLE_DRIVER_EMULATION=OFF` 建置，以測試獨立的 CPU 邊界。`NeverDModuleTests` 與 `NeverDModuleCAPITests` 涵蓋檔案資源與純 C 邊界，`NeverDExecutionRunTests`、`NeverDExecutionRunJSONTests` 與 `NeverDExecutionCAPITests` 涵蓋恢復、有限呼叫與嚴格的 JSON 受理，`NeverDExecutionCAPIDisabledTests` 與 `NeverDExecutionSDKDisabledTests` 涵蓋停用建置。這些檢查不能證明存在 OS 環境或 Ring3 執行階段。

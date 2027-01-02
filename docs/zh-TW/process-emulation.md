**語言**：[English](../process-emulation.md) | [简体中文](../zh-CN/process-emulation.md) | [繁體中文](process-emulation.md) | [日本語](../ja/process-emulation.md) | [한국어](../ko/process-emulation.md) | [Français](../fr/process-emulation.md) | [Deutsch](../de/process-emulation.md) | [Español](../es/process-emulation.md) | [Italiano](../it/process-emulation.md) | [Русский](../ru/process-emulation.md) | [العربية](../ar/process-emulation.md)

> 更新：poll/epoll 與緩衝 stdio 的目前行為見[共享契約](../linux-network-contracts.md#poll-and-epoll-waits)。本頁將 poll 限於零逾時及 GKI 的說明屬於先前子集。

[← 文件索引](README.md)

# 客體程序模擬

`neverd emulate` 會在明確指定的客體 OS 設定檔下執行映像。CPU 傳輸、映像解析、程序進入點與 OS 服務由不同邊界負責。啟用 `NEVERD_ENABLE_CPU_EMULATION=ON`；驅動程式模擬也會包含它。

首個設定檔 `linux-elf64-v1` 會在 CPL3 或 EL0 執行 x64/AArch64 ELF `ET_EXEC` 與可自行重定位的靜態 PIE `ET_DYN`。它載入真實 ELF 區段、建構初始堆疊、依指令量恢復執行，並處理明確的 Linux 系統呼叫要求。這是獨立程序模型，不是完整 Linux 發行版，也不保證任意 libc 二進位檔都能執行。動態連結、訊號、執行緒、檔案系統及不支援的服務都會明確失敗。

<!-- i18n-section: cli-sdk -->

## CLI 與 SDK

```bash
neverd emulate guest.elf --profile=linux-elf64-v1 \
  --options='{"backend":"auto","arguments":["guest","argument"],"environment":["MODE=test"],"instruction_limit":100000}'
neverd emulate guest.elf --profile=linux-elf64-v1 --options-file request.json -o report.json
```

以 `--options-file` 取代 `--options`，從檔案讀取一份 JSON 請求。指定 `-o` 時，報告寫入該檔案而非標準輸出，客體執行失敗或未完成時亦然。請求或寫入錯誤傳回 1。

相符的 Linux 主機選擇 KVM，相符的 Windows 主機選擇 WHP；其他主機／客體 ISA 組合使用 Unicorn。使用 `auto` 時優先使用主機的硬體虛擬化；主機無法提供時（無裝置存取權限、API 版本過舊、缺少能力或建置未包含），同一請求改由 Unicorn 執行，`backend_selection_reason` 寫明哪個虛擬化後端不可用及原因。明確指定的後端不會被替換：它不可用時即報錯。在 Windows 執行 ELF 時仍使用 Linux 程序模型。CPU 指令範圍與限制請見[CPU 執行](cpu-execution.md)。

Linux 設定檔執行與映像指令集對應的受檢使用者契約；`execution_contract` 指定其他契約時，會在任何客體程式碼執行前被拒絕。客體的 `CPUID`、`RDTSC` 與 `RDSSP` 讀取[受檢使用者處理器](cpu-execution.md)，因此 C 函式庫在每個後端上都選擇基線 SSE2 路徑。

CLI 輸出一份 JSON 報告。客體函式正常返回或客體程序以狀態 0 結束時，CLI 回傳 0；程序以非零狀態結束時回傳 2，執行未完成（含故障與限制）回傳 3，設定/API 無效回傳 1。實際客體狀態位於 `exit_status`。新增 C 入口 [`neverd_emulate_process_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) 接受 session、非空輸入路徑、明確設定檔與選用 options JSON。使用 `neverd_free_string` 釋放結果；NULL 表示設定失敗，可由 `neverd_last_error` 取得原因。客體故障或資源停止都會回傳報告。session 已載入的分析映像不需要，也不會被變更。

[`neverd_elf_dependencies_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) 在不載入、不執行的情況下回報 ELF 檔案的 Linux 動態連結需要什麼：架構、`PT_INTERP` 路徑（沒有則為 null）以及依檔案順序排列的 `DT_NEEDED` 名稱。呼叫端依自己的規則解析這些名稱，再透過 `linux_files` 提供檔案；引擎不讀取其他任何檔案。名稱不是合法 UTF-8 時會失敗，因為 interpreter 會逐位元組開啟它們。Python 中對應 `Session.elf_dependencies`。

```python
report = session.emulate_process(
    "guest.elf", "linux-elf64-v1",
    '{"backend":"unicorn","arguments":["guest"],"environment":[]}',
)
output = bytes.fromhex(report["stdout_hex"])
```

<!-- i18n-section: options-results -->

## 選項與結果

選項是 JSON 物件，中繼資料上限為 64 KiB，總大小上限為 34880 KiB。經驗證的 Android DEX、日誌寫入資料、Linux 一般檔案、標準輸入和離線 TCP/UDP 資料，每個位元組的兩個十六進位字元不計入中繼資料。TCP 和 UDP 共用 1 MiB 的解碼資料額度。對端位址和 JSON 跳脫開銷仍計入中繼資料。未知/null 欄位、型別錯誤、字串內嵌 NUL、非正數限制都會遭拒。

| 選項 | 預設值 | 契約 |
|---|---|---|
| `backend` | `auto` | `auto`、`unicorn`、`kvm` 或 `whp` |
| `arguments` | 輸入檔名 | 完整 argv，包含 argv[0]；空值採預設值 |
| `environment` | `[]` | 明確的客體字串；不繼承主機環境 |
| `instruction_limit` | 100000 | 共用的已准入指令嘗試數 |
| `event_limit` | 10000 | 系統呼叫事件數，在 OS 服務處理前扣除 |
| `timeout_microseconds` | 5000000 | 程序設定完成後開始的單調 deadline |
| `memory_limit` | 67108864 | 實體／對映記憶體預算 |
| `stack_size` | 1048576 | 預算內按頁對齊的堆疊 |
| `output_limit` | 1048576 | 擷取的 stdout/stderr 總位元組數 |
| `instruction_quantum` | 1024 | 交還 runtime 前的准入間隔 |
| `linux_kernel` | 未提供 | 明確的 GKI 分支、固定客體工作清單、已宣告的 uname 身分或核心介面缺失觀察值 |
| `linux_priority` | 未提供 | 明確的逐任務 nice 值與原始 Linux 優先權服務所需的呼叫者權限 |

`schema_version` 為 1。結果包含 profile、架構、所選後端與原因、`stop_reason`、可為 null 的 `exit_status`、診斷、進入／目前 PC、計數器、服務記錄與最後的型別化 CPU exit。位址、syscall 編號、參數暫存器及原始回傳位元均為**不含** `0x` 的十六進位字串；`stdout_hex`／`stderr_hex` 保留 NUL 與無效 UTF-8。syscall 結果為 null 表示沒有建模回傳值（例如 exit 或不支援要求），不代表成功回傳 0。

<!-- i18n-section: linux-semantics -->

## Linux 設定檔語意

`writev` 在 x64/ARM64 與 Android Bionic 中共用上述輸出物件。它先匯入最多 1024 個來賓 `iovec`，負長度回傳 `EINVAL`，驗證使用者位址範圍，再套用 Linux 按頁對齊的傳輸上限。無效描述符先於向量存取回傳 `EBADF`；不可讀的描述符表回傳 `EFAULT`，不產生輸出。後續資料頁故障保留已複製的前綴。輸出預算在發布前涵蓋整個向量與兩個輸出串流。`write` 和 `writev` 使用描述符的低 32 位；向量數量也遵循 Linux 的 32 位匯入規則。僅 Bionic 將原始負錯誤碼轉換成 `-1` 與 `errno`。`LinuxOutputNativeTests` 在本機 Linux 上以一般檔案重新導向執行十個原創案例；模擬的 x64/ARM64 案例另驗證預算。請見 [Linux 向量匯入契約](https://github.com/torvalds/linux/blob/v6.12/lib/iov_iter.c)。

OS 政策重用既有 ELF 載入器解碼的 program headers。它驗證 ABI 標籤、區段對齊、已對映的 program-header tables 和使用者位址範圍。通用對映計畫會在配置前檢查範圍、權限、重疊和預算，且只公開完全準備好的私有位址空間。保留檔案頁面前／尾位元組、將 BSS 清零、遵循區段權限並為堆疊保留 guard gaps。頁面重疊版面與矛盾 header 會被拒絕，不會猜測。

靜態 PIE 使用至少 `0x40000000` 的確定性 load bias，並依較大的 `PT_LOAD` 對齊需求提高。所有對映區段、入口 PC、`AT_PHDR`/`AT_ENTRY` 使用相同 bias；原始 program header 值不變，且無 interpreter 時 `AT_BASE` 為 0。對映來源明確採用原始檔案位元組，不包含分析階段 pointer fixup；客體啟動必須自行執行 relocation 與初始化。Loader 從有界的原始檔案記錄解碼 `PT_DYNAMIC`，不依賴 section header。若存在，table 必須可讀、正確終止且最多 4096 筆。帶 `PT_INTERP` 的程式經由該 interpreter 進入：它必須是 `linux_files` 中路徑完全一致的檔案，模型從不讀取主機路徑，也不自帶 dynamic linker。interpreter 必須是同一架構、自身不帶 `PT_INTERP` 的 `ET_DYN` 映像；它依其段對齊對映在首個 mmap 位址 `0x100000000`，並像 Linux [`load_elf_binary`](https://github.com/torvalds/linux/blob/v6.12/fs/binfmt_elf.c) 那樣以該 bias 作為 `AT_BASE` 進入。程式自己的 `AT_PHDR`、`AT_ENTRY` 保留在輔助向量中，program break 跟隨程式。相依項由 interpreter 從 `linux_files` 載入；沒有 `PT_INTERP` 時仍拒絕外部 dependency/filter/audit 標籤，因為沒有人會載入它們。

初始堆疊包含對齊的 argc/argv/envp/auxv、PHDR/PHENT/PHNUM、entry、頁面大小與 identity 值。模型 PID/TID/UID/GID 均為 1000。為了可重現，`AT_RANDOM` 使用輸入 SHA-256 的前 16 個位元組；這是確定性模型政策，不是密碼學熵。x64 上 `AT_HWCAP` 是受檢使用者處理器的 CPUID 葉 1 EDX，與 Linux 的回報方式一致；`AT_HWCAP2` 及 AArch64 的值為 0。沒有 vDSO。

已實作 `write`、`exit`、`exit_group`、`getpid`、`gettid`, `mmap`, `mprotect`, `munmap`, `brk`，編號分別採用 [x64](https://github.com/torvalds/linux/blob/master/arch/x86/entry/syscalls/syscall_64.tbl) 與 [ARM64](https://github.com/torvalds/linux/blob/master/include/uapi/asm-generic/unistd.h)。x64 SYSCALL 返回時會套用 RCX/R11 clobber、RAX 與下一個 PC；ARM64 使用 x8 作為編號，x0 作為結果。未知呼叫會以 `unsupported_service` 停止，絕不執行主機 syscall。

另外實作了 `set_tid_address`、`set_robust_list`、`prlimit64` 與 `getrandom`。`set_tid_address` 記錄該字並回傳呼叫者的 TID；`set_robust_list` 只接受 24 位元組的 LP64 串列頭，否則回傳 `EINVAL`。多執行緒工作負載中某個任務結束時，其 `clear_child_tid` 字會被清零，並像 Linux 一樣忽略故障；若穩健串列仍持有 futex 或待處理的鎖，工作負載會停止，因為 owner-died 走訪尚未建模。`prlimit64` 依 ID 尋找任務（否則回傳 `ESRCH`），檢查資源（16 以上回傳 `EINVAL`），再複製舊限制：`RLIMIT_STACK` 是固定且不會成長的 `stack_size` 對映，`RLIMIT_NOFILE` 是 `linux_files.descriptor_limit`；其他資源與所有寫入限制的請求都會停止。`getrandom` 依 Linux 的方式驗證旗標，將長度限制在傳輸上限內，並在複製前檢查整個範圍；已複製部分之後的故障回傳該前綴。其位元組來自確定性的模型串流：第 N 區塊是對輸入的 SHA-256 加上以 64 位元小端整數表示的 N 計算出的 SHA-256。與 `AT_RANDOM` 一樣，這是明確可重現的模型熵，不是密碼學隨機數，請求也從不阻塞。參見 Linux 的 [getrandom](https://github.com/torvalds/linux/blob/v6.12/drivers/char/random.c)、[prlimit64](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c) 與[穩健串列](https://github.com/torvalds/linux/blob/v6.12/kernel/futex/core.c)實作。

在 Linux 和 Android 上，`getppid` 傳回 `linux_files.dynamic_proc.parent_pid`。`prctl` 的 `PR_SET_NAME` 最多複製 15 位元組的執行緒名稱，`PR_GET_NAME` 會寫出 16 位元組並在尾端補零。初始名稱來自 `dynamic_proc.name`，子執行緒繼承建立者當時的名稱。可用 `/proc/thread-self/comm` 檢查目前執行緒的名稱。`get_robust_list` 依本機 TID 查詢，0 代表目前執行緒。它先寫入長度 24，再寫入串列頭指標，兩者各佔 64 位元。

`getresuid` 和 `getresgid` 依實際、有效、已儲存的順序寫入 3 個 32 位元 ID，值皆為 1000。後續寫入失敗時會保留已寫入的資料。`linux_files.dynamic_proc` 可分別提供 `groups`、`process_group_id` 和 `session_id`，供 `getgroups`、`getpgid`/`getpgrp` 和 `getsid` 查詢。`[]` 表示沒有附加群組。若缺少對應的觀測值，本機查詢會停止。arm64 透過 `getpgid(0)` 查詢呼叫端的行程群組。兩種架構的 Bionic 都支援 `getpgrp()`。

查找路徑時，從根目錄、目前工作目錄或支援的目錄描述元開始。對沿途有中繼資料的每個目錄，依序選取擁有者、相符的主要或附加群組、其他使用者的權限位元。若所選類別沒有搜尋權限，即使下一項不存在也傳回 `EACCES`。相對路徑不會重新檢查起點以上的目錄。

靜態 `PT_TLS` 樣板會視為 loader 提供的事實加以驗證：單一樣板、有限的檔案／記憶體範圍、相符對齊及可讀的初始化位元組。客體啟動會配置並初始化 TLS 區塊、安裝 thread pointer；Linux 模型不會虛構 libc 專用 TCB/DTV。這讓 freestanding 程式支援 compiler-generated local-exec TLS。Dynamic TLS 由載入的 interpreter 自行設定；OS 執行緒仍是獨立工作。

x64 的 `arch_prctl` 支援 `ARCH_SET_FS`、`ARCH_GET_FS`、`ARCH_SET_GS`、`ARCH_GET_GS`。Set 可接受尚未對映的 user-range 基底，後續解參照仍會檢查權限。kernel-range 基底回傳客體 `EPERM`；無效 Get 目標回傳 `EFAULT`，不觸發 CPU fault。其他操作明確失敗。ARM64 啟動以 `MSR` 安裝 `TPIDR_EL0`；`MRS`、FS/GS 記憶體存取與內容還原會跨執行量和 backend 入口保留 thread pointer。這本身不實作 thread scheduler。

描述元 1、2 是虛擬位元組 sink。`write` 會驗證可讀的 user pages；若後續頁面無法存取，回傳可讀前綴；若沒有任何位元組可讀，回傳客體 `EFAULT`。錯誤描述元回傳 `EBADF`；零位元組寫入仍檢查使用者位址範圍，但不要求頁面已映射，也不讀取資料。此處不模擬 Linux pipe 原子性或檔案物件。輸出超過限制時，會在發布寫入前停止。

匿名記憶體服務與映像、堆疊共用行程位址空間及實體記憶體預算。`mmap` 接受 `MAP_PRIVATE | MAP_ANONYMOUS`，可附加 `MAP_FIXED` 以及 Linux 對私有對映忽略的 `MAP_DENYWRITE`、`MAP_NORESERVE`，權限為一般 `PROT_NONE`、`PROT_READ`、`PROT_READ | PROT_WRITE`、`PROT_READ | PROT_EXEC` 或可讀的 RWX。空閒且頁對齊的提示位址會被採用；否則先從 `0x100000000`、再從最低使用者位址搜尋空隙，並保留堆疊保護區。此確定性配置不模擬 Linux ASLR。新頁各自配置並清零；部分解除映射能回收未被固定的頁。CPU 投影或仍持有的 backing view 可將退役配置的生命週期延長至自身釋放時。

長度向上取整至頁。`munmap` 允許空洞及重複移除；`mprotect` 遇到空洞前會修改已映射前綴，再回傳 `ENOMEM`。`PROT_NONE` 保留配置與位元組，但禁止客體存取。原始 `brk` 成功時回傳請求的位元組邊界，失敗時回傳舊邊界，不採用 libc 包裝器的零／負一慣例。初始 break 為頁對齊的映像結尾。成長受其他映射及預算限制；縮減保留剩餘部分頁的位元組。支援子集的規則與錯誤優先序遵循 Linux [映射](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c)及[保護](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c)服務。

`MAP_FIXED` 先對超出使用者範圍的區間回傳 `ENOMEM`，再對未對齊位址回傳 `EINVAL`、對低於 `0x10000` 的位址回傳 `EPERM`，所有其他檢查通過後才取代該處原有對映。被取代的頁在記憶體預算中按已釋放計算；取代後仍超出預算時回傳 `ENOMEM` 並保留這些頁，與 Linux 位址空間限額拒絕時一樣。若隨後配置新頁失敗，該範圍將保持未對映。取代堆疊、堆疊保護區、裝置或 GPU 物件會停止。`linux_files` 中檔案的私有對映在建立時複製其位元組：檔案結尾之前是檔案內容，最後一頁其餘部分為零，完全超過檔案結尾的頁不可存取，之後無論設定何種保護都保持不可存取（Linux 在存取時發出 SIGBUS）；`MAP_FIXED` 與 `munmap` 會取代這些頁，dynamic linker 先對映程式庫的整個範圍再逐段覆蓋時正是如此。未對齊的偏移在查找描述元之前就回傳 `EINVAL`。放置之後，最後一頁超過最大檔案偏移時回傳 `EOVERFLOW`；接著檔案必須可讀，因此宣告為管道的輸出串流回傳 `EACCES`，宣告為管道的輸入串流、目錄、epoll 與行程描述元沒有對映操作（`ENODEV`）。對映可寫的記憶體檔案、裝置、proc 檔案、通訊端或未宣告的標準串流會停止，對檔案頁執行 `madvise(MADV_DONTNEED)` 也會停止。`pread64` 依偏移讀取而不移動游標：負偏移回傳 `EINVAL`，管道回傳 `ESPIPE`，目錄回傳 `EISDIR`。`ptrace(PTRACE_TRACEME)` 使父行程成為該任務的追蹤者，只成功一次，之後回傳 `EPERM`，與未在除錯器下啟動的程式相同；受追蹤任務之後的信號停止要等待追蹤者，而追蹤者未建模，因此向它遞送 SIGKILL 以外的信號會停止。其他 ptrace 請求會停止。參見 Linux 的 [mmap](https://github.com/torvalds/linux/blob/v6.12/mm/mmap.c) 與 [ptrace](https://github.com/torvalds/linux/blob/v6.12/kernel/ptrace.c) 實作。

呼叫端是行程唯一的任務時（此處每個原始 Linux 行程皆然）會回應 `futex`，遵循 [`kernel/futex`](https://github.com/torvalds/linux/tree/v6.12/kernel/futex)。對帶逾時的命令先複製並驗證逾時（`EFAULT`、`EINVAL`）；對不依即時時鐘計時的命令使用 `FUTEX_CLOCK_REALTIME`，或使用未知命令，回傳 `ENOSYS`；空位元集或未對齊的字回傳 `EINVAL`，超出使用者範圍的字回傳 `EFAULT`。喚醒隨後找不到等待者，回傳 0；共享喚醒先要求其頁存在（`EFAULT`），私有喚醒則不要求。等待會讀取該字（`EFAULT`），值不同時回傳 `EAGAIN`；值相同時呼叫端會進入睡眠且沒有其他任務能喚醒它，因此執行停止，帶逾時的等待同樣停止。作用於其他任務的重新排隊、喚醒操作與優先權繼承命令會停止；Android 客體有多個任務時，任何 futex 也會停止。

一般檔案與匿名記憶體的共享映射，向下成長、大頁、記憶體鎖定、保護鍵、僅執行／僅寫入策略及其他旗標均明確不支援：在發布效果或建立回傳值前停止。支援子集內的一般範圍、長度及對齊錯誤會回傳客體錯誤，允許繼續執行。任何記憶體服務均不會將客體指標或映射請求轉交主機 OS。

Linux LP64 和 Android 原生行程的客體分頁大小預設為 4096 位元組。AArch64 也接受 16384 和 65536。ELF 區段、裝置記憶體映射和分頁駐留觀測值須符合指定大小。KGSL 僅支援 4096 位元組。

```json
{"linux_kernel":{"page_size":16384}}
```

`sched_yield` 傳回 0。Linux 只有一個客體工作時會立即繼續。Android API 28 的原始系統呼叫、`syscall` 與同名 Bionic 函式都會先寫回結果，再讓下一個可執行的客體執行緒執行。若沒有其他執行緒就緒，呼叫端會立即繼續。總指令預算不會重設。

選用的 `linux_kernel.cpu` 和 `linux_kernel.sysinfo` 為 `getcpu`、`sched_getaffinity`、`sysinfo` 和 Bionic 提供客體觀測值。範例中有 6 個 CPU 上線，初始遮罩允許 CPU 2、3。使用 `sched_setaffinity` 前，請在 `allowed_cpus` 中逐一列出允許使用的上線 CPU 及其 NUMA 節點。新執行緒繼承建立者當時的遮罩，之後可各自調整。若遮罩排除了目前的 CPU，執行緒會移至允許範圍內編號最小的 CPU。查詢不讀取主機狀態。

```json
{"linux_kernel":{
  "cpu":{"current":3,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0},
                         {"cpu":5,"node":1}]},
  "sysinfo":{"uptime":2700,"loads":[32768,65536,98304],
             "totalram":8589934592,"freeram":1073741824,
             "sharedram":4194304,"bufferram":67108864,
             "totalswap":2147483648,"freeswap":1073741824,
             "procs":143,"totalhigh":0,"freehigh":0,"mem_unit":1}
}}
```

`rseq` 在 x86-64 和 arm64 的系統呼叫號碼分別為 334 和 293。`prepare_linux_process.py` 只在 `CONFIG_RSEQ=n` 時自動標記為不可用，缺少設定則保留未知狀態。啟用時請提供 `linux_kernel.cpu`，並在 `linux_kernel.rseq` 指定 `abi` 與 `clear_on_register`。GKI 到 6.1 使用 `cpu_id`，從 6.6 起使用 `extended`。`extended` 和 `v2` 都要為每個允許的 CPU 提供 `mm_cids` 項目。執行緒各自註冊，遷移後更新註冊區。若需中斷臨界區，則以 `unsupported_service` 停止。[範例與對齊要求](../process-emulation.md)。

```json
{"linux_kernel":{
  "cpu":{"current":2,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0}]},
  "rseq":{"abi":"extended","clear_on_register":true,
          "mm_cids":[{"cpu":2,"mm_cid":1},{"cpu":3,"mm_cid":0}]}
}}
```

選用的 `linux_kernel` 輸入記錄明確觀測到的核心介面缺失。例如，沒有 `pidfd_open` 實作的測試夾具使用：

```json
{"linux_kernel":{"unavailable_syscalls":["pidfd_open"]}}
```

選定的原始呼叫在引數檢查前回傳 -ENOSYS，與核心入口缺失一致，不建立描述符，也不修改客體記憶體。Bionic 的 `syscall` 包裝器保留通常的 -1/errno 轉換。省略輸入或使用空清單時，此介面仍停在原有的未支援邊界；其他未知呼叫不會變成 ENOSYS。接受 `pidfd_open`、`rseq`、`close_range`、`epoll_pwait2`、`statx` 與 `faccessat2`，未知名稱、重複項目和錯誤型別皆被拒絕。C 函式庫在啟動時註冊 rseq，收到 ENOSYS 後不使用它繼續執行，與未啟用 `CONFIG_RSEQ` 的核心上一樣。輸入不推導核心版本、主機可用性或可運作的 pidfd 實作。參見[核心缺失呼叫實作](https://github.com/torvalds/linux/blob/master/kernel/sys_ni.c)。

選用的 `linux_kernel.uname` 物件宣告 `uname` 回報的身分：恰好包含 `nodename`、`release`、`version` 與 `domainname`，每項最多 64 位元組（核心的 `__NEW_UTS_LEN`）且不含 NUL。系統名稱為 `Linux`，機器名稱取決於客體架構（`x86_64` 或 `aarch64`）。`uname` 複製整個以 NUL 填充的 utsname；不可寫的緩衝區回傳 `EFAULT`，部分可寫的會停止。沒有該宣告時呼叫會停止，因為從不讀取主機身分。C 函式庫會將 release 與其支援的最舊核心比較。參見 [newuname](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c)。

明確的 `linux_kernel.gki` 選擇 5.10 至 6.18 的已發布 Android common 核心分支。實作子集包含存活模型行程及明確目錄內客體任務的 `pidfd_open`，以及依版本選取的向量匯入；它與 `linux_files` 共用描述元表，Bionic 與原始陷阱共用所有權及錯誤順序。GKI 不得與 `pidfd_open` 缺失觀測同時選擇。選用的 `linux_kernel.tasks` 陣列宣告其他存活任務的封閉固定目錄，例如 `{ "id": 2000, "group_leader": true }`。省略陣列時，其他目標查詢仍不支援；空陣列只確認目前執行的群組首領。PID 不在已宣告目錄時回傳 ESRCH。目錄與優先權觀測必須一致，且不能搭配協作式 Android 客體執行緒。Android API 等級不選擇核心。請參閱[已發布 GKI 契約](android-gki-kernels.md)，包含八個固定原始碼版本、描述元行為、測試及剩餘範圍。

Linux ELF64 與 Android API 28 共用兩組選用的工作觀測值。下例提供本行程與子行程的資源計數及主執行緒的排程參數。這些值由情境提供，在多次查詢間維持不變。

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":2}]},
 "linux_kernel":{
   "resource_usage":{
     "elapsed_ticks":9001,
     "self":{"user_ns":22999000,"system_ns":4000000,"maxrss_kib":8192,
             "minflt":42,"majflt":0,"inblock":2,"oublock":0,"nvcsw":6,"nivcsw":1},
     "children":{"user_ns":0,"system_ns":0,"maxrss_kib":0,
                 "minflt":0,"majflt":0,"inblock":0,"oublock":0,"nvcsw":0,"nivcsw":0}},
   "scheduling":[{"id":1000,"policy":0,"priority":0,"reset_on_fork":false,
     "rr_interval_ns":0,
     "attributes":{"runtime_ns":4000000,"deadline_ns":0,"period_ns":0,
                   "util_min":0,"util_max":1024,"deadline_flags":0}}]}}
```

- [`getrusage`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1694-L1788) 讀取 `linux_kernel.resource_usage.self`、`children` 或 `threads` 中呼叫執行緒的記錄。每筆需填九個計數，執行緒另有 `id`。144 位元組的結果中，CPU 時間截斷至微秒，未使用的欄位為零。`maxrss_kib` 以完整的來賓分頁計算，單位為 KiB，執行緒與行程的值相同。
- [`times`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L970-L992) 傳回 `elapsed_ticks`。指標非空時也需要 `self` 和 `children`，以 100 Hz 計算兩者的使用者與核心時間，寫入 32 位元組，與 `linux_time.tick_hz` 無關。範例結果為 `[2,0,0,0]`。
- [`sched_getscheduler`、`sched_getparam` 和 `sched_getattr`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L958-L1091) 按工作 ID 查詢 `linux_kernel.scheduling`。0 指呼叫者，其他 ID 必須是存活的本機執行緒或 `linux_kernel.tasks` 中的工作。事先提供的觀測值不會建立執行緒。FIFO 和 RR 優先順序為 1 至 99，其他為 0。`reset_on_fork` 設定策略結果的 `0x40000000` 位元與屬性旗標的第 0 位元。
- `sched_getattr` 需要 `attributes` 的六個欄位。一般、批次、閒置與支援的擴充策略採用 `linux_priority` 中的當前 nice 值，會反映 `setpriority` 的變更。使用率須滿足 `0 ≤ util_min ≤ util_max ≤ 1024`。只有期限排程使用 `deadline_ns`、`period_ns` 與 `deadline_flags`（遮罩 `0x6`）。呼叫旗標須為零，長度為 48 位元組到一個來賓分頁，最多寫入 56 位元組，`size` 表示寫入的長度，尾端維持原值。

缺少觀測值時該服務會停止。使用封閉的工作目錄時，查無 ID 會傳回 `ESRCH`。Android 的前四個呼叫也能使用 [Bionic 同名函式](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT)。`sched_getattr` 使用原始系統呼叫或 `syscall`。

[`sched_rr_get_interval`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1475-L1526) 從 `linux_kernel.scheduling` 讀取目標工作的 `rr_interval_ns`。零是有效值，省略此欄位時查詢會停止。LP64 的 `timespec` 依序記錄整秒與剩餘奈秒。Android 也支援 Bionic 同名函式。

選用的 `linux_priority` 宣告與呼叫者 UID 相同的測試工作之 nice 狀態。Linux ELF64 與 Android 的原始 `setpriority` / `getpriority` 共用此狀態，不改變宿主優先權。

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":0}],
                   "cap_sys_nice":false,"rlimit_nice":0}}
```

工作 ID 是互不重複的正有號 32 位元值；初始 nice 為 -20..19，`rlimit_nice` 為 0..40。`cap_sys_nice` 與 `rlimit_nice` 預設分別為 false 與 0。新的 Android 執行緒會複製建立者當前的 nice 值，之後各自變更，互不影響。查詢已結束的執行緒會傳回 `ESRCH`。若 nice 不明或選擇 PRIO_PGRP / PRIO_USER，則以不支援的服務停止。PRIO_PROCESS 的 who=0 選擇目前客體工作，否則選擇指定工作。無效選擇器回傳原始 -EINVAL；設定要求將有號 32 位元 nice 限制於 -20..19。降低 nice 值需要 CAP_SYS_NICE 或足夠的 RLIMIT_NICE；拒絕時回傳原始 -EACCES 且不修改狀態。原始查詢回傳 `20 - nice`，保留核心 40..1 編碼，並非 libc 轉換後的結果。

[Linux setpriority/getpriority](https://man7.org/linux/man-pages/man2/setpriority.2.html).

`linux_signals` 明確提供程序層級的初始訊號處置。缺少項目表示未知，不代表 `SIG_DFL`；明確的空清單允許在不查詢舊值的情況下安裝新處置。五個欄位均必填，四個動作欄位為無號 64 位元值，超出 JSON 精確整數範圍時使用十進位字串。

```json
{"linux_signals":{"actions":[
  {"signal":11,"handler":0,"flags":0,"restorer":0,"mask":0}
]}}
```

訊號編號為 1–64。`rt_sigaction` 與 Bionic 共用狀態，結構配置和錯誤順序依各自介面處理。不實作待處理訊號、投遞、處理函式呼叫或執行緒訊號遮罩，也不使用宿主處理函式。參見[完整契約](../process-emulation.md#linux-profile-semantics)。

<a id="windows-pe64-profile"></a>

`linux_kernel.gki` 顯式選擇 5.10–6.18 已釋出分支，控制 `pidfd_open` 與版本化向量匯入；Android API 級別不選擇核心。`linux_kernel.tasks` 是可選的固定存活任務清單，條目如 `{ "id": 2000, "group_leader": true }`；省略時外部目標仍不支援，空陣列僅含當前組首領，清單外 PID 返回 ESRCH。任務與優先順序觀察值須一致，且不能組合協作式 Android 執行緒。描述符與 `linux_files` 共用表；GKI 與顯式缺失 pidfd 觀察值不能並存。參見[完整契約與限制](android-gki-kernels.md)。

該 GKI 子集還支援已觀察的程序 CPU 時鐘，以及零超時 pidfd `ppoll`。後者要求顯式零 timespec、空臨時掩碼和 `linux_files` 描述符限額；僅按序寫 `revents`，不回寫超時或推進牆鍾。已關閉描述符返回 POLLNVAL，已觀察的存活 pidfd 無就緒狀態；阻塞等待和其他型別的就緒狀態仍不支援。

<!-- i18n-section: linux-clocks -->

## 明確提供客體時鐘

選用的 `linux_time` 為 Linux 系統呼叫與 Android Bionic 提供固定時鐘輸入。模型不讀取主機時鐘、不隨指令執行推進時間，也不猜測預設時間。

```json
{"linux_time":{"clocks":[
  {"id":0,"seconds":"4294967297","nanoseconds":987654321},
  {"id":1,"seconds":123,"nanoseconds":456789}],
  "timezone":{"minutes_west":-60,"dst_time":0}}}
```

時鐘輸入包括靜態 ID 0–9、11，以及顯式 GKI 支援的負數編碼程序 CPU 時鐘。PROF、VIRT、SCHED 獨立，當前程序別名共用樣本；重複身份、未知 ID 或超過 16384 個觀察值均拒絕。外部程序須在固定清單中宣告為存活組首領。秒數為有符號 64 位，CPU 時鐘須非負，納秒範圍為 `[0, 1000000000)`；JSON 整數限於 `±9007199254740991`，十進位制字串保留完整範圍，時區為有符號 32 位。C++ 使用 `ProcessOptions::LinuxTime`；其他 OS 配置拒絕此選項。

`advance_on_idle: true` 顯式啟用 x64／ARM64 的相對 `nanosleep`，包括 Android 命名及 variadic 包裝。牆鍾 ID 0、1、4、7 隨虛擬空閒時間推進，程序 CPU 樣本可同時存在且保持固定；其他時鐘不接受此策略。已阻塞執行緒保留原服務，其他可執行執行緒先執行；全部阻塞時推進至最早期限，單執行緒直接推進。指令執行不增加時間或 CPU 用量。

原始 `clock_nanosleep`（x64 230、ARM64 115）先檢查時鐘：未知時鐘回傳 `EINVAL`，執行緒 CPU 時間、monotonic raw 與 coarse 時鐘回傳 `EOPNOTSUPP`。realtime、monotonic、boottime 或 TAI 上的相對睡眠遵循 `nanosleep` 策略；其他時鐘及有效的 `TIMER_ABSTIME` 請求明確停止。x64 `alarm` 與 x64／ARM64 `getitimer`／`setitimer` 共用一個依已流逝虛擬時間計時的 `ITIMER_REAL`；回報值截斷至微秒，`alarm` 依 Linux 規則向上取整。會到達已設定期限的時間推進在任何時鐘變動前停止，因為 SIGALRM 投遞尚未建模；`ITIMER_VIRTUAL` 與 `ITIMER_PROF` 停止。

`clock_gettime` 取 ID 的低 32 位有符號值，在目標複製前檢查類別、任務及觀察值；非法類別／外部目標可返回 `EINVAL`，有效樣本的目標複製可返回 `EFAULT`。缺少觀察值或遇到基於 FD 的動態時鐘時明確停止。原始陷阱保留負錯誤，Bionic 單獨轉換 errno。已有 `gettimeofday` 與 `time` 的有序寫入及部分故障規則仍適用；參見[已釋出 GKI 時鐘契約](android-gki-kernels.md)與[完整時鐘規則](../process-emulation.md#explicit-guest-clocks)。

基於 FD 的時鐘仍不支援。編碼的執行緒 CPU 時鐘會檢查本機執行緒的生命週期。ID 3 指向呼叫該函式的執行緒。

`clock_getres` 在輸出指標為空時仍會檢查時鐘是否有效。一般系統時鐘的解析度由 `hrtimer_resolution_ns` 指定，低解析度時鐘、PROF 和 VIRT 使用 `tick_hz` 計算。SCHED 固定為 1 奈秒。鬧鐘需要已知的 RTC 狀態。

```json
{"linux_time":{"tick_hz":300,"hrtimer_resolution_ns":1,"alarm_rtc":false}}
```

<a id="explicit-memory-files"></a>

<!-- i18n-section: linux-files -->

## 明確的記憶體檔案

在 `linux_files` 內設定 `"memfd":{"device":7,"write_limit":131072,"count":3}`，並在 `linux_time.clocks` 中提供 `CLOCK_REALTIME`。每次成功的 `memfd_create` 會消耗一個名額，關閉後名額不恢復。正整數 `count` 預設為 1，與 `file_creations` 合計最多預留 64 個物件，仍受 256 個檔案的總數限制。每個物件從 16 MiB 總預算中預留正整數 `write_limit` 加 257 位元組。

名稱可以為空或包含斜線，最長 249 位元組且不含結尾 NUL。同名建立得到獨立的未連結檔案。啟用 `dynamic_proc_fds` 後，`a/b` 顯示為 `/memfd:a/b (deleted)`，不能按此名稱開啟。複製描述符共享資料、游標和封印，`MFD_CLOEXEC` 只作用於新建的描述符。配置、`st_blocks` 和資料空洞查詢使用來賓頁大小。

`MFD_ALLOW_SEALING` 允許從空封印集開始，預設帶 `F_SEAL_SEAL`。透過 `fcntl` 的 `F_GET_SEALS` 和 `F_ADD_SEALS` 讀取或增加封印。禁止縮小和禁止增長分別限制長度變化，禁止增長時可能在頁邊界發生短寫。`F_SEAL_WRITE` 和 `F_SEAL_FUTURE_WRITE` 禁止寫入和打洞。非空寫入到達頁面封印檢查時，即使回傳 `EPERM` 也會更新修改時間和狀態變更時間。零長度寫入和被拒絕的截斷保留原時間。該模型不更新存取時間，不支援大頁、共享對映或執行，不存取宿主檔案。預留耗盡時明確停止，描述符表滿則回傳 `EMFILE`。

x86-64 和 arm64 的 `openat2`（系統呼叫號 437）依次接收目錄描述符、路徑指標、`struct open_how` 指標和位元組數。來賓按順序寫入 `flags`、`mode`、`resolve` 三個小端 64 位元欄位。大小至少 24 位元組，最多一頁，擴充部分必須全為零。服務在讀取路徑前檢查大小、結構和旗標。以 `/files` 的目錄描述符為起點，`RESOLVE_IN_ROOT` 把 `"/data"` 和 `"../data"` 都解釋為 `/files/data`。`RESOLVE_BENEATH` 對這兩個路徑都回傳 `EXDEV`。二者不能同時指定。路徑分量和宣告的 `symbolic_links` 只在來賓目錄中解析，每次查找最多跟隨 40 個連結。`RESOLVE_NO_SYMLINKS` 禁止跟隨連結，仍允許用 `O_PATH | O_NOFOLLOW` 持有末級連結。`RESOLVE_NO_MAGICLINKS` 拒絕跟隨動態描述符連結。`RESOLVE_NO_XDEV` 將目錄視為一個掛載點，將可選的動態 `/proc` 視為另一個掛載點。`RESOLVE_CACHED` 把已提供的項視為已快取；遇到缺失項或需要建立、截斷時回傳 `EAGAIN`。合法但超出回放範圍的選項（如 `O_TMPFILE`）會停止執行。

普通開啟時，末級符號連結遇到 `O_NOFOLLOW` 回傳 `ELOOP`。同時指定 `O_DIRECTORY` 回傳 `ENOTDIR`，同時指定 `O_CREAT | O_EXCL` 回傳 `EEXIST`。連結後還有路徑分量或斜線時仍需要跟隨連結，執行會明確停止。

記憶體檔案和目錄接受 `O_NONBLOCK` 和 `O_NOCTTY`。`F_GETFL` 保留 `O_NOFOLLOW` 和 `O_NONBLOCK`，去掉 `O_NOCTTY`。`F_SETFL` 改動的非阻塞位由所有副本共享。`FD_CLOEXEC` 仍按描述符分別保存。裝置非阻塞開啟仍限於 Binder。

選擇 `android16-6.12` 或 `android17-6.18` 後，可以透過 `fcntl(fd, F_CREATED_QUERY)` 查詢這次開啟是否用 `file_creations` 配額建立了檔案。兩種 LP64 架構的命令號都是 1028。建立檔案的描述符和副本回傳 1，刪除目錄項後仍保持該結果。重新開啟已有檔案或使用 `O_PATH` 時回傳 0。繼承的標準串流缺少建立記錄，查詢會明確停止。

在 x86-64 和 arm64 上，可以用 `openat(AT_FDCWD, "/files", O_PATH | O_DIRECTORY)` 取得目錄描述符，再用 `openat(dir, "data", O_RDONLY)` 開啟目錄下的 `data`。路徑查找仍檢查各級目錄。路徑描述符本身不能讀取目錄項目。`O_PATH`（`0x200000`）只保留 `O_DIRECTORY`、`O_NOFOLLOW` 和 `O_CLOEXEC`。即使傳入 `O_CREAT` 或 `O_TRUNC` 也不會建立或截斷檔案。`O_PATH | O_NOFOLLOW` 可持有 `symbolic_links` 中的末級連結，再以 `readlinkat(fd, "", buf, size)` 讀取目標。複製描述符保留原物件。`F_GETFL` 回傳保留旗標，去掉 `O_CLOEXEC`，不額外加入 `O_LARGEFILE`。`F_SETFL` 回傳 `EBADF`。讀寫、`mmap`、`ioctl` 和 `getdents64` 回傳 `EBADF`。`poll` 和 `ppoll` 回傳 `POLLNVAL`。`pselect6` 會把這個已開啟的描述符放入呼叫者指定的每個集合。

一般檔案可設定 `extended_attributes`，分別指定[依名稱讀取的結果與有序名稱清單](android-gki-kernels.md)。

屬性值每個位元組對應的兩個十六進位字元，以及查詢和清單中名稱的 UTF-8 位元組，歸入 Linux 檔案資料預算。引號、跳脫開銷與空白仍計入 64 KiB 的中繼資料上限。

`linux_files` 為 Linux ELF64 與 Android 提供封閉的唯讀檔案目錄。`files` 必填且可為空，每項必填標準絕對路徑 `path` 與二進位 `bytes_hex`。不讀取主機檔案或推斷 `/proc` 內容。沒有此選項便停止檔案服務；目錄中的缺失路徑回傳 `ENOENT`。

```json
{"linux_files":{"files":[
  {"path":"/fixture/data","bytes_hex":"00ff410a805a"}],
  "descriptor_limit":256}}
```

`stdin_hex` 宣告描述符 0 上的管道所含的位元組；讀完後管道回報檔案結尾。讀取先檢查整個使用者範圍，空請求回傳 0，每次最多傳輸 64 KiB 的預設管道容量。緩衝區完全無法存取時回傳 `EFAULT`；僅部分可存取時會停止，因為 Linux 依管道緩衝區計算這類複製，而宣告的輸入並未確定管道緩衝區的劃分。描述符 0 隨後與輸出串流一樣，`lseek` 回傳 `ESPIPE`。沒有 `stdin_hex` 時，讀取描述符 0 會停止，而不是捏造資料或檔案結尾。選用的 `stream_metadata` 為 `stdin`、`stdout` 與 `stderr` 提供觀測值，格式與 `metadata` 物件相同，且必須描述 pipefs 的 FIFO：模式為帶權限位元的 `S_IFIFO`，大小與區塊數為 0，區塊大小為 4096 位元組。`fstat` 與空路徑的 `newfstatat` 回報這些值；未宣告的串流仍會停止。已宣告的管道對 `TCGETS`、`TIOCGPGRP` 與 `TIOCGWINSZ` 回傳 `ENOTTY`，與 Linux 管道的 ioctl 一致；其他串流 ioctl 會停止。輸入位元組計入目錄的位元組預算。參見 [Linux 管道實作](https://github.com/torvalds/linux/blob/v6.12/fs/pipe.c)。

```json
{"linux_files":{"files":[],"stdin_hex":"666c61670a",
  "stream_metadata":{"stdin":{"device":13,"inode":41,"mode":4480,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,
    "blocks":0,"access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}}}
```

各次開啟擁有獨立游標；Bionic、`syscall`、原始陷阱和 guest 執行緒共用描述符表。關閉後重用最低可用編號。支援唯讀 `open/openat`、`read/close` 及一般 `lseek`，可選 `O_CLOEXEC` 和架構對應的 `O_LARGEFILE`。只有 Bionic 轉換 errno。讀取故障保留已複製前綴；stdin 只含 `stdin_hex` 宣告的內容。絕對路徑忽略目錄描述元。相對路徑可從已開啟的目錄出發，`AT_FDCWD` 需要明確宣告 `working_directory`。開啟、存取檢查、狀態查詢、讀取連結、延伸屬性、建立目錄、重新命名和刪除都會逐段處理 `.` 與 `..`，所以 `missing/../data` 會傳回 `ENOENT`。建立一般檔案、重新命名和刪除時，父目錄的所有游標須位於起點。`dup` 副本共用游標，可用 `lseek(fd, 0, SEEK_SET)` 回到起點。目錄、寫入與連結需要各自的明確宣告。

`file_renames` 可授權在同一父目錄內移動已追蹤中繼資料、連結數為一的普通檔案。預設只允許移動到空閒名稱。設定 `replace_existing` 為 true 後，`rename`、`renameat` 和零旗標的 `renameat2` 還可以覆蓋另一個符合條件的檔案。被覆蓋的檔案失去連結，已開啟的描述符仍保留其資料、位移、inode 和寫入額度。覆蓋消耗一次重新命名額度。啟用覆蓋後，`RENAME_EXCHANGE` 能交換兩個檔案的名稱並保留各自的連結數。`RENAME_NOREPLACE` 遇到已有普通檔案回傳 `EEXIST`。交換時缺少目標會回傳 `ENOENT`。未知或衝突的旗標回傳 `EINVAL`，暫不支援白化檔案。Android 的 Bionic `renameat2` 符號從 API 30 起提供。API 28 設定透過原始系統呼叫或 `syscall` 傳遞旗標，x64 呼叫號為 316，AArch64 為 276。

LP64 [`fallocate`](https://github.com/torvalds/linux/blob/v6.12/fs/open.c#L231-L324) 支援已開啟 `track_write_metadata` 的可寫記憶體檔案和工作負載中新建的檔案。它沿用寫入額度 `write_limit`、虛擬時鐘和 4 KiB 分配頁，即使擴展檔案也不移動任何游標。API 28 的 Bionic 來賓程式可按名稱匯入 `fallocate` 和 `fallocate64`。模式 `0` 預留頁面，必要時擴展檔案。`FALLOC_FL_KEEP_SIZE`（`1`）只預留頁面。首次預留會增加 `st_blocks`，但 `SEEK_DATA` 仍視該頁為空洞。寫入或再次預留時會初始化該頁。截斷到相同或更短的長度會釋放檔案末尾之外的整頁。`FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE`（`3`）將指定範圍清零，僅釋放完整覆蓋的頁，包括檔案末尾之外的預留頁。檔案長度不變。關閉的描述符回傳 `EBADF`。偏移為負或長度非正時回傳 `EINVAL`，有號區間溢位回傳 `EFBIG`。已追蹤的可寫檔案對其他模式回傳 `EOPNOTSUPP`。預留範圍超出額度或可寫檔案缺少分配追蹤時，程式會在修改檔案前以 `unsupported_service` 停止。

LP64 的檔案傳輸呼叫只在已開啟的來賓普通檔案之間複製。輸出需要 `write_limit`，超出額度會在寫入前停止。成功複製沿用既有的稀疏配置與中繼資料規則。`sendfile` 使用輸出游標，以及輸入游標或指向有號 64 位元輸入位移的指標。以附加模式開啟的輸出回傳 `EINVAL`。同一檔案內重疊的範圍暫不支援。`copy_file_range` 接受兩個獨立的位移指標；空指標選擇該描述的共享游標。非零旗標或同一檔案內重疊範圍回傳 `EINVAL`。附加模式輸出回傳 `EBADF`。觀察到不同裝置編號時回傳 `EXDEV`。短複製依實際傳輸位元組推進所選位置。資料已可見後，位移寫回仍可能回傳 `EFAULT`。

C++: `ProcessOptions::LinuxFiles`. `descriptor_limit`: 3–4096 (256); `files` ≤ 256; `path` < 4096 bytes; component ≤ 255 bytes; data + paths + NUL ≤ 16 MiB; JSON 中繼資料 ≤ 64 KiB. [Contract](../process-emulation.md#explicit-memory-files).

零長度讀取的位址可以等於使用者位址範圍的末端。先驗證原始位址範圍，再檢查檔案位置加原始長度是否超過 `INT64_MAX`；超過時即使已到 EOF 也回傳 `EINVAL`，游標保持不變。

每項可附完整的 `metadata`；C++ 使用 `LinuxFileOptions::Metadata`，鍵必須是既有檔案路徑。`fstat`/`fstat64` 與 syscall 共用固定觀察值，不讀主機 metadata、不由內容長度推斷 size，也不改變游標。僅接受一般檔案及完整欄位；全寬整數使用十進位字串。x64/AArch64 寫入 144/128 位元組，rdev 與填補為零。無效描述符回傳 `EBADF`，完全不可寫輸出回傳 `EFAULT`；缺失觀察值、未知標準串流或部分可寫輸出明確停止且保留原位元組。欄位及範圍見上方完整約定。

```json
{"linux_files":{"files":[{"path":"/fixture/virtual","bytes_hex":"616263",
  "metadata":{"device":1,"inode":"18446744073709551615","mode":33060,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,"blocks":0,
    "access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}]}}
```

<!-- i18n-section: windows-pe64 -->

## Windows PE64 設定檔

`windows-pe64-v1` 支援有界 Windows x64/ARM64 主控台程序，包括 PEB/TEB、靜態與動態 TLS、`DllMain`、具名 Win32 API 和明確的無環 DLL 圖。客體模組支援依名稱／序號匯入程式碼與資料、DIR64 重定位、轉送匯出及真實載入器串列身分。`LoadLibraryA`／`LoadLibraryW`、`FreeLibrary` 和 `GetProcAddress` 使用設定的模組目錄。CRT／GUI、ARM64 以堆疊框架為基礎的使用者態 SEH、執行緒及通用 Windows 應用程式相容性仍待完成；原生 ARM64 KVM/WHP 證據仍缺失。

`WindowsProcessTime.cpp` 管理以主機時鐘為基礎的 `GetSystemTimeAsFileTime`、`GetTickCount`、`QueryPerformanceCounter`、`QueryPerformanceFrequency` 與 `ZwDelayExecution`。FILETIME 以 1601 年為起點，單位為 100 ns；效能計數器使用單調時鐘並回報 10 MHz 頻率，毫秒 tick 計數以 32 位元回繞。支援不超過 500 ms 的非警覺相對延遲和零間隔；警覺等待、正數絕對時間和更長延遲明確停止，不縮短等待或回報成功。這些服務保留 LastError，各 CPU 後端使用相同模型。 `ZwDelayExecution` 僅讀取 `BOOLEAN` 的低 8 位元，參數暫存器未使用的高位元不會改變等待策略。

[Windows x64 ABI](https://learn.microsoft.com/cpp/build/x64-calling-convention), [QueryPerformanceFrequency](https://learn.microsoft.com/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency), [FILETIME](https://learn.microsoft.com/windows/win32/api/minwinbase/ns-minwinbase-filetime).

Windows 虛擬記憶體新增 `VirtualAlloc`、`VirtualFree`、`VirtualProtect`、`VirtualQuery` 及目前行程的 `FlushInstructionCache`。OS 層管理保留區域，`AddressSpace` 統一管理已認可頁面、權限和實體儲存。測試涵蓋動態程式碼改寫、存取錯誤和記憶體額度回收。

`WriteProcessMemory` 對不超過 4 KiB 的目前處理程序寫入，遵循 x64/ARM64 原生實測的已認可頁面語意。它保留各區域的權限、已複製前綴、位元組數和 LastError，包括 `ERROR_NOACCESS`、`ERROR_PARTIAL_COPY` 以及 RX 前綴寫入後傳回成功的情況。`WindowsMemoryWriteTests.cpp` 檢查全部 25 種權限組合；`check_windows_memory_write.py` 在原生 Windows CI 上驗證同一份原創可執行檔。未認可的目標區域仍明確不受支援。

私有配置支援 `MEM_RESERVE`、`MEM_COMMIT`、`MEM_DECOMMIT`、`MEM_RELEASE` 和 `MEM_TOP_DOWN`，保留區域以 64 KiB 對齊，頁面大小為 4 KiB。僅保留不消耗客體 RAM。重複認可保留資料並更新權限，取消認可歸還個別頁面的儲存。完整範圍檢查和分階段配置避免一般配置或權限失敗留下部分修改。查詢傳回 48 位元組的 x64/ARM64 記憶體資訊結構，僅在同一次配置內向後合併。初始映像、環境、堆積區域、API 入口和堆疊邊界都參與位址配置；堆疊的配置識別與 TEB 一致。如果成功的 `VirtualProtect` 將舊權限的輸出位址改成唯讀，新權限仍生效、輸出內容保持不變，呼叫仍傳回成功。 對未完整認可範圍的權限修改失敗時，傳回 `ERROR_INVALID_ADDRESS`，將舊權限輸出設為 `PAGE_NOACCESS`，各頁權限保持不變。

支援的權限為 `PAGE_NOACCESS`、`PAGE_READONLY`、`PAGE_READWRITE`、`PAGE_EXECUTE_READ` 和 `PAGE_EXECUTE_READWRITE`。防護頁、僅執行與寫入時複製策略、快取修飾符、大頁面、reset/write-watch/預留位置及修改模型擁有的執行階段映射仍明確拒絕。僅私有虛擬配置可取消認可或釋放。

[VirtualAlloc](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [VirtualFree](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualfree), [VirtualProtect](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect), [VirtualQuery](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-memory_basic_information).

```bash
neverd emulate guest.exe --profile=windows-pe64-v1 \
  --options='{"backend":"auto","arguments":["guest.exe","argument"],"environment":["MODE=test"]}'
```

單執行緒設定將 PE32+ EXE 保持在偏好基址，接受可含進入點及靜態 TLS 的明確 DLL。`WindowsProcessOptions::Modules` 或 JSON `windows.modules` 以 `name`、`path` 提供最多 64 個客體基本名稱與主機輸入路徑，不搜尋或執行主機 DLL。ASCII 名稱不分大小寫；拒絕重複名稱及覆寫系統 API 提供者，只讀取可達檔案。名稱／序號函式與資料匯入繫結實際映射匯出；空洞、缺少符號、循環、繫結／延遲匯入及未支援的載入設定／CFG 明確失敗。可移動 DLL 衝突時套用 DIR64；固定衝突及寫入連結中繼資料的重定位在發布受影響映像前失敗。

`readPEProgramExports` 擁有原始匯出身分與有界中繼資料讀取範圍；`WindowsProcessModules` 擁有模組圖和全程序精確提供者／名稱 API 跳板。`VirtualMemory` 在映射前登記全部映像，`AddressSpace` 管理頁面及權限。PEB/LDR 僅列真實映像，初始化串列保留載入器登記順序，並與依相依關係計算的掛接呼叫順序分別維護。`GetModuleHandleW` 接受 NULL 或 ASCII 基本名稱，不分大小寫，無副檔名時補 `.dll`；路徑、非 ASCII 查詢及結尾點規則仍不支援。找不到名稱回傳錯誤 126，成功保留 LastError。API 模型不是已安裝系統 DLL。

輸入總位元組與映像總範圍各受 `memory_limit` 限制，執行期映射也計入映像預算。準備階段共用 65,536 筆紀錄、64 MiB 中繼資料讀取、名稱長度及整體截止時間；阻塞主機 I/O 無硬即時保證。原創 EXE→DLL→DLL 樣例驗證重定位指標、序號呼叫、共享資料、API 指標身分、`MEM_IMAGE`、載入器串列及 EXE TLS 掛接／分離。`NeverDWindowsProcessTests` 包含直接原生 Windows 對照，`NeverDPEProgramExportsTests` 驗證畸形資料與預算，`NeverDProcessPublicTests` 驗證 C ABI/CLI 目錄一致性。不可用後端明確略過。

`WindowsProcessLifetime` 在相同 CPU 與執行預算下，依相依順序執行 DLL TLS 回呼及 `DllMain`，再執行 EXE TLS 與進入點。各模組具有獨立 TLS 索引與對齊區塊，從完成重定位和匯入繫結的映像複製，共用 64 KiB 空間。TLS 保留參數為零，啟動／程序結束的 `DllMain` 接收不透明非空值。明確程序結束依載入器串列的反向順序分離已完成初始化的 DLL，再執行 EXE TLS 結束回呼，即使 EXE 初始化尚未執行。啟動 `DllMain(FALSE)` 以 `0xc0000142` 結束，不發送分離通知。故障和預算耗盡不捏造清理。含客體 DLL 的 PE 進入點返回需要尚未支援的執行緒終止，因此明確停止。非零 `SizeOfZeroFill` 仍不支援；實際 TLS 範本中的零初始化位元組受支援。 無進入點 DLL 接收 TLS 掛接通知，但不接收程序分離通知。

`WindowsProcessExports` 為靜態匯入和 `GetProcAddress` 共用名稱／序號解析，涵蓋程式碼、資料、別名與鏈式轉送。 只有實際引用的啟動轉送會引入目錄模組及初始化相依；未使用的轉送不載入檔案。 匯出名稱區分大小寫；名稱缺失回傳 NULL／錯誤 127，直接查詢缺失序號（含空洞）回傳 NULL／錯誤 182，查詢參數為空指標回傳錯誤 87，成功保留 LastError。 未知模組控制代碼仍不支援。 有界 API 清單依精確提供者／名稱一次保留呼叫入口。 解析檢查每個映像的即時 PE 標頭與匯出中繼資料，拒絕修改或不可讀位元組，轉送鏈最多 64 項，並共用準備階段剩餘中繼資料額度及執行期限。 轉送到空洞時回傳目標映像基址並保留 LastError；轉送到零序號回傳錯誤 87。 回傳基址是資料位址，不授予映像標頭執行權限。 執行期轉送可載入設定目錄中的模組，並在回傳查詢結果前完成初始化。仍不支援即時改寫匯出表。

`WindowsProcessLoader` 從 `windows.modules` 載入 ASCII DLL 基底名稱，統一管理明確參考、共用相依與啟動模組保留。重複查詢轉送匯出不會增加額外參考。模組目錄槽位在重新載入時使用新的駐留世代。TLS 與 `DllMain` 在同一 CPU 上、暫停 API 的堆疊框架下方執行；還原暫存器保留客體記憶體寫入，並使用即時返回位址。動態附加／分離的保留指標為零。顯式載入期間的附加失敗在清理後回傳錯誤 1114，並保留已成功的獨立巢狀載入。卸載釋放映像映射與 TLS，重新載入恢復原始映像內容。模型之外對載入器串列或 TLS 指標的修改會明確失敗。失敗與重新載入皆不會重設檔案、映像及中繼資料工作額度。系統提供者以已映射 PE 的基址作為模組控制代碼。檔案系統搜尋、非 ASCII 路徑、`LoadLibraryEx` 旗標、循環匯入及正在初始化或卸載之同一模組的重入轉換仍不支援。

DLL 作為程序輸入時，由 `WindowsLibraryHost.cpp` 建構建模 PE EXE，在同一來賓 CPU 上執行 `LoadLibraryA` → `FreeLibrary` → `ExitProcess`。輸入占用 64 個目錄槽之一，保留自身檔名，與宿主及相依共享準備和執行預算。`GetModuleHandle(NULL)` 識別宿主；`GetModuleFileNameA` 接受駐留模組控制代碼。自身檔案開啟仍僅存取明確輸入檔案。附加失敗沿用一般錯誤 1114 與清理，不猜測匯出函式簽章。

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` 共用 PEB 程序參數中的即時客體環境區塊。名稱限 ASCII 且忽略大小寫，值為 UTF-16。修改前驗證輸入、容量及可寫記憶體。快照不受後續修改影響，釋放時回收客體記憶體。模型的環境區塊上限為 64 KiB；字串與展開操作有明確邊界並檢查工作負載期限。未知指標歸屬、格式錯誤的環境區塊、ANSI 字碼頁及展開緩衝區重疊仍不支援。`WindowsEnvironmentTests.cpp` 在可用後端比較原創 x64/ARM64 範例，CI 必須執行獨立的原生 Windows 對照。

`WindowsProcessHeap` 統一管理程序堆積的配置、[`HeapReAlloc`](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaprealloc)、釋放和大小查詢。調整大小保留原有有效資料；`HEAP_ZERO_MEMORY` 清零新增位元組，`HEAP_REALLOC_IN_PLACE_ONLY` 禁止搬移。重新配置失敗時保留舊區塊，傳回 NULL 並設定 `ERROR_NOT_ENOUGH_MEMORY`（8），與原生觀測一致。獨立頁記憶體使縮減和釋放能歸還容量，分階段擴充及有界複製檢查工作負載期限。自訂堆積、例外產生旗標、未知歸屬及無法存取的複製或清零範圍均明確停止。`WindowsHeapTests.cpp` 涵蓋兩種 ISA、強制搬移、預算重用及失敗原子性；CI 也在原生 Windows 上執行同一原創 EXE。

`windows.peb_version` 明確提供 PEB 的 `major`、`minor`、`build` 與 `platform` 欄位。四個無號整數欄位皆須提供；`build` 為 16 位元，其餘為 32 位元。省略時保留設定檔的零填充版本欄位。`WindowsProcessEnvironment` 統一負責 x64 與 ARM64 的初始化。此輸入不選擇原生系統呼叫編號，也不證明對應 Windows 版本的相容性。擷取與原生重播必須保持保留程式碼所依賴的環境位元組一致。

`WindowsSystemModules` 為兩種 ISA 建立有界的 `ntdll.dll`、`kernelbase.dll` 與 `kernel32.dll` PE64 模型映像。ASCII `GetModuleHandleA` / [`GetModuleHandleW`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandlew)、`LoadLibraryA` / `LoadLibraryW` 和 [`GetProcAddress`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress) 共用映射基址；PEB/LDR 與 `MEM_IMAGE` 描述相同映像。靜態匯入、名稱查詢與客體 DLL 轉送使用相同 API 跳板及匯出解析器。提供者固定駐留，不執行客體初始化回呼，普通客體 DLL 全部卸載後不會阻止進入點傳回。標頭或匯出中繼資料改變會停止查詢。未知系統匯出名稱與非零系統序號查詢明確停止；已建模名稱的大小寫不符及空名稱傳回錯誤 127，空指標查詢傳回 87。產生的位元組與位址屬於模型策略，不重建特定 Windows DLL 配置、原生序號或跨提供者別名。`WindowsSystemTests.cpp` 對照原始 x64/ARM64 EXE 與原生 Windows，並獨立觀察八次初始執行緒傳回。

`WindowsProcessExceptions` 在同一 CPU 與程序預算內實作 `AddVectoredExceptionHandler`、`RemoveVectoredExceptionHandler` 和 `RaiseException`。有序處理器可註冊或移除處理器、觸發巢狀例外、呼叫已建模 API、載入 DLL 及結束程序。x64/ARM64 資料存取例外與 x64 整數除法例外可在驗證客體對 `CONTEXT` 的修改後恢復；一般暫存器、SIMD 與受支援的浮點狀態會保留。軟體例外經模型提供者中的實際返回指令繼續執行。模型最多保留 128 個註冊項、巢狀 16 層。非法處置值、遭修改的例外指標、不支援的內容欄位及超限皆明確失敗。ARM64 以堆疊框架為基礎的 SEH／展開、偵錯器派送及執行／防護頁例外仍不支援。`WindowsExceptionTests.cpp` 將原創 EXE／DLL 情境與原生 Windows 比較；原生 ARM64 KVM/WHP 證據仍待補齊。 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler), [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler), [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception), [CONTEXT x64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context), [ARM64_NT_CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-arm64_nt_context). 軟體例外記錄帶有 `EXCEPTION_SOFTWARE_ORIGINATE`（`0x80`），與呼叫者傳入的不可繼續旗標分別處理；原始 Windows 執行檔精確核對軟體例外和硬體例外的旗標值。 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record).

`WindowsProcessContext` 保留每個派送框架的來源。已支援的 x64 資料存取和除法故障在 `CONTEXT.EFlags` 中呈現 RF（`0x10000`）；`RaiseException`（包括軟體拋出的存取違規碼）保留目前上下文。來源資訊貫穿 VEH/VCH 和 SEH 搜尋／展開。合法繼續執行時還原不含 RF 的邏輯 CPU 旗標；客戶修改 RF 會在發布狀態前被拒絕。此受限設定不模擬指令中斷點或客戶控制的 RF。`WindowsExceptionTests.cpp` 檢查儲存記錄、還原，以及拒絕時 CPU／RAM 不變。

Windows ring3 依獨立原生觀測，將 checked x64 的 `operand_alignment` 故障映射為 `STATUS_ACCESS_VIOLATION`，參數為 `[read, UINT64_MAX]`，儲存指令亦相同。原因由 CPU 層提供，Windows 不憑向量 13 猜測或重新解碼指令。`WindowsAlignmentProcessTests.cpp` 執行原始 PE 指令，涵蓋 72 種故障情境及 9 次位址修復重試（`72 + 9`），檢查 PC、RF、XMM 與 RAM。未分類或欄位不一致的故障仍會拒絕。程序與驅動程式故障報告保留可空的 `cause` 及十六進位 `error_code`，區分缺失與零。此派送適用於 checked x64 使用者態執行契約。

`AddVectoredContinueHandler` 與 `RemoveVectoredContinueHandler` 管理獨立的有序串列，與例外處理器共用最多保留 128 個註冊項的限制。向量例外處理器接受繼續執行後，繼續處理器讀取同一份可修改的例外記錄與 `CONTEXT`；最終內容驗證在這些回呼完成後進行，包含巢狀例外與 DLL 通知。兩類處理器的控制代碼不可交叉移除。`WindowsContinuationTests.cpp` 將順序、提早結束派送、增刪、內容修復、巢狀派送、載入器回呼及程序結束的原創 EXE 案例與原生 Windows 比較。已測 Windows x64 向量處理路徑允許在設定 `EXCEPTION_NONCONTINUABLE` 時繼續執行；這不代表以堆疊框架為基礎的 SEH 行為。原生 ARM64 執行仍未驗證。 [AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler), [RemoveVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredcontinuehandler).

`RtlCaptureContext` 已透過 `kernel32.dll` 和 `ntdll.dll` 支援 x64、ARM64。共用的 `WindowsProcessContext` 與 `IntegerABI` 保存呼叫者 PC/SP，不修改 CPU 狀態或 LastError。原生 Windows 觀察確認 x64 旗標為 `0x10000f`，未涉及的 home／除錯／向量儲存保持原樣，x87 位址欄位保留傳統的低 32 位元；ARM64 從 LR 保存 PC，並清零記錄中的 X0/LR。暫存器、SIMD 與浮點控制來自客體；x64 選擇子和 MXCSR 能力遮罩遵循設定的客體 CPU。無效、未對齊或部分無法存取的目標記錄在寫入前明確失敗。`WindowsContextTests.cpp` 涵蓋靜態匯入、提供者查詢、VEH 回呼、跨頁輸出及失敗原子性。`scripts/check_windows_context.py` 在原生 Windows x64、ARM64 上執行原創程式，並另外驗證非空 x87 狀態。這些 ARM64 API 觀察不代表原生 KVM/WHP 執行驗證。內容還原、堆疊回溯和動態函式表仍待實作。 `WindowsProcessServices.def` 宣告精確的模組限制：模型在 `kernelbase.dll` 中查詢此符號時傳回 `ERROR_PROC_NOT_FOUND`（127），與原生觀察一致，不憑空新增匯出。 [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` 使用 `os/windows/exception/` 中共用的 `X64SEH`（`NeverDEmulationWindowsException`，無需啟用驅動環境），處理 x64 `__C_specific_handler` 和 UNWIND_INFO V1。VEH 搜尋結束後支援篩選器、finally 回呼、非區域處理器跳轉、巢狀／衝突展開與重定位 EXE/DLL 堆疊框架，保留非揮發 GPR/XMM 狀態。篩選器選擇繼續執行時，VCH 使用同一份 `CONTEXT`。`WindowsSEHTests.cpp` 將 23 個原創情境與原生 Windows 比較；KVM/WHP/Unicorn 共用這些語意。派送在程序預算內重新驗證映像世代、標頭、展開／範圍位元組、語言處理器程式碼區域及 IAT 繫結。中繼資料遭修改或保留的映像被卸載時明確失敗。ARM64 框架式 SEH、C++ EH、動態函式表、通用 RtlUnwind/NtContinue、跨載入器／VEH／VCH 回呼邊界展開仍不支援。

當記錄包含 `EXCEPTION_NONCONTINUABLE` 而 x64 篩選器傳回 `EXCEPTION_CONTINUE_EXECUTION` 時，系統使用新上下文派送 `STATUS_NONCONTINUABLE_EXCEPTION`（`0xc0000025`，旗標 `0x81`，關聯記錄指標為空）。先重新執行 VEH，再從保留的邏輯堆疊重新搜尋，在相同深度與執行預算內保留 finally 順序及 EXE/DLL 框架身分。23 個原生情境包含 21 個成功執行及兩個終止情境：即使還原原始 `CONTEXT`，VEH/VCH 接受繼續這個二次例外後，它仍未處理。模型將此結果回報為執行期失敗。軟體例外位址等於儲存的 PC；內部派送器位址及暫存器配置由模型定義。 [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

動態卸載回呼開始前，模組已退出初始化串列；其映射、名稱查詢及載入／記憶體串列成員身分在回呼期間仍然有效。入口返回的原生對照單獨觀察初始執行緒，不將系統工作執行緒的存活時間當作入口返回時間。

`WindowsDynamicTests.cpp` 使用原始 x64/ARM64 DLL 與 EXE，比對獨立原生 Windows 觀測，涵蓋參考計數、共用相依、巢狀載入、附加失敗清理、轉送查詢、程序退出、無入口 DLL 及重新載入時的 TLS 初始化。額外回歸拒絕遭修改的載入器中繼資料與失效程式碼指標，保持累計準備額度，並確保中斷 API 的結果仍未完成。Windows CI 強制執行原生對照與 WHP 案例；交叉編譯及 Unicorn ARM64 不代表原生 ARM64 執行驗證。

`GetProcAddress` 轉發鏈任一位置缺少程式庫皆傳回錯誤 127；顯式 `LoadLibrary` 載入目錄中缺少的模組傳回 126。原生對照與各可用後端均斷言全部 41 個已宣告載入情境；Windows 上每種 DLL 變體都重複 16 次驗證全部卸載後從入口返回。 `GetProcAddress` 轉發目標初始化失敗也在清理後回傳 127。行程分離回呼保留退出呼叫端的堆疊內容。

`WindowsExportTests.cpp` 使用原始 x64/ARM64 DLL 與 EXE，驗證轉送的程式碼／資料／序號呼叫、別名、初始化查詢、重定位、大小寫敏感的缺失項、LastError、循環與非駐留目標、無效指標，以及成功查詢後的中繼資料修改。同一 EXE 有獨立原生 Windows 對照；原生 CI 強制執行 WHP 案例。C ABI／CLI 測試比對完整報告。原生 ARM64 硬體證據仍待補齊。 具有及不具有匯出表的 EXE 變體涵蓋兩種相依圖、PEB 串列順序、結束通知順序，以及名稱／序號／空指標的錯誤碼。

`WindowsLifetimeTests.cpp` 將固定通知序列與獨立原生 Windows 程序及 KVM/WHP/Unicorn 執行比對，涵蓋正常結束、進入點返回、兩個 DLL 初始化失敗、四處提早結束及無進入點 DLL。另驗證回呼故障、共用預算、重定位 TLS 欄位及 TLS 總容量。原生進入點返回探針保留初始執行緒控制代碼，重複64 次核對執行緒結束碼及精確執行緒／程序通知序列。觀察後終止其餘子程序執行緒，不將程序結束碼視為進入點返回值。

```json
{"windows":{"modules":[{"name":"middle.dll","path":"inputs/middle.dll"},{"name":"leaf.dll","path":"inputs/leaf.dll"}]}}
```

x64 GS、ARM64 x18 指向 TEB，提供堆疊邊界、自指標、PID/TID、PEB、程序參數、LastError 與 TLS。 嚴格將 UTF-8 轉為 UTF-16，argv 依 Microsoft CRT 規則加引號。 環境名稱限 ASCII，拒絕不分大小寫的重複名稱；值可為 Unicode，排序後以雙 NUL 結尾，不繼承主機環境或檔案系統。 靜態 TLS 複製範本、清零 BSS、寫入 32 位索引；動態 TLS 使用獨立 TEB 槽位。 啟動／結束依序讀取即時回呼表，共用截止時間及資源額度。 正常程序結束會執行結束回呼。 入口返回僅支援目前沒有駐留客體 DLL 的情況；程序退出清理期間再次呼叫 `ExitProcess` 仍不支援。

`WindowsProcessServices.def` 管理完整 API 清單：`ExitProcess`、`RtlExitUserProcess`、標準輸出控制代碼與同步 `WriteFile`、LastError、程序／執行緒識別與虛擬控制代碼、`GetCommandLineW` / `HeapReAlloc`、程序堆配置／釋放／大小、動態 TLS、`LoadLibraryA` / `LoadLibraryW` / `FreeLibrary` / `GetModuleHandleA` / `GetModuleHandleW` / `GetProcAddress`。提供者限 `kernel32.dll`、`kernelbase.dll`、`ntdll.dll` 並精確匹配匯出名稱。直接 syscall 與偽造回呼入口無法選擇 API。堆有程序所有權並於釋放時回收；輸出保留二進位資料，API 參數錯誤、非同步 I/O 與使用者例外限制分開處理。別名指標會看到完成計數的初始清零與實際返回位址變更。

`windows.native_calls` 保留 DLL／函式名稱、宣告的純量參數及可空結果，不假造 NT syscall 編號。`NeverDWindowsProcessTests` 驗證真實 PE、編譯器 TLS、回呼修改、堆／LastError、別名、畸形資料、權限與預算；`NeverDProcessPublicTests` 驗證 CLI/C ABI。Windows CI 直接執行相同 EXE 作獨立對照，並要求 WHP 測試通過；原生 ARM64 執行證據仍需對應機器。

`WriteFile` 的非空輸入緩衝區無法讀取時，會回傳 `ERROR_INVALID_USER_BUFFER`（1784）、將完成計數歸零，且不輸出任何位元組。

`windows.defer_unmodeled` 會載入那些含有模型未實作的載入器事實的映像，只有當執行依賴其中某一項時才停止。API 清單之外的匯出和目錄之外的模組被繫結到不透明入口：每個識別解析為一個位址，執行它會以 `unsupported_service` 停止並指出 `module!export`。模型不解譯的目錄保持不解譯，檔案未提供後備的中繼資料不在載入時讀取，穿過此類映像的基於框架的例外分派會停止。`observeProcess` 增加一個 `ProcessObserver`，它在行程啟動時和每個執行監視處讀取已停止的行程；它不能改變來賓狀態，由它結束執行時報告 `observer`。[脫殼](unpack.md)建立在這兩者之上。

[PE/COFF](https://learn.microsoft.com/windows/win32/debug/pe-format), [ARM64 ABI](https://learn.microsoft.com/cpp/build/arm64-windows-abi-conventions), [WriteFile](https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-writefile), [TLS](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue), [Wine 10.0 loader](https://github.com/wine-mirror/wine/blob/wine-10.0/dlls/ntdll/loader.c). [GetProcAddress](https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress).

<!-- i18n-section: verification -->

## 驗證

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
# shared-library/CLI 建置：
cmake --build build-cpu --target NeverDProcessPublicTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDProcessPublicTests$' --output-on-failure
```

測試為兩種 ISA 編譯獨立 ELF 入口組合語言和 C，驗證 data/BSS、真實啟動中繼資料、系統呼叫錯誤、二進位輸出、權限錯誤、部分寫入、不支援的服務與跨執行量預算。TLS 案例初始化獨立對齊區塊、清零 TLS BSS、安裝執行緒指標並檢查切換後保留；x64 也檢查 `arch_prctl` 錯誤不會丟失舊基址。不可用後端明確略過。公開測試經共享 C ABI 與 CLI 核對報告及結束碼。靜態 PIE 在自行重定位資料及函式指標前驗證 auxv 與原始為零的 RELA 槽。映射測試另外檢查選擇分析位元組來源時保留 fixup；動態表測試涵蓋缺少 section 及畸形／相依輸入。匿名記憶體案例涵蓋兩種 ISA 的配置、保護、空洞、重新映射、堆積成長／縮減與可處理的系統呼叫錯誤；真實客體寫入驗證一般及部分保護更改後的錯誤。x64 還在 RW/RX 切換間重寫同址程式碼並呼叫兩版；相同 ELF 在 Linux 原生執行，作為獨立結果／錯誤參照。純記憶體測試涵蓋預算耗盡、回收及不持有 RAM 的權威映射快照。交叉編譯與 Unicorn ARM64 結果不構成原生 ARM64 KVM/WHP 證據。

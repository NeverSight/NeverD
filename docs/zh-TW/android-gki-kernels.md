# 已釋出 Android GKI 核心契約

> 更新：poll/epoll 與緩衝 stdio 的目前行為見[共享契約](../linux-network-contracts.md#poll-and-epoll-waits)。本頁將 poll 限於零逾時及 GKI 的說明屬於先前子集。

NeverD 優先支援已釋出的 Android GKI 5.10–6.18 分支，再擴充套件其他 Linux 核心變體。程序請求須顯式選擇分支：

```json
{"linux_kernel":{"gki":"android17-6.18"},"linux_files":{"files":[],"descriptor_limit":16}}
```

Android 原生配置的 API 28 契約描述 Bionic 匯入，不決定核心版本。GKI 選擇目前控制已實現的 `pidfd_open`、向量輸出和編碼程序 CPU 時鐘及零超時程序描述符 `ppoll` 語義；它不認證完整核心、不載入核心映像，也不推斷裝置、名稱空間、憑據或程序清單。未支援的服務仍明確停止。參見官方 [GKI 釋出策略](https://source.android.com/docs/core/architecture/kernel/gki-releases)。

## 固定原始碼版本

`LinuxGKIKernels.def` 採用下列正式 `r1` 標籤，核對日期為 2026-10-07。固定提交提供 `kernel/pid.c`、`include/uapi/linux/pidfd.h`、`arch/arm64/configs/gki_defconfig`、`kernel/fork.c`、`lib/iov_iter.c` 與 `fs/read_write.c`；標誌值取自 UAPI 和系統呼叫校驗，不來自 Android API 級別或宿主核心。 CPU 時鐘的固定原始碼另見下表。

| 請求分支 | 正式釋出標籤 | 固定原始碼提交 | 允許的標誌 | Iovec 匯入 |
| --- | --- | --- | --- | --- |
| `android12-5.10` | `android12-5.10-2026-07_r1` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/pid.c) | `PIDFD_NONBLOCK` (`0x800`) | [先複製全部元資料](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/lib/iov_iter.c) |
| `android13-5.10` | `android13-5.10-2026-07_r1` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/pid.c) | `PIDFD_NONBLOCK` | [先複製全部元資料](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/lib/iov_iter.c) |
| `android13-5.15` | `android13-5.15-2026-09_r1` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/pid.c) | `PIDFD_NONBLOCK` | [先複製全部元資料](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/lib/iov_iter.c) |
| `android14-5.15` | `android14-5.15-2026-07_r1` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/pid.c) | `PIDFD_NONBLOCK` | [先複製全部元資料](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/lib/iov_iter.c) |
| `android14-6.1` | `android14-6.1-2026-09_r1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/pid.c) | `PIDFD_NONBLOCK` | [先複製全部元資料](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/lib/iov_iter.c) |
| `android15-6.6` | `android15-6.6-2026-07_r1` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/pid.c) | `PIDFD_NONBLOCK` | [單緩衝區路徑](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/lib/iov_iter.c) |
| `android16-6.12` | `android16-6.12-2026-09_r1` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/pid.c) | `PIDFD_NONBLOCK` 和 `PIDFD_THREAD` (`0x80`) | [單緩衝區路徑](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/lib/iov_iter.c) |
| `android17-6.18` | `android17-6.18-2026-09_r1` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/pid.c) | `PIDFD_NONBLOCK` 和 `PIDFD_THREAD` | [單緩衝區路徑](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/lib/iov_iter.c) |

這些固定版本定義當前契約；後續釋出或回移必須先核對原始碼並補充迴歸。選擇 GKI 卻同時宣告 `pidfd_open` 缺失屬於矛盾配置，在載入映像前拒絕。

## 已實現的程序描述符子集

x64／AArch64 原始陷阱與 Bionic `syscall` 共用 `LinuxServices` 和工作負載所有的描述符表。PID／標誌取低 32 位；未知標誌或非正有符號 PID 在分配描述符前返回 `EINVAL`。當前程序是已知存活的執行緒組首領；其他目標須由可選 `tasks` 陣列顯式提供，該陣列是來賓 PID 名稱空間內固定且封閉的存活任務清單：

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true},{"id":3000,"group_leader":false}]},"linux_files":{"files":[],"descriptor_limit":16}}
```

當前程序 PID 1000 隱式存在，空陣列也包含它。未提供清單時，外部目標查詢仍不支援；顯式清單之外的有效正 PID 在分配描述符前返回 `ESRCH`。未帶 `PIDFD_THREAD` 的存活非首領，在固定的 5.10–6.12 版本返回 `EINVAL`，在 [6.18 的 `pidfd_prepare`](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/fork.c) 返回 `ENOENT`。6.12／6.18 接受執行緒標誌時可開啟已宣告的非首領；標誌校驗始終先於目標查詢。

每項必須含 1..2147483647 的整數 `id` 和布林 `group_leader`，最多 4096 項。重複 ID、額外欄位、把 PID 1000 宣告為非首領、未選擇 GKI 的任務清單均拒絕。優先順序觀察值只能引用清單任務或當前程序。固定清單不能與 Android 協作式執行緒模式（`thread_limit > 1`）組合；建立、回收、憑據及名稱空間轉換等生命週期行為需要各自的所有權實現。

請求須宣告 `linux_files`，使普通檔案和程序描述符共用限額及所有權。分配最低空閒編號；耗盡返回 `EMFILE`，`close` 釋放編號，再次關閉返回 `EBADF`。關閉標準流後其編號可複用。不會呼叫宿主 pidfd、檔案系統或程序查詢。

有效 pidfd 的標量 `read`／`write` 在訪問載荷前返回 `EINVAL`；`lseek` 校驗起點後返回 `ESPIPE`。`writev` 先匯入並校驗向量，非法元資料或使用者範圍可能先返回 `EFAULT`，再到缺失寫操作的 `EINVAL`；它不讀取載荷對映，也不採集 pidfd 輸出。pidfd 與 stdout／stderr 共用版本化匯入器，遵循固定原始碼及 [VFS 讀寫順序](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/read_write.c)。

固定 5.10／5.15／6.1 先複製整個 iovec 陣列，再檢查負長度；較早的負長度遇到後續不可訪問元資料返回 `EFAULT`，且單向量也在截斷長度前校驗原始範圍。6.6／6.12／6.18 逐項讀取和校驗，此組合返回 `EINVAL`；單緩衝區先限長再驗使用者範圍，多向量仍檢查全部原始範圍。這些規則來自固定原始碼的 `copy_iovec_from_user`、`__import_iovec`、`import_ubuf`。未選擇 GKI 時保留現有單緩衝區策略，不推斷核心版本。

Bionic 將原始負錯誤轉換為 `-1` 和執行緒區域性 `errno`；成功保留 `errno`。本子集缺少 `fstat` 所需元資料。阻塞輪詢、退出通知、pidfd 訊號投遞、`pidfd_getfd`、`fcntl`、pidfs ioctl 和未觀察任務查詢仍不支援；不會從 pidfd 推斷排程或程序生命週期。

## 已實現的零超時輪詢子集

選擇 GKI 後，原始 x64／AArch64 `ppoll` 與 Bionic variadic `syscall` 接受顯式零 timespec 和空臨時訊號掩碼。`linux_files.descriptor_limit` 提供此子集的來賓 RLIMIT_NOFILE 上限，`nfds` 的低 32 位無符號值不能超過它。共享描述符表對已觀察的存活 pidfd 返回無就緒狀態，忽略負描述符，對已關閉描述符返回 `POLLNVAL`（`0x20`）；每個非零條目分別計數，包含重複描述符。其他型別的就緒狀態未觀察時明確停止。

先複製並校驗超時，再處理掩碼和描述符。非空掩碼先校驗完整寬度的大小及可讀範圍，再到達未支援的臨時掩碼邊界；空掩碼忽略大小引數。全部描述符元資料在就緒選擇和輸出之前匯入。只按條目順序寫每個 16 位 `revents`，後續故障保留較早寫入；單個欄位內的混合訪問仍遵守共享複製層不支援部分複製的邊界。空陣列也校驗終端使用者範圍。零超時不回寫，因此可讀但只讀的零 timespec 可以成功，呼叫不讀取或推進牆鍾。

規則核對了八個固定釋出版本的 `fs/select.c`：`ppoll`、`do_sys_poll`、`do_pollfd`、`poll_select_set_timeout` 和 `poll_select_finish`。存活 pidfd 的就緒狀態來自 `pidfd_poll`，前六個版本位於 `kernel/fork.c`，後兩個位於 pidfs：

[5.10 fs/select.c](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/select.c) · [6.18 fs/select.c](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/select.c) · [6.6 kernel/fork.c](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/fork.c) · [6.12 fs/pidfs.c](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/pidfs.c) · [6.18 fs/pidfs.c](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/pidfs.c)

版本間退出與回收通知不同，均不屬於固定存活任務子集。阻塞等待、臨時掩碼、訊號投遞及命名 Bionic `ppoll` 包裝仍需要獨立契約。

## 讀取與列舉延伸屬性

`getxattr`、`lgetxattr`、`fgetxattr` 透過 `linux_kernel.gki` 或 `linux_kernel.xattr_query_import` 取得檢查順序。`listxattr`、`llistxattr`、`flistxattr` 不需要此順序。x86-64 與 arm64 支援原始系統呼叫、Bionic `syscall` 和六個同名函式。

在 `linux_files.files` 的一般檔案加入 `extended_attributes`。`queries` 每筆設定 `bytes_hex` 或正值 `errno`（1 至 4095）。`list` 依序列出可見名稱，每個名稱以 NUL 結尾。列舉失敗時改用 `list_errno`。範例的 `user.kind` 為 3 位元組，清單為 22 位元組。讀取未宣告結果的 `user.hidden` 會停止。

```json
{
  "linux_kernel":{"xattr_query_import":"target-before-name"},
  "linux_files":{"files":[{"path":"/fixture/attrs","bytes_hex":"616263",
    "extended_attributes":{
      "queries":[{"name":"user.kind","bytes_hex":"4100ff"},
                 {"name":"user.empty","bytes_hex":""},
                 {"name":"user.missing","errno":61}],
      "list":["user.kind","user.hidden"]}}]}
}
```

大小為零時傳回所需長度。緩衝區不足時傳回 `ERANGE` 並保留原資料。空值或空清單傳回零。重新命名保留觀測，讀取時檔案位置不變。尚未支援其他物件、符號連結走訪、`getxattrat` 與修改操作。

## 已實現的程序 CPU 時鐘子集

顯式選擇 GKI 後，`clock_gettime` 接受 PROF、VIRT、SCHED 的負數編碼程序 CPU 時鐘 ID，取引數的低 32 位有符號值。編碼 PID 與時鐘類別標識 `linux_time` 中的顯式樣本。當前程序隱式存在；提供其他程序的樣本前，必須在封閉任務清單中將其宣告為存活執行緒組首領：

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true}]},"linux_time":{"advance_on_idle":true,"clocks":[{"id":1,"seconds":10,"nanoseconds":0},{"id":2,"seconds":3,"nanoseconds":4},{"id":-16006,"seconds":7,"nanoseconds":9}]}}
```

`-16006` 表示 PID 2000 的 SCHED 時鐘；PROF 與 VIRT 是獨立觀察值。當前程序的 SCHED ID 2、-6（編碼 PID 零）與 -8006（PID 1000）共用一個樣本，對應 PROF 別名為 -8／-8008，VIRT 別名為 -7／-8007。重複別名即使數值相同也拒絕。CPU 秒數須非負，納秒須規範化。空閒推進僅改變牆鍾 ID 0、1、4、7，所有程序 CPU 樣本保持固定；指令執行不推斷 CPU 用量。

當前任務自身 TID 也標識其程序組，包括未宣告外部任務清單的 Android 協作式執行緒模式。外部目標在封閉清單中缺失或為存活非首領時，在訪問目標緩衝區前返回 `EINVAL`；省略清單仍不支援此查詢。已知組缺少顯式樣本時也在訪問目標前停止為不支援。非法 CPU 時鐘類別返回 `EINVAL`；有效樣本進入共享使用者複製，可以返回 `EFAULT`。原始陷阱保留負錯誤，只有 Bionic 更新 errno 並返回 -1。

目標與類別規則依據各固定釋出版本的 `pid_for_clock`、`posix_cpu_clock_get`、時鐘分派器及 ID 定義：

| 請求分支 | 程序 CPU 時鐘原始碼 |
| --- | --- |
| `android12-5.10` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/time/posix-cpu-timers.c) |
| `android13-5.10` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/time/posix-cpu-timers.c) |
| `android13-5.15` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/time/posix-cpu-timers.c) |
| `android14-5.15` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/time/posix-cpu-timers.c) |
| `android14-6.1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/time/posix-cpu-timers.c) |
| `android15-6.6` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/time/posix-cpu-timers.c) |
| `android16-6.12` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/time/posix-cpu-timers.c) |
| `android17-6.18` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-cpu-timers.c) |

固定版本的 `init/Kconfig` 預設啟用 POSIX 定時器，其 GKI defconfig 未停用；參見 [6.18 init/Kconfig](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/init/Kconfig).

FD 時鐘判別與 CPU 路由還依據固定的 [6.18 分派器](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-timers.c)和[時鐘 ID 定義](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/linux/posix-timers_types.h)。基於 FD 的時鐘仍不支援。編碼的執行緒 CPU 時鐘會檢查本機執行緒的生命週期。ID 3 指向呼叫該函式的執行緒。任務清單是固定來賓觀察值；許可權、名稱空間、程序生命週期及 CPU 用量計量的擴充套件需要各自明確的支援契約。

## 複製普通檔案

Android 16 的 6.12 核心和 Android 17 的 6.18 核心支援 `F_CREATED_QUERY`（1028）和 `F_DUPFD_QUERY`（1027）。前者檢查這次開啟是否建立了檔案，後者比較兩個描述符是否共用同一開啟物件。較早的固定版本對普通描述符回傳 `EINVAL`，對 `O_PATH` 回傳 `EBADF`。失效的描述符始終回傳 `EBADF`。對有效描述符發起這些查詢時，必須顯式選擇 GKI。

在匿名記憶體檔案上，8 個版本都支援 `MFD_CLOEXEC` 與 `MFD_ALLOW_SEALING`。使用 `MFD_EXEC`、`MFD_NOEXEC_SEAL` 或 `F_SEAL_EXEC` 需要選定 GKI。截至 6.1，這些旗標回傳 `EINVAL`。6.6 至 6.18 按 `vm.memfd_noexec=0` 建模，預設權限 `0777`。`MFD_NOEXEC_SEAL` 選擇 `0666`，初始僅有 `F_SEAL_EXEC`，與 `MFD_EXEC` 同時使用回傳 `EINVAL`。給帶執行位的檔案加上 `F_SEAL_EXEC` 也會禁止縮小、增長、寫入和未來寫入。這裡只模擬中繼資料和資料操作。

普通開啟末級符號連結時，`O_NOFOLLOW` 回傳 `ELOOP`，再加 `O_DIRECTORY` 回傳 `ENOTDIR`，獨佔建立回傳 `EEXIST`。記憶體檔案和目錄會在描述符副本之間共享 `O_NONBLOCK`，開啟後去掉 `O_NOCTTY`。

`openat2` 在八個版本上都接受 `RESOLVE_CACHED`。從 6.1 起，`O_CREAT | O_DIRECTORY` 回傳 `EINVAL`。舊版不模擬這種建立方式。至 6.12 為止，旗標檢查會清除內部第 26 位。6.18 將它作為未知旗標拒絕。

`open` 和 `openat` 收到 `O_PATH`（`0x200000`）時只保留路徑、目錄、不跟隨連結和執行時關閉這四個旗標。`O_NOFOLLOW` 在 arm64 上為 `0x8000`，在 x86-64 上為 `0x20000`。可以用路徑描述符進行相對目錄查找，或引用已宣告的末級符號連結。`poll` 回傳 `POLLNVAL`。八個固定版本的 `pselect6` 在各個結果集合中都包含此位。

LP64 來賓在 x86-64 和 arm64 上呼叫 `fallocate` 的系統呼叫號分別為 285 和 47。API 28 原生設定可用 `fallocate` 或 `fallocate64` 在追蹤的記憶體檔案中預留或釋放區間。

LP64 來賓在 x86-64 和 arm64 上呼叫 `sendfile` 的系統呼叫號分別為 40 和 71，`copy_file_range` 分別為 326 和 285。兩者共用 [Linux 的檔案游標和寫入額度](process-emulation.md#explicit-memory-files)。API 28 的 Bionic 可以按名稱匯入 `sendfile` 和 `sendfile64`。呼叫 `copy_file_range` 時使用 `syscall` 或原始系統呼叫。

## 驗證與後續覆蓋

`LinuxPIDFDTests.cpp` 使用獨立的 x64／AArch64 O0／O2 ELF 樣例，覆蓋八個分支及可用後端，檢查標誌、共享檔案表、限額／複用、標量／向量錯誤順序、元資料故障、限長與原始範圍、清單省略／封閉、非首領和描述符耗盡前的目標查詢。`AndroidSyscallTests.cpp` 在普通、Android packed 和 RELR 的 O0／O2 六種配置中複驗 raw／Bionic 所有權、查詢和 errno。原始碼及模型執行只證明此係統呼叫子集，尚無逐個啟動全部固定 GKI 映像的原生測試；擴充套件其他 Linux 發行版前須逐服務保留版本、配置和觀察值證據。

CPU 時鐘用例還驗證身份及輸出順序、獨立類別、顯式觀察值校驗，以及 CPU 樣本與空閒牆鍾推進的分離。`AndroidTimeTests.cpp` 檢查命名／原始呼叫的程序 CPU 輸出和邊界哨兵；協作式 syscall 樣例檢查當前非首領 TID 的別名。

`ZeroTimeoutPollRetainsReadinessAndOrderedCopies` 覆蓋八個 GKI 分支的 O0／O2 原始呼叫，檢查存活／負數／已關閉描述符、重複計數、引數收窄、超時／掩碼順序、只讀零 timespec、全部元資料先於就緒，以及後續故障保留較早 `revents`。`ZeroTimeoutPollKeepsUnobservedBoundaries` 保留核心、限額、掩碼、等待和就緒狀態的未知邊界。Android 的 `ReleasedGKIZeroTimeoutPollSharesRawAndBionicResults` 在六種打包配置中複驗共享表和 errno 所有權。

**語言**：[English](../mips.md) | [简体中文](../zh-CN/mips.md) | [繁體中文](mips.md) | [日本語](../ja/mips.md) | [한국어](../ko/mips.md) | [Français](../fr/mips.md) | [Deutsch](../de/mips.md) | [Español](../es/mips.md) | [Italiano](../it/mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← 文件索引](README.md)

# MIPS 分析

> 本頁是[英文指南](../mips.md)的精簡譯本，保留適用範圍、命令與支援邊界；各版本的執行證據、執行次數與驗證紀錄以英文指南為準。

實驗性的 MIPS 分析路徑以已連結的 ELF 程式為對象，支援兩種位元組序下的經典 MIPS32/o32 與 MIPS64/n32、n64 指令。各設定檔涵蓋：

- 經典 Release 1、2、3、5 的整數指令、FR=0/FR=1 純量浮點指令，以及 FR=1 paired-single 指令；
- 經典與 microMIPS Release 6 的整數及 FR=1 浮點指令；
- R6 之前的 microMIPS 純量/paired-single 浮點與整數設定檔；
- MIPS16e32、MIPS16e2，以及 Release 5/o32 與 n64 的 MSA；
- 經典 MIPS IV/V n32/n64：接受已實作的整數與浮點部分，並逐版本檢查指令。

所選的 ELF 設定檔決定暫存器寬度、位元組序、堆疊佈局與 LLVM 目標三元組。MIPS64 與 AArch64 是不同的指令集。

DWARF 2/3 的位元欄位佈局在轉換儲存單元內的偏移時，使用目標位元組序。對於未連結的 n32 ELF 物件，LLVM 原始碼建置與 r8 SDK 會從明確的重定位加數讀取除錯字串偏移；使用 r7 時，請先連結該物件。

## 原生 LLVM 輸出

`neverd_lift_to_obj` 將已載入的 ELF 設定檔交給 NeverSight LLVM Mips 後端。`neverd_roundtrip_obj` 傳回 ELF 可重定位物件，其函式清單列出已定義的函式符號及其 ELF 大小。請使用目標連結器放置各節區並解析重定位。

| 輸入 ABI | 暫存器與指標 | 原生輸出 |
| --- | --- | --- |
| o32 | 32 位元指標與四個引數字，包括使用 64 位元 GPR 的 MIPS III | ELF32，兩種位元組序 |
| n32 | 64 位元 GPR 搭配 32 位元指標 | ELF32，帶有 `EF_MIPS_ABI2`，兩種位元組序 |
| n64 | 64 位元 GPR 與指標 | ELF64，兩種位元組序 |

對於純量經典 MIPS32 與 MIPS64，ELF 標頭標示為 Release 1。不論經典或 microMIPS，Release 3 與 5 都與 Release 2 共用標頭旗標，其 ISA 修訂版本取自 `.MIPS.abiflags`。純量 microMIPS 記錄帶有 microMIPS ASE 位元；沒有這筆記錄時，載入器只接受 Release 2 子集。MIPS32 Release 1/o32 另接受帶傳統 NaN 的 MIPS16e，且 ELF 標頭與任何 ABI 記錄必須在 MIPS16 能力上一致。Release 1 在反組譯與提升時使用自己的指令編碼：後來指派給 EHB 的編碼在此視為 SSNOP，而 ROTR 需要 Release 2 或另行標示的 SmartMIPS 擴充。

後端依輸入選擇歷史 ISA 或 Release、浮點 ABI 與位置無關定址。函式屬性可選擇經典、MIPS16 或 microMIPS 編碼；若某個函式的覆寫改變了輸入的 ISA 或呼叫慣例，則會產生診斷。壓縮函式符號帶有各自的指令模式，原生連結器據此建構可呼叫的指標。在經典與 microMIPS 函式之間切換時，Release 6 呼叫使用帶標記的位址；被呼叫端的模式若要到連結時才確定，則由 LLD 提供模式切換 thunk。

NeverSight LLVM 分支以帶編號的 SDK 修訂版發行，所選修訂版決定原生輸出的能力範圍：

| SDK | 新增的原生輸出能力 |
| --- | --- |
| r7 | 僅限 ABI 已驗證的經典設定檔 |
| r8 | MIPS III/o32、MIPS V、MIPS16 與 microMIPS o32，以及固定位址輸出 |
| r9 | 兩種位元組序下 Release 2、3、5 的純量 microMIPS64 函式本體；n32 維持 ELF32 指標，n64 維持 ELF64 指標 |
| r10 | 這些 ABI 與位元組序下的純量 microMIPS64 Release 6 物件與固定位址輸出 |
| r11–r13 | microMIPS R6 `ALIGN` 的暫存器順序、編碼為 `0x47e3` 的 `jrc16 $ra`，以及用於區域無條件分支的 `bc`（舊版 SDK 在 microMIPS R6 程式碼產生時會回報診斷）；經典 MIPS 與 MIPS16 之間的直接呼叫，函式指標上保留 ISA 標記；MIPS16 的 PIC 呼叫、硬體浮點轉接器、small-data 與靜態 TLS 存取 |
| r14–r19 | 由 LLD 解析 `R_MIPS16_PC16_S1` 的擴充 MIPS16 分支；MIPS16 常數池載入；`-save-temps=obj` 寫出的 MIPS16 文字；MIPS16 與 microMIPS R6 保存下來的位置無關 C 組合語言；microMIPS R6 上被拒絕的延遲零比較別名與分支巨集 |
| r20–r23 | MIPS16 與 microMIPS 的例外呼叫點範圍與 landing pad；保留 ISA 位元的 DWARF 返回位址查詢；microMIPS 的窄載入與 64 位元浮點暫存器字傳輸；ELF 讀取器從 MIPS ABI 旗標取得浮點暫存器寬度 |
| r24 | 鎖定 x86 部分載入程式碼產生修正與 Windows 子行程逾時修正；MIPS 目標原始碼與 r23 相同 |
| r25 | n32 bitcode 在 Linux 與裸機上以 ELF32 連結；GP64 o32 雙字回傳；跨封存檔成員（原生、Full LTO 與 ThinLTO）合併 ISA 與浮點 ABI 旗標；o32 連結器為經典與 MIPS16 函式之間的呼叫提供浮點轉接器 |
| r26 | 組譯器與 LLD 可為兩種位元組順序的 MIPS16 o32 共享函式庫產生並解析全域動態與區域動態 TLS 重定位。 |

該分支也透過 `addPassesToEmitBinaryRewrite` 輸出固定位址的程式碼與資料：函式範圍以其實體位元組位址回報，指向壓縮函式的指標帶有標記。原生檢查涵蓋 4 GiB 以上的 n64 位址。直接呼叫會檢查對齊，以及由 PC+4 選定的跳轉區域（包含模式切換）。固定位址輸出會回報需要 veneer 的跳轉，以及需要由連結器持有 GOT、GP 或 TLS 狀態的參照。對於由現成可重定位物件建置的可執行檔，`neverd patch --relink` 使用 LLD 重新解析整個程式，請參閱[重新連結](#relinking-a-mips-elf-executable)。

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### 重新連結 MIPS ELF 可執行檔或共享函式庫

`neverd patch --relink` 需要：一個已連結的可執行檔或共享函式庫、依連結順序排列的原始 MIPS 物件與函式庫、一個重新建置的物件，以及原始的 LLD 腳本。它會先逐位元組重現輸入 ELF，再把重新建置的物件換到同一位置，連結完整的程式。原始物件與重新建置的物件都必須定義指定的全域函式，且 ELF 符號大小不為零，因此請在已連結的 ELF 中保留符號表。輸出會繼承所開啟輸入 ELF 的權限。

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **資訊清單。** 路徑相對於資訊清單檔案。請提供自足式的連結器腳本。若原始連結使用了 LLD 的 `--emit-relocs`，請設定 `"emitRelocs": true`，讓兩次連結都保留靜態重定位記錄。若使用了 `--gc-sections`，請設定 `"gcSections": true`；兩次連結隨後都會捨棄未被參照的輸入節區，並在對應的佈局中遵循 `KEEP()`。兩個選項預設皆為 `false`，可以同時使用。針對特定檔案的選擇器，請以與物件引數相同的相對路徑撰寫，例如 `"../objects/unit.o"(.text.calc)`；`*(.text.calc)` 這類選擇器會比對任何物件中的該節區。
- **`section` 模式。** `sectionLayout` 必須把函式放進指定的可執行輸出節區，且範圍與其原始範圍不相交。函式可以變大，呼叫端由 LLD 解析。
- **`inplace` 模式。** 沿用原始佈局，`sectionLayout` 與 `section` 為選用。函式必須在相同的虛擬位址與檔案偏移處放進其原始範圍。程式進入點、各載入區段，以及該範圍之外所有已載入的位元組，都必須與原始檔案一致。
- **發佈。** 兩種模式都會檢查目標 ABI，並以原子方式發佈可執行檔。每個 ELF 的進入點位址必須指向帶 `PF_X` 的 `PT_LOAD` 區段中有檔案支撐的位元組，第 0 位元用於選擇進入點的 ISA 模式。
- **原始連結。** 以相同的 LLD 驅動程式、物件順序與佈局連結原始程式，例如 `ld.lld -static -T base.ld -o app start.o calc.o`。靜態位置無關可執行檔（PIE）使用 `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`；NeverD 會辨識帶有 `DF_1_PIE`、沒有直譯器、也沒有共享函式庫相依性的 `ET_DYN` 可執行檔，其資訊清單與固定位址可執行檔相同。在 PIE 中，`inplace` 讓函式相對於映像基底位址的位址維持不變。
- **動態程式與共享函式庫。** 對動態連結的可執行檔，請把原始 MIPS 共享函式庫依其連結位置列入 `objects`；直譯器路徑、固定位址或 PIE 模式、執行階段搜尋路徑，以及立即繫結或 origin 旗標，都取自原始 ELF。對共享函式庫，請設定 `"shared": true`，並提供其原始連結佈局、有序的連結輸入與重新建置的函式物件。LLD 以 `-shared` 與記錄下來的 SONAME 重現該函式庫，NeverD 會比較公開的動態符號及其版本、繫結與資料大小，以及版本定義及其父版本。
- **封存檔與 LTO。** 把每個一般靜態函式庫依原始位置列入 `objects`，例如 `["crt.o", "app.o", "calc.o", "libc.a"]`。兩次 LLD 呼叫使用同一個封存檔，並依需要選取其成員。Thin 封存檔參照外部成員，因此請在原始連結中提供一般封存檔。一般封存檔可以同時包含原生 MIPS 物件、Clang Full LTO bitcode 與 ThinLTO bitcode。若選定的函式本身使用 Full LTO 或 ThinLTO，請在原始建置時執行該分支的 `ld.lld -r -o calc.o calc.bc`，保留這個可重定位 ELF 物件，並以同樣方式產生替換物件。連結器會檢查每個被選中封存檔成員的浮點呼叫慣例；若硬體浮點呼叫端與軟體浮點被呼叫端對 `double` 的傳遞方式不一致，兩種模式都會保留先前的輸出並回報 ABI 衝突。
- **升級 LLD。** 在 `--linker-path=/path/to/new/ld.lld` 之外，再傳入 `--original-linker-path=/path/to/old/ld.lld`。第一個驅動程式必須重現整個原始檔案，包括記錄在 `.comment` 中的連結器版本；第二個驅動程式必須產生全新的 ELF。若它成功結束卻沒有寫出檔案，兩種模式都會報錯，並保留先前的輸出。預設情況下兩次連結都使用 `--linker-path`，其預設值為 `ld.lld`。相對的連結器路徑與 `PATH` 中的相對項目，都從你執行 NeverD 的目錄解析。
- **Linux 分頁大小。** 設定 `"linuxPageSize": 65536` 可要求 64 KiB 分頁佈局；此選用欄位接受 4096、8192、16384、32768 與 65536。兩種模式在發佈前都會檢查原始與重新建置的 ELF：整個程式標頭表必須放進一個目標分頁，有檔案支撐的對映必須具有同餘的檔案偏移與虛擬偏移，已佔用的載入分頁必須遞增排列且互不相交（含零填充的尾端）。佈局衝突時會回報目標分頁大小與區段位址。可用 `getconf PAGESIZE` 或 `getauxval(AT_PAGESZ)` 讀取部署用核心的分頁大小。
- **`.comment` 空間。** 較短的 LLD 產生器字串會縮小 `.comment` 並移動節區表；若第一個載入區段包含 ELF 標頭，即使只有函式程式碼改變，`e_shoff` 也會隨之變動。對 `inplace` 更新，原始連結對映表會給出應為 `.comment` 預留的位置與大小。下面這個 o32 佈局在 `.mdebug.abi32` 之後預留原本 267 位元組的節區：

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

原始連結器仍須使用此佈局重現整個輸入 ELF。新連結器保留自己的產生器字串，較長的字串仍可能移動節區表，使 `inplace` 檢查失敗。

驗證矩陣讓每一列都在兩種位元組序下，以原始程式與兩種模式執行。其進入點案例把 `_start` 當作被選中重新連結函式的全域別名：對三種 ABI，載入器都會在經典與 microMIPS 模式下從該函式啟動，對 o32 還有 MIPS16 模式。以 Release 為基礎的 o32 列同時在 MIPS32 與 MIPS64 ISA 設定檔上執行；該分支以 `EF_MIPS_32BITMODE`、ELF32 與 o32 ABI 標記 MIPS64/o32 可執行檔，`neverd identify` 會回報 ELF 設定檔。

| 指令集 | ABI | 進入點 |
| --- | --- | --- |
| MIPS I、II | o32 | 經典 |
| MIPS III、IV、V | o32、n32、n64 | 經典 |
| MIPS32/64 R1、R2、R3、R5、R6 | o32、n32、n64 | 經典 |
| microMIPS R2、R3、R5、R6 | o32、n32、n64 | 經典與帶標記的 microMIPS |
| MIPS16 R2 | o32 | 經典與帶標記的 MIPS16 |

這些列驗證的是靜態重新連結。MIPS64/o32 的指令提升目前僅支援經典的歷史 MIPS III。

若要從 NeverD 鎖定的分支簽出建置這些工具，請執行

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

使用 `build-mips-tools/bin/ld.lld` 作為連結器，並傳入 `--clang build-mips-tools/bin/clang`，以納入 C 呼叫慣例案例。執行 `python3 scripts/check_mips_elf_relink.py qualify --help` 可查看所有工具路徑，然後在裝有 QEMU user-mode 與 pyelftools 的 Linux 上執行 `python3 scripts/check_mips_elf_relink.py execute --root products`。

## 實作邊界

- ELF 識別與載入共用類別、ISA、ABI 與編碼檢查。無節區的動態表、MIPS 全域 GOT 後綴與標準 PLT veneer 均保留符號識別，資料指標與 DWARF 框架記錄使用目標位元組序。執行階段重定位表從 `PT_DYNAMIC` 讀取，即使存在節區表亦然。未實作的重定位（包括 REL32/32/64 執行階段修正）以及匯入的資料/TLS GOT 繫結會明確失敗。
- 對固定位址的非 PIC 可執行檔，`.reginfo` 或 `.MIPS.options` 中的全域暫存器資訊記錄提供一般函式進入點處的 `$gp`；n32 會把 ELF32 的值符號擴充到 64 位元 GPR。在已連結的 o32、n32 與 n64 PIC 及 CPIC 程式碼中，一般進入點可依傳入的 `$t9` 與連結器位移建立 GP，且每條傳入路徑（包括迴圈回邊）都必須建立相同的值。
- 在 n32 上，透過符號擴充後的 ELF32 符號進行載入或儲存時，若程式被重新連結，則使用該符號的 32 位元位址；該暫存器的其他用法保留全部 64 位元。
- 經典反組譯每次取用四個位元組。延遲轉移及其延遲槽構成八位元組的語意執行單元：分支在延遲槽之前讀取條件與間接目標，在延遲槽之前寫入連結值，並在延遲槽之後轉移。Branch-likely 指令在條件為假的路徑上取消延遲槽，直接進入延遲槽的進入點則將該指令獨立解碼。
- 整數運算、移位/旋轉、比較、條件搬移、HI/LO 乘法與對齊的整數載入/儲存，都有明確的 lifter 規則。MIPS64 的字結果在 ISA 要求時進行符號擴充。寫入 `$zero` 會捨棄結果，但不會捨棄必要的記憶體效應。
- `LWL`/`LWR` 與 MIPS64 的 `LDL`/`LDR` 保留每條指令的精確位元組跨度，絕不會把一對指令合併成更寬的推測讀取。`SWL`/`SWR` 在經典、microMIPS 與 MIPS16e2 編碼中共用部分儲存契約，R6 之前的經典 MIPS64 與 microMIPS64 也會提升 `SDL`/`SDR`。
- o32 使用 `$a0`–`$a3`、16 位元組的呼叫端引數區，以及用於 64 位元整數的對齊暫存器對。n32 與 n64 使用 4–11 號暫存器與八位元組引數槽。n32 選擇帶 ABI2 的 ELF32 與 64 位元 ISA：其指標與 C `long` 佔四個位元組，而通用暫存器與保存的連結值佔八個位元組。我們不宣稱提供完整的具型別 ABI 重建。
- 字 `DIV`/`DIVU` 同時定義 HI/LO。除數為零時，兩個 LowIR 結果都為未知，不會臆造算術例外，也不採用某款 CPU 的特定值。產生的原始碼有明確更窄的定義域：**每個保留下來並被執行的除法都要求除數不為零**。其執行階段定義域檢查不是 MIPS 例外。
- 歷史 MIPS I–III 設定檔、已驗證範圍之外的浮點形式、陷阱運算，以及下文範圍之外的 MSA/DSP 形式，涵蓋仍不完整。不支援的指令、缺少的延遲槽，以及延遲槽中的轉移都會產生錯誤，而不是以 NOP 取代。通用的聚合型別原始碼 ABI 分類、任意 PIC/gp 還原、原始輸入的目標選擇與原生程式碼改寫均不在支援範圍內。Unicorn 是測試參考，不是 NeverD 的 MIPS 客體執行後端。

## 經典 MIPS32 DSP 狀態與緊縮運算

DSP 切片接受兩種位元組序下的經典 MIPS32r2/o32 ELF，前提是 `.MIPS.abiflags` 宣告了 DSP ASE；當 ABI 旗標包含 0x2 位元（單獨出現或與 DSP 位元同時出現）時，也接受 DSPR2。它涵蓋 `RDDSP`、`WRDSP`、緊縮的 `ADDU.QB`、`ADDQ.PH` 與 `SUBQ.PH` 運算及其飽和形式、緊縮移位、精度轉換、複製、索引載入、累加器操作、`CMP.PH` 與 `BPOSGE32`，以及 46 條 revision-two 指令。對 DSPControl 的狀態影響（如黏滯溢位位元與條件位元）在目的暫存器為 `$zero` 時依然保留。重用解碼器時會採用目前映像的特性證據：Capstone 即使辨識出某個編碼，缺少該證據時也不構成提升它的授權。DSP64、壓縮 DSP/MSA，以及 Release 6 的 DSP 緊湊分支 `BPOSGE32C` 有各自獨立的 ISA 與 ABI 要求。

## microMIPS 指令與原始碼邊界

載入器接受已連結的 r2 與 r6 microMIPS ELF（o32、n32、n64，兩種位元組序），並對照任何可用的 `.MIPS.abiflags` 證據檢查 ELF 標頭。`st_other` 給出每個已定義函式的編碼，偶數的 `st_value` 也可以指向 microMIPS 函式。進入點標記、符號範圍與傳入控制流程的模式必須一致。混合映像在探索、CFG 建構與 SDK 指令流程請求中保留區域模式證據；未知的目的地絕不會被悄悄當作經典程式碼。純量解碼器把明確的 microMIPS 編碼對映到現有的整數語意形式，R6 之前的 microMIPS 浮點編碼則與經典 COP1 共用同一套語意實作。實體指令佔兩個或四個位元組，連結值保留呼叫端的模式標記。兩條原始碼路徑都保留選擇或排除 microMIPS 與 MIPS16 編碼的明確函式屬性，原始碼返回必須證明捕獲到的傳入 RA 及其模式位元。原始碼測試針對有界的整數與浮點葉函式、記憶體效應、o32 堆疊引數，以及分支/延遲槽擷取。完整的 microMIPS ISA 涵蓋仍屬另外的工作。

## MIPS16e32 整數與控制子集

已連結的 MIPS32 R1 與 R2 o32 ELF 可以在標頭以及（若存在）`.MIPS.abiflags` 中宣告 MIPS16。函式符號使用 `STO_MIPS_MIPS16`，與之重疊的 microMIPS 位元不會改變 ISA 系列。旗標、符號、進入點標記或模式範圍相互衝突時都會報錯，且 MIPS16 與 microMIPS 不能共存於同一個被接受的映像中。純量集合包括 `LI`、`ADDIU`、`ADJSP`、`CMPI`、邏輯與比較形式、移位、`MULT`/`MULTU`、`MFHI`/`MFLO`、`MOVE`、一般與 SP 相對的記憶體存取，以及 `SAVE`/`RESTORE`。`EXTEND` 及其後綴構成一條四位元組指令。`B`、`BEQZ`/`BNEZ`、`BTEQZ`/`BTNEZ`、`JRC` 與 `JALRC` 沒有延遲槽，而 `JR`/`JALR` 需要一個兩位元組、非擴充、非控制轉移的延遲槽。HighC 與 LLVMC 保留 `mips16,nomicromips` 屬性。

MIPS16e2 r2/o32 要求明確的 ABI 旗標記錄中同時包含 MIPS16（0x400）與 MIPS16e2（0x4000）。其接受的四位元組 `EXTEND` 形式包括以 GP 為基底的 `ADDIU`、`ANDI`/`ORI`/`XORI`/`LUI`、GP 相對的載入與儲存、`LWL`/`LWR`/`SWL`/`SWR`、`EXT`/`INS` 以及條件搬移。鎖定的 Unicorn 早於 e2，因此它**不是**原版 e2 的參照：編碼是對照字面的 GNU 位元組與獨立的 LowIR 預期來檢查的，硬體或獨立的原版 e2 執行目前仍無法取得。系統切片（`LL`/`SC`、`RDHWR`、`DI`/`EI`、`MFC0`/`MTC0`、`PAUSE`、`CACHE`/`PREF`）是在 LowIR 層針對明確的機器模型驗證的，透過 `NdOpEmulator::setMIPSReservationModel`、`MIPSSystemContext`、`MIPSCP0Platform` 與 `MIPSCachePlatform` 繫結。HighC、LLVM 與 LLVMC 明確拒絕對這個有狀態切片進行原生降階。

## 經典 MIPS32 MSA 向量與控制暫存器

o32 MSA 設定檔要求兩種位元組序的經典或 microMIPS32 Release 5 ELF，且 `.MIPS.abiflags` 明確宣告 MSA、128 位元 CPR1 暫存器與 FP64 ABI 標記 6。其他修訂版以及 DSP/MSA 組合都會被拒絕。整數設定檔涵蓋 `MIPSMSA.def` 所述的向量運算、比較、移位、位元操作、排列以及 `LD`/`ST` 形式，另加 `MIPSMSAFloat.def` 中的浮點形式。LowIR 接受全部 32 個 W 暫存器，但原始碼驗證的範圍更窄：每個向量輸入都必須在每條傳入的葉函式路徑上已初始化，沒有映像時，所有對 `W20`..`W31` 的寫入都會被拒絕。n64 設定檔保留 `F24` 至 `F31`。通用的向量 ABI 與保存暫存器的還原仍是後續工作。

## 經典 Release 6 指令

已連結的 MIPS32r6/o32 與 MIPS64r6/n64 ELF 會選用針對該修訂版的整數解碼器。它涵蓋三暫存器乘法、乘法取高位、除法與取餘數、條件選擇、前導計數操作、位元/位元組對齊、帶縮放的運算與高位立即數運算、PC 相對的位址產生與載入，以及緊湊的條件、無條件與間接轉移。除數為零會產生明確的不可預測結果。緊湊連結保存 PC+4，使用實體立即數縮放，且不佔用延遲槽。條件緊湊分支的禁用槽中若有控制轉移，則在落空時觸發錯誤，因此提升條件緊湊分支需要後一條指令的位元組。Release 6 還會提升 `LL`/`SC`、`LLD`/`SCD`、`LLWP`/`SCWP` 與 `LLDP`/`SCDP`。已被移除的 HI/LO 與 branch-likely 編碼無法透過此設定檔使用 Release 2 的 lifter。原始碼產生目前不處理即時的保留狀態與主機板狀態效應，通用特權執行與選用的 Release 6 ASE 需要額外涵蓋。

## 一般記憶體的原始碼驗證

LowIR 保留一般載入/儲存檢查及其錯誤順序，包括無用的載入結果與延遲槽中的載入。只有當每次原始存取都有效、位於可存取的儲存範圍內，並符合目標要求的對齊時，一般 RAM 存取的 HighC/LLVM/LLVMC 等價性才算通過驗證。這不涵蓋 MMIO，也不涵蓋架構層面的記憶體錯誤傳遞。一般的 C 解參考以及現有的 MedIR/編譯器無用程式碼消除，可能刪掉未使用的載入：對未對映位址執行 `LBU v0,0(a0); LI v0,1; JRC ra` 時，原始程式與 LowIR 會觸發錯誤，而產生的 C 可能傳回 1。經典 MIPS 同樣受此限制。這是尚未解決的原始碼效應契約限制，而不是通過的錯誤等價案例；明確的 merge-load intrinsic 有各自單獨測試的效應契約。

## 測試

`unittests/lift/mips` 中的 fixture 不含廠商韌體。ELF 測試獨立於載入器建構位元組，整數語意有數學預期值與鎖定的 Unicorn 差異比對參考，控制測試涵蓋延遲槽之前的運算元擷取、可見的連結值、取消（annulment）以及獨立進入的延遲槽。

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

另有 `unittests/lift/mips/roundtrip.py` 執行器，會針對原始目標編譯產生的 HighC 與 LLVMC，並將傳回值與記憶體效應同鎖定的 Unicorn 中的組合語言原件做比較。若要在兩種位元組序與兩個 C 後端下執行 microMIPS 組合語言葉函式，請使用 `roundtrip.py --encoding micro`。環境設定請參閱[測試指南](testing.md)。已註冊的測試並不代表它在每台主機上都已通過。

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS` 比較 microMIPS 的實體 Capstone 與解碼器效能；`mips16` 與 `mips16el` 設定檔對 MIPS16 做同樣的比較。

## TP-Link 韌體工作流程

請先查看實際解出的 ELF 設定檔，而不要假定裝置是 MIPS64。為這項工作選定的官方 Archer C7 V5 US 韌體包含 387 個 ELF 子檔案，全部為 ELF32 大端序 MIPS。其中 385 個宣告為 MIPS32r2/o32；另有兩個歷史 MIPS I 物件不在初始設定檔範圍內。

韌體解包先於 NeverD 的指令分析。此映像直接公開了 XZ 壓縮的 SquashFS 檔案系統，因此不需要 tpbreak。對於受支援的加密格式，[tpbreak](https://afflicted.sh/blog/posts/tpbreak.html) 可協助取得內容；它不提供 MIPS 指令語意，也不能證明修改後的韌體可以被簽署。

請參閱 [Archer C7 分析紀錄](../firmware/archer-c7-v5.md)，其中包含官方來源、雜湊、解包邊界與選定的分析目標。韌體容器/對映由 [#1727](https://github.com/NeverSight/NeverD/issues/1727) 另行追蹤；ISA 工作歸屬於 [#97](https://github.com/NeverSight/NeverD/issues/97)。

## 歷史 ISA 與純量 FPU

### 歷史 MIPS I–III 排程

已連結的經典 MIPS I/II o32 以及 MIPS III o32/n32/n64 ELF 設定檔在兩種位元組序下皆被接受。共用的實體字目錄會拒絕後續 ISA 引入的指令、僅限特定 Release 的別名，以及相互衝突的 ABI 證據。MIPS I/II 的浮點設定檔要求成對的 32 位元 FPR，MIPS III o32 的 ELF32 使用 64 位元 GPR，指標與引數字為四位元組。每條被接受的指令在 LowIR 與 MedIR 中都帶有有序的 begin/retire 操作：分支及其已執行的延遲槽分別退役，branch-likely 被取消的延遲槽不會推進排程計時。執行要求呼叫端繫結一個 `MIPSSystemContext::Historical` 快照，它可以跨基本區塊、呼叫與不同的模擬器執行個體延續。排程會檢查 MIPS I 的載入延遲、I–III 的協同處理器搬移與條件相依性、FR=0 暫存器對，以及兩條指令的 HI/LO 讀後寫限制。未繫結時，執行會拒絕這些有序操作。

### 歷史 MIPS IV 與 V

已連結的經典 n32/n64 ELF 檔案可以在兩種位元組序下選擇 MIPS IV 或 MIPS V。`e_flags` 與 `.MIPS.abiflags` 必須在歷史架構等級上一致，該等級獨立於 MIPS32/MIPS64 的 Release 編號。歷史設定檔會拒絕現代 ASE 宣告、壓縮模式與 NaN2008 證據。IV 接受已實作的整數與純量 COP1/COP1X 切片；V 另外接受 paired-single 以及 `LUXC1`/`SUXC1`。`ROTR`、`EXT` 與 `MFHC1` 等僅限 Release 的形式無法透過 Capstone 別名進入。浮點執行沿用現有的 R6 之前的運算契約，包括傳統 NaN、捨入、黏滯旗標與已啟用的例外。實體 MIPS IV/V 硬體未經驗證，兩個 o32 設定檔的指令解碼與提升需要另行驗證。

### 經典 Release 2 純量 FPU

純量 FP 部分接受帶有明確暫存器模式證據的經典 R6 之前的 COP1/COP1X：o32 FP64（GNU FP ABI 6）或 n32/n64 硬體 double（ABI 1）確立 FR=1，帶有 32 位元 CPR1 證據的 o32 硬體 double（ABI 1）確立 FR=0。相互衝突的 CPR1 寬度、`EF_MIPS_FP64` 搭配 FR=0，以及 Release 6 下的 FR=0 都會被拒絕。FPXX 與僅含整數的映像不會確立 FPR 模式。FR=0 的 LowIR 保留 32 個獨立的實體 FPR 字，並由偶數暫存器的低字與其奇數搭檔的高字拼成一個 double。double 操作與記憶體存取會拒絕奇數暫存器運算元。

### Release 6 純量 FPU

經典與 microMIPS 的純量浮點在兩種 GPR 寬度與兩種位元組序下共用同一套 COP1 語意實作。98 種運算、轉換與比較形式包括融合的 `MADDF`/`MSUBF`，以及每種浮點寬度下全部 22 個已實作的遮罩謂詞。由呼叫端繫結的 Release 6 純量 FPU 執行器提供與具體實作相關的結果；選用的 Unicorn 轉接器選擇 `MIPS32R6_GENERIC` 或 `I6400`。HighC 與 LLVMC 透過 volatile 組合語言保留原生 COP1 操作，包括環境 FCSR 與已啟用的例外；它們的原始碼驗證要求每條傳入路徑上的 FPR 位元組都已初始化，且 ELF 設定檔明確為 FR=1。純量 float/double 引數與結果遵循 o32 FP64 或 n32/n64 硬體浮點。未指定、軟體浮點或 FPXX 的設定檔不授權浮點引數、結果或 FPR 存取。

對 n32/n64 的未型別直接呼叫，若函式本體只把實體參數轉給同一個已知目標，會沿該目標及其後所有路徑追蹤該參數；發布新的未讀位之前，先與獨立的入口證據求交。單函式選擇還會納入一批有上限的、被省略的原生函式本體，但不把它們加入選擇清單。無框架經典 ELF 過程中的條件回呼，可以在呼叫點有帶暫存器參數的固定簽名時，用帶延遲槽的 `jr $t9` 轉發完整整數返回字。跳轉在延遲槽之前捕獲 `$t9`，被呼叫函式看到延遲槽之後的參數。呼叫端需要獨立的函式入口，並且每條路徑上的 SP 和 RA 都保持不變。缺少簽名、遺失目標快照或收窄的返回載體都會被拒絕。n32 的整數返回字仍佔八位元組。

MIPS64 上，字運算元的高位必須與其符號一致。先前對同一值的檢查、從字顯式符號擴展，或帶有這些位的純量常數，都可以證明該條件。呼叫和不透明固有操作會結束局部證明。未版本化的暫存器每次讀取都可能得到新的未知值，不能攜帶證明。HighIR 與 LLVM 原始碼共用這份字證明，機器提升仍為每次檢查發出指令。對已證明為字的運算元，按位與、或、互斥或和非把同樣的運算套用到第 31 位及其上各位；結果有自己的位址對齊。全寬加法可能從符號位進位，因此其結果需要獨立檢查。n32 尾聲可以用 `ADDIU` 恢復 SP：字檢查觀察 SP 的位，不會把 `0(sp)` 處的私有暫存器保存當作已觀察。對保存位元組的實際讀取，即使更窄，仍算作觀察。

在 o32、n32 和 n64 上，保留的 R_MIPS_32 或 R_MIPS_64 重定位可以標識持有回呼物件位址的唯讀字。該字必須精確命名已定義物件，並且只有一次重定位。標識局部函式的初始化隨後為經該物件或其欄位的呼叫提供參數證據。呼叫仍使用執行階段載入的指標。n32 上，位址計算把欄位位移加到符號擴展後的字上。沒有繫結或原型時，經可變指標的間接呼叫可能在 High 或 LLVM 原始碼中遺失轉發的進入整數參數。保留 DWARF 呼叫端和函式指標型別，可在已測 n32 Release 2、3、5 和 6 程式中保留該參數。

主動態 GOT 中可寫的局部字，起初可以指向已重定位的回呼變數或回呼表。非零常數位移需要一個覆蓋整個欄位的 ELF 物件。呼叫至少傳遞初始局部常式的整數參數；為替換常式準備的額外參數會保留。兩次載入都留在程式中。當所有存取都落在分別標識的物件內時，完整 C 單元可以在動態解析器旁定義局部 GOT 字。相鄰回呼字組成的表，在每個字重定位到已知定義、或是沒有重定位、匯入和執行階段所有者的零字時，仍保留共享儲存。之後的儲存可以把回呼寫入起初為空的欄位。

在固定位址 ELF 中，載入或儲存使用的位址可以是常數加有界下標，或兩個常數之間的選擇。每一次可能的存取都必須落在其資料節內，且不越過已知物件邊界。只有記憶體運算元使用重定位後的儲存。單獨的整數用途保留原值。寬暫存器中的 n32 位址必須帶有 ELF32 位址的符號擴充。

靜態或動態連結映像中的局部 GOT 單元也可以保存對應映像之外的、依 64 KiB 頁取整的位址。兩個保留字之後，動態 GOT 的局部範圍結束於 `DT_MIPS_LOCAL_GOTNO`。若有號 16 位元位移視窗只與 GOT 自身的可寫載入段重疊，前導資料節可以為該頁提供儲存。原始碼轉換檢查區塊內每次存取的完整寬度，包括遮罩陣列下標。兩種 C 檢視都相對該節初始化可寫 GOT 字，並保持後續載入存活。對該節內物件的直接參照共享其位元組。部分載入、競爭對應或對該頁的未證明用途仍會阻止轉換。作用域 GP 記錄不能提供整映像 GP 證明。

在 32 位元 o32、n32 和 n64 上，葉函式可以把參數溢出到自己的框架中，再重載到 `v0`。所有記憶體存取必須留在活動框架內，每次返回都必須恢復堆疊指標。從溢出槽讀出的每個位元組都需要在每條路徑上有到達儲存。更窄的重載可以從自然對齊的整數溢出中選取位元組；完整的包含儲存必須在所有路徑上到達該載入，且沒有部分覆寫。位元組偏移遵循目標位元組序。同樣的來源檢查適用於儲存值和分支條件。僅有私有槽並不能確立其內容。

證明失敗時，`LowToMedConverter::tryConvert` 返回診斷。管線可以在收集直接被呼叫函式事實後重試，而不發布部分函式體。直接 `convert` 呼叫在同一失敗上仍拋出 `LowToMedConversionError`。只預留空間而不存取的葉函式必須滿足同樣的堆疊界限；計算堆疊偏移不算記憶體讀取，也不確立返回值來源。

條件分支或直線落入另一過程可以結束於合成的呼叫和返回。這對在目標處沒有指令位元組。對無框架經典 ELF 程式碼，兩個過程都需要獨立的入口符號。證明檢查分支運算元和兩個後繼、目標前的直線前綴，以及精確的呼叫和返回操作。從呼叫方入口出發的路徑也可以在普通指令之後落入。僅有合成對不能確立該轉移。

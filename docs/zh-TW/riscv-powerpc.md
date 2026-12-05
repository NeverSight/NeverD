**語言**：[English](../riscv-powerpc.md) | [简体中文](../zh-CN/riscv-powerpc.md) | [繁體中文](riscv-powerpc.md) | [日本語](../ja/riscv-powerpc.md) | [한국어](../ko/riscv-powerpc.md) | [Français](../fr/riscv-powerpc.md) | [Deutsch](../de/riscv-powerpc.md) | [Español](../es/riscv-powerpc.md) | [Italiano](../it/riscv-powerpc.md) | [Русский](../ru/riscv-powerpc.md) | [العربية](../ar/riscv-powerpc.md)

[← 文件索引](README.md)

# RISC-V 與 PowerPC ELF 分析

> 本頁是[英文指南](../riscv-powerpc.md)的精簡譯本，保留所支援的設定檔、ABI 規則、涵蓋範圍與驗證命令；逐條指令的語意細節以英文指南為準。

## 實驗性 ELF 設定檔

| ELF 機器 | 類別與位元組序 | 整數引數與傳回值所用的 ABI | 編碼 |
| --- | --- | --- | --- |
| RISC-V | ELF32，小端序 | ILP32，a0–a7，字結果在 a0，雙字結果在 a0/a1 | RV32I、M、A、整數 C、Zcb、Zba、Zbb、Zbs、Zbkb、Zicond、Zicntr 基礎計數器與 Zihpm 硬體效能計數器讀取、機器計數器和資訊讀取，以及 misa 存取 |
| RISC-V | ELF64，小端序 | LP64，a0–a7，結果在 a0 | RV64I、M、A、整數 C、Zcb、Zba、Zbb、Zbs、Zbkb、Zicond、Zicntr 基礎計數器與 Zihpm 硬體效能計數器讀取、機器計數器和資訊讀取，以及 misa 存取 |
| RISC-V | ELF32 或 ELF64，小端序 | ILP32D 或 LP64D，八個浮點引數暫存器與兩個浮點結果暫存器 | 整數設定檔加純量 F/D 運算、轉換、比較、符號注入、暫存器與記憶體傳輸、壓縮浮點記憶體形式，以及浮點控制/狀態暫存器 |
| PowerPC | ELF32，大端序或小端序 | 經典 System V，r3–r10，字結果在 r3，雙字結果在 r3/r4 | 定長純量子集，以及 VMX 的模運算、字進位輸出、位元邏輯、有號與無號的通道最小/最大值、捨入平均，以及無號位元組、半字與字的飽和加減法 |
| PowerPC64 | ELF64，大端序或小端序 | ELFv1 或明確的 ELFv2，r3–r10，結果在 r3 | 經典純量、POWER10 前綴定點形式，以及 VMX 的模運算、字進位輸出、位元邏輯、有號與無號的通道最小/最大值、捨入平均，以及無號位元組、半字與字的飽和加減法 |

### RISC-V

- **類別、ABI 與擴充證據。** ELF 類別決定 XLEN，浮點 ABI 旗標決定採用整數或雙精度浮點呼叫慣例。帶有明確 ISA 屬性的雙精度浮點映像必須宣告 D。載入器讀取經正規化的 `Tag_RISCV_arch` 屬性，以判定 M、A 及其整數子擴充：Zmmul 允許乘法，Zaamo 允許原子讀取-修改-寫入操作，Zalrsc 允許 load-reserved/store-conditional。LLVM 函式保留有證據支持的特性，包括僅含 Zca 的映像上的 Zca。明確的堆疊對齊必須符合 16 位元組的 ILP32/LP64 慣例（含其 D 變體）。RVC ELF 旗標或 C/Zca 屬性任一存在，即允許半字指令邊界；沒有擴充證據時，解碼器採用基礎整數設定檔。在半字位址上，32 位元指令可以緊接在 16 位元指令之後，lifter 以實體指令長度計算連結位址。
- **浮點。** 雙精度浮點 ABI 以 `fa0`–`fa7` 傳遞具名浮點值，整數引數則獨立佔用 `a0`–`a7`。符合條件的單成員或雙成員記錄可同時使用兩個暫存器檔案，未具名的可變引數遵循整數呼叫慣例。單精度暫存器值在 64 位元浮點暫存器檔案中以 NaN-boxing 方式存放；載入、儲存與原始暫存器搬移保留酬載位元，符號注入會檢查窄運算元的 boxing。純量 F/D 運算支援五種標準捨入模式，使用動態捨入的指令讀取 `frm`。運算、平方根、融合乘加、轉換與比較會把適用的例外累積到 `fflags`。CSR 的讀取、交換、設定位元與清除位元會存取 `fflags`、`frm` 及其在 `fcsr` 中的共用表示。具體模擬器接受明確的初始 FCSR，原生 RISC-V 輸出則在客體的浮點環境中執行這些操作。
- **位元操作與壓縮形式。** 每個擴充由 ELF 的 ISA 屬性選擇。
  - Zba 1.0 啟用三種 XLEN 寬度的移位加法形式。在 RV64 上，`add.uw`、`sh1add.uw`、`sh2add.uw`、`sh3add.uw` 與 `slli.uw` 在運算前先對第一個來源字做零擴充。
  - Zbs 1.0 啟用單一位元的清除、擷取、反轉與設定，含暫存器與立即數形式。
  - Zbb 1.0 增加帶反相運算元的邏輯運算、有號與無號的最小/最大值、旋轉、前導/尾端零計數與置位位元計數、符號與零擴充，以及 `orc.b` 與 `rev8`。
  - Zbkb 1.0 在 ELF 僅宣告 Zbkb 時接受 `andn`、`orn`、`xnor`、`rev8`、`rol`、`ror` 與 `rori`，並增加暫存器打包（`pack`、`packh`，RV64 上另有 `packw`）、`brev8`，以及 RV32 上的 `zip` 與 `unzip`。
  - Zcb 1.0 增加壓縮的位元組與半字傳輸 `c.lbu`、`c.lhu`、`c.lh`、`c.sb` 與 `c.sh`，以及 `c.zext.b` 與 `c.not`。搭配 Zbb 時另提供 `c.sext.b`、`c.zext.h` 與 `c.sext.h`；搭配 Zba 的 RV64 可使用 `c.zext.w`，M 或 Zmmul 任一存在即啟用 `c.mul`。ELF 的 ISA 屬性必須標明 Zcb 及其壓縮基礎（Zca 或 C）。
  - Zicond 1.0 增加 `czero.eqz` 與 `czero.nez`。連結的 ELF 輸入需要 `zicond1p0` ISA 屬性，重新建置的 LLVM 函式保留 `+zicond`。
- **計數器與機器暫存器。** 帶有 Zicntr 2.0 ELF 屬性時，`rdcycle`、`rdtime` 與 `rdinstret` 分別從週期、即時與已引退指令計數器讀取 XLEN 位元；RV32 讀取低 32 位元，並以 `rdcycleh`、`rdtimeh` 與 `rdinstreth` 讀取高 32 位元。四種唯讀形式是 rs1=x0 的 `csrrs` 與 `csrrc`，以及立即數為零的 `csrrsi` 與 `csrrci`；來源欄位不為零就表示要寫入這些唯讀 CSR，`csrrw` 與 `csrrwi` 亦然。原生 C 與 LLVM 讀取客體的 CSR，而 LowIR 模擬每條指令呼叫一次由 `setRISCVCounterReader` 安裝的來源，所選計數器無法使用時即停止。帶有 Zihpm 2.0 屬性時，同樣的四種形式讀取 `hpmcounter3` 至 `hpmcounter31`（RV32 上另有 `hpmcounter3h` 至 `hpmcounter31h`）；LowIR 透過 `setRISCVHPMReader` 請求一次觀測，來源缺失或觀測無法使用都會使模擬在這次讀取處停止。帶有 Zicsr 2.0，或某個蘊含它的已接受擴充時，唯讀形式還可透過 `setRISCVMachineCSRReader` 安裝的回呼讀取 `misa`、`mvendorid`、`marchid`、`mimpid`、`mhartid`、`mconfigptr`，以及機器計數器 `mcycle` 與 `minstret`（RV64 上為完整 64 位元，RV32 上為低字，高字由 `mcycleh` 與 `minstreth` 讀取）；僅含 ID 的回呼 `setRISCVMachineIDReader` 繼續為五個識別暫存器服務，無法存取的 CSR 會在寫入目的暫存器之前停止模擬。`setRISCVMISA` 設定 hart 的初始值，以及一個為寫入 `misa` 提出合法 WARL 值與指令對齊的函式，被拒絕的存取會讓兩個暫存器都保持不變。 寫入 `mcycle` 和 `minstret` 時，LowIR 透過 `setRISCVMachineCounterUpdater` 原子更新計數器。RV32 只修改所選的 32 位元半部。
- **PLT。** 已連結的 RV32 與 RV64 可執行檔與共享函式庫支援預設的 psABI PLT。載入器從程式的動態表中讀取 `R_RISCV_JUMP_SLOT`。為了指稱外部呼叫，它會檢查 PLT 項目是否載入該槽位，以及 PLT0 是否為延遲繫結計算出相同的重定位索引。此機制在移除節區標頭，以及啟用或停用連結器鬆弛時皆可運作。變體呼叫慣例與帶 landing pad 的 PLT 不在此設定檔範圍內。

### PowerPC

| PowerPC ABI | 准入與連結 |
| --- | --- |
| PPC32 System V | ELF32 且處理器旗標為零。第九個整數引數在進入時位於呼叫端堆疊指標之上八位元組處。跨模組呼叫使用 secure PLT 或經典的 BSS-PLT。 |
| PPC32 EABI | 不支援。嵌入式旗標與 VLE 可執行區域無法通過准入。 |
| PPC64 ELFv2 | 要求任一位元組序下 ABI 旗標為 2。第九個整數引數從偏移 96 開始。函式符號指明區域進入點與 r2 的保留方式。對有兩個進入點的函式發出全域呼叫時，其位址放在 r12 中；區域呼叫則在 r2 中提供被呼叫端的 TOC。 |
| PPC64 ELFv1 | 已連結映像以已配置的 `.opd` 節區，或成對的 `DT_PPC64_OPD` 與 `DT_PPC64_OPDSZ` 標籤標示其描述元表。任一位元組序下，旗標 0 與 1 都接受此佈局。第九個整數引數從偏移 112 開始。 |

- **PPC32 PLT。** 載入器從執行階段重定位表讀取 `R_PPC_JMP_SLOT`。有 `DT_PPC_GOT` 時，secure PLT 槽位存放四位元組函式指標，載入器會比對 stub 對 r11 的載入以及經 CTR 的最終轉移。在經典 BSS-PLT 中，執行階段連結器會把指令寫入項目，其重定位序號決定項目的位址與大小。兩種佈局都能在移除節區標頭的已連結映像中還原匯入。
- **ELFv2。** 函式指標指向全域進入點。載入器從 `st_other` 讀取區域進入點偏移，並沿著全域序言判定該函式的 TOC，探索階段讓兩個進入點共用同一個函式識別。MedIR 在區域呼叫處檢查傳入的 r2，在呼叫不同的全域進入點時檢查 r12。PLT 槽位存放八位元組函式指標：載入器會把 stub 對 r12 的載入及經 CTR 到其執行階段 `R_PPC64_JMP_SLOT` 的轉移比對起來，MedIR 則建模 24(r1) 處的 r2 儲存以及呼叫後到達的重新載入。兩個原始碼後端都會輸出被呼叫端的名稱，使原生連結器能選擇進入點，並在重新建置的二進位檔中建立提供者的 TOC。
- **ELFv1。** 函式指標是描述元的位址。載入器保留該位址，並依目標位元組序讀取描述元中的程式碼位址、TOC 與選用的靜態鏈。已移除符號的表可能同時包含 24 位元組項目與省略環境字的 16 位元組項目；載入器要求佈局唯一，且每個項目的目標皆可執行。經 CTR 的描述元呼叫使用從同一描述元載入的程式碼、TOC 與靜態鏈。已連結的可執行檔可用 `--emit-relocs` 保留重定位證據，透過未重定位的描述元值初始設定式發出的呼叫會回報缺少的重定位。對於 PLT 呼叫，載入器把可執行 stub 與執行階段 `R_PPC64_JMP_SLOT` 重定位所指向的內嵌描述元配對。GNU ld 還可以藉由 `R_PPC64_TOCSAVE` 把 r2 的儲存移到呼叫端的序言中，GNU 的多 TOC stub 則把呼叫端的 r2 儲存在 40(r1)；無法解析的描述元目標、含糊的 TOC 與無法辨識的儲存/還原序列需要額外證據。 兩種位元組順序下，`fast-decompile` 都採用描述符的 r2 和 r11，並在 r2 相符時辨識相依於 TOC 的 PLT 匯入。
- **分支。** PPC32 與 PPC64 會提升條件直接呼叫（相對與絕對）、經 LR 或 CTR 的呼叫，以及經 CTR 的條件跳轉。經 CTR 的分支會清除其低兩位元，並要求 BO 編碼使 CTR 維持不變。對於條件 CTR 跳轉，LowIR 保留暫存器目標與落空路徑，原始碼與 LLVM 投影則要求已證明的區域跳轉目標集合。`isel` 可以在 `mtctr` 之前於區域標籤位址之間做選擇；兩個位址都會在對齊後檢查，未知的可選位址會使目標集合維持未解析。
- **旗標。** PPC64 運算建模常見的 CA、OV 與 SO 位元。完整讀取 XER 需要處理器提供 ISA 3.0 的 CA32 與 OV32 欄位的證據，目前會被拒絕。純量編碼與旗標定義遵循 ISA 2.07b 與 3.1c 版本的第 I 冊與第 II 冊。
- **VMX。** 支援的操作有：位元組、半字與字通道的無號與有號最小/最大值（例如 `vminub` 與 `vmaxsw`；POWER8 新增 `vminud`、`vmaxud`、`vminsd` 與 `vmaxsd`）、模加減（`vaddubm`、`vadduhm`、`vadduwm`、`vsububm`、`vsubuhm`、`vsubuwm`；POWER8 新增 `vaddudm` 與 `vsubudm`）、字進位輸出（`vaddcuw` 與 `vsubcuw`）、128 位元邏輯運算 `vand`、`vandc`、`vor`、`vxor` 與 `vnor`、捨入平均（`vavgub`、`vavguh`、`vavguw`、`vavgsb`、`vavgsh` 與 `vavgsw`，向正無限大捨入），以及無號飽和加法 `vaddubs`、`vadduhs` 與 `vadduws`，與無號飽和減法 `vsububs`、`vsubuhs` 與 `vsubuws`。當總和超過通道最大值，或差值小於零時，結果會被箝位，並設定黏滯的 VSCR[SAT] 位元，LowIR 透過 `getPowerPCVSCRSat` 公開它。兩個 C 投影都使用 AltiVec 進位內建函式，LLVM IR 使用對應的 PowerPC intrinsic，因此重新編譯進位操作只需要 VMX。原生 LLVM 輸出選擇 AltiVec 並停用 VSX。AltiVec ABI 在 v2 至 v13 中傳遞向量，並在 v2 中傳回向量。

## 分析涵蓋範圍

| 階段 | RISC-V | PowerPC |
| --- | --- | --- |
| 識別與載入 | ELF 類別、機器、旗標與屬性 | ELF 類別、機器、ABI 旗標與位元組序 |
| 解碼與提升 | 整數 ALU 與字操作、載入/儲存、分支、跳轉、乘/除、Zca 與 Zcb 整數壓縮形式、柵欄、原子操作、暫存器打包與位元置換、基礎與硬體效能計數器讀取、機器計數器和資訊讀取與 misa 存取、純量 F/D 操作與浮點控制/狀態暫存器 | 整數 ALU、有號與無號字/雙字除法、VMX 無號位元組/半字/字飽和加減法、位元組/半字/字/雙字模加減、有號與無號的通道最小/最大值、字進位輸出、逐通道置位位元計數、CR 比較與位元操作、LR/CTR 傳輸、進位與溢位形式、旋轉/遮罩、一般、更新形式與位元組反轉的載入/儲存、保留與屏障 |
| CFG 與呼叫慣例 | 直接與間接跳轉/呼叫，經 ra 返回，整數與雙精度浮點 ABI 引數暫存器 | 直接與條件分支、CTR 迴圈、條件直接與間接呼叫、CTR 跳轉與受保護的 LR 返回、整數暫存器引數 |
| 原始碼與 LLVM | 針對已驗證整數子集與純量 F/D 操作的 HighC、LLVM IR 與源自 LLVM 的 C，包括 RISC-V 捨入與 FCSR | 針對已驗證 PowerPC 子集、依目標位元組序執行的相同階段 |
| 原生改寫 | 不支援 | 不支援 |

- **32 位元目標上的寬值。** 單獨選中時，直線型 RV32 或 PPC32 葉函式可以根據前兩對引數建立 64 位元和；兩個結果暫存器都必須持有相應的和，且低位加法的進位必須傳到高位加法。在 RV32 與 PPC32 上，編譯器執行階段輔助函式 `__ashldi3`、`__ashrdi3` 與 `__lshrdi3` 接受一個雙字，後接移位計數。還原過程會檢查實際的計數暫存器、分支方向以及到達各個返回點的值；字不相符、儲存不相符或路徑未被證明時，獨立結果維持為一般字寬。PowerPC 的 `slw` 與 `srw` 使用計數的六個位元。
- **PowerPC 除法與乘法。** 除法保留商、記錄的 CR0 比較以及對 XER 的 OE 更新。重新編譯的 C 與 LLVM 使用原生除法，由目標決定未定義位元（包括除以零與有號溢位），即使運算元相同，每條除法也各自獨立執行；LowIR 模擬器把這些位元追蹤為未知。在 PPC64 上，`mullw` 寫入兩個運算元低 32 位元的完整有號乘積，`mullwo` 在該乘積放不進有號字時設定 OV，`mulldo` 測試雙字乘積能否放進有號雙字；兩者都會更新黏滯的 SO。`mulhw` 與 `mulhwu` 把乘積的高字放進 GPR 的低字。在 64 位元模式下，GPR 的高字以及記錄的 LT、GT 與 EQ 位元未作規定，因此 LowIR 讓它們維持未知，重新建置的 C 與 LLVM 對每次出現都執行原生指令。`mfocrf` 與 `mtocrf` 只指定條件暫存器的一個欄位；LowIR 如同 QEMU 一般為 `mfocrf` 的未定義位元選擇零，指定其他數量的欄位則不予提升。
- **原子操作與位元組反轉傳輸。** RISC-V 原子操作保留寬度與 acquire/release 位元，HighC 與源自 LLVM 的 C 使用針對目標的 GNU 行內組合語言來實作排序與保留指令。LowIR 模擬器在單一 hart 模型下計算對齊的一般記憶體；條件儲存需要已知的保留狀態，多 hart 干擾、裝置記憶體與客體例外傳遞都不在該模型之內。在 PPC32 與 PPC64 上，`lhbrx`、`lwbrx`、`sthbrx` 與 `stwbrx` 以相反位元組序傳輸半字或字，PPC64 還支援 `ldbrx` 與 `stdbrx`，Power ISA 3.0 的 `cnttzw` 與 `cnttzd` 則計算尾端零。
- **POWER10 前綴形式。** 在一般 PPC64 程式碼中，`paddi`、`plbz`、`plhz`、`plha`、`plwz`、`plwa`、`pld`、`pstb`、`psth`、`pstw` 與 `pstd` 使用有號 34 位元位移。兩個指令字各自遵循 ELF 位元組序。PC 相對形式使用其前綴的位址並要求 RA 欄位為零，且這條八位元組指令必須落在同一個 64 位元組擷取區塊內。
- **跳轉表。** 已連結的 RV32 或 RV64 函式可以用同一個 `lui` 與 `addi` 序列建構整數常數與表位址。在索引載入處，只要全部可能讀取的範圍落在有檔案支撐的唯讀儲存內，並維持在已知資料物件邊界之內，MedIR 就能還原該表。無界索引、跨相鄰物件的讀取或可寫入的對映仍需要其他位址證據。
- **設定檔之外。** 嚴格的 lifter 會在原始 VA 處回報不支援的指令。其他 RISC-V 系統與 CSR 指令、V 擴充與廠商擴充仍需要提升支援。更多的 PowerPC VMX 操作、VLE、SPE、VSX、其他前綴形式與系統指令同樣不在此設定檔範圍內。相對重定位依目標位元組序寫入連結時的指標，全寬絕對重定位則保留符號與加數。PowerPC 的浮點引數、可變引數及聚合型別呼叫需要另行的 ABI 涵蓋。分析前，請先連結帶有針對已配置節區的重定位的物件。原始韌體對映與原生客體執行有各自獨立的進入點與涵蓋。

## 驗證

CTest 套件涵蓋已移除符號的已連結 ELF、指令寬度、ABI 拒絕、直接呼叫目標與可重定位的返回位址。它們將純量結果與鎖定的 Unicorn 2.1.4 對照，並涵蓋原子舊值、保留與排序。

```sh
python3 scripts/build.py build-release --target NeverDELFIntegerTargetTests NeverDELFIntegerSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDELFInteger(Target|Semantic)Tests$' --output-on-failure --parallel 4
```

`unittests/lift/elf-integer` 中的 Python fixture 會把每個已驗證程式重新建置為 HighC、源自 LLVM 的 C，以及 `-O0` 與 `-O2` 下的 LLVM IR，再將結果與原始機器碼比較。它們需要帶 RISC-V 與 PowerPC 後端、並支援建置所產生 LLVM IR 方言的 Clang，以及 ELF LLD、pyelftools 與 Unicorn 的 Python 繫結。重新建置與目標相關的原始碼時，請使用相符的編譯器目標與 ABI；對大端序 PowerPC64，編譯所產生的 C 或 LLVM IR 時都要傳入 `-mabi=elfv2`。

```sh
python3 unittests/lift/elf-integer/roundtrip.py \
  --neverd build-release/bin/neverd --clang /path/to/clang --ld /path/to/ld.lld
```

每個 fixture 都以相同方式接受 `--neverd`、`--clang` 與 `--ld`；下列腳本各自另有需求。

| fixture | 涵蓋內容 | 額外需求 |
| --- | --- | --- |
| `ppc_products.py` | 兩種位元組序下，PowerPC 乘積與 CR0 欄位在原始程式與全部三種投影中的表現 | — |
| `wide_shifts.py` | 全部六種設定檔上，移位計數 0 到 63 的三個 compiler-rt 移位輔助函式 | `--builtins` 選擇另一個 compiler-rt 原始碼目錄 |
| `bit_operations.py` | Zbb、Zbkb 與 Zcb、帶索引的位元組反轉傳輸，以及尾端零計數 | `--qemu-dir /usr/bin`；對 PPC64 ELFv1，傳入 `--profiles powerpc64 powerpc64le --ppc64-abi elfv1` 與 GNU PowerPC64 連結器 |
| `conditional_branches.py` | `isel` 的選擇、CTR 傳輸，以及由參數提供目標時的診斷 | 對 ELFv1 描述元，使用 GNU PowerPC64 ld 並傳入 `--ppc64-abi elfv1 --profiles powerpc64 powerpc64le` |
| `counter_vmx.py` | RISC-V ILP32、ILP32D、LP64、LP64D 以及兩種 PowerPC 位元組序上的 Zicntr 計數器與 VMX 操作 | `--qemu-dir /usr/bin`；`--elfv1-ld /path/to/powerpc64-linux-gnu-ld` 可加入 ELFv1 描述元 |
| `hpm_counters.py` | QEMU 系統模擬下的 Zihpm 計數器 | `--qemu-dir /usr/bin`；`--machine-csrs` 加入機器資訊、`misa` 以及已凍結的週期計數器與已引退指令計數器的讀取；`--misa-writes` 與 `--spike /path/to/spike` 加入 `misa` 寫入 |
| `extended_scalar.py` | Zicond 與 POWER10 前綴形式，包括 PC 相對的 PLT 呼叫 | `--qemu-dir /usr/bin`；PLT 需要 `--profiles powerpc64 powerpc64le --ppc64-loaders /path/to/powerpc64/libc.so /path/to/powerpc64le/libc.so` |
| `riscv_plt.py` | 不同模組基底位址下，採用立即繫結與延遲繫結的 RISC-V PLT 呼叫與尾端呼叫 | 帶 `elf32lriscv` 與 `elf64lriscv` 模擬模式的 ELF LLD 或 GNU ld |
| `ppc64_elfv1.py`, `ppc64_elfv1_plt.py` | ELFv1 描述元、TOC 資料、函式指標、靜態鏈與 PLT | 帶 `-mabi=elfv1` 的 Clang，以及透過 `--ld` 指定的 GNU PowerPC64 連結器 |
| `ppc32_plt.py` | 兩種位元組序下的 PPC32 secure PLT 與經典 BSS-PLT | ELF LLD 以及同時支援兩種位元組序的 GNU 連結器 |
| `ppc64_elfv2.py` | ELFv2 進入點、TOC 分組與 PLT，包括 POWER10 PC 相對的情形 | 分別以 ELF LLD 與 GNU PowerPC64 連結器各執行一次 |

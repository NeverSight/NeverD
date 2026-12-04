**語言**: [English](../windows-exception-reconstruction.md) | [简体中文](../zh-CN/windows-exception-reconstruction.md) | [繁體中文](windows-exception-reconstruction.md) | [日本語](../ja/windows-exception-reconstruction.md) | [한국어](../ko/windows-exception-reconstruction.md) | [Français](../fr/windows-exception-reconstruction.md) | [Deutsch](../de/windows-exception-reconstruction.md) | [Español](../es/windows-exception-reconstruction.md) | [Italiano](../it/windows-exception-reconstruction.md) | [Русский](../ru/windows-exception-reconstruction.md) | [العربية](../ar/windows-exception-reconstruction.md)

# Windows 例外重建

[← 文件索引](README.md)

NeverD 在載入、提升、反編譯及二進位重寫的完整流程中攜帶 Windows 表格驅動例外資訊。
例外 metadata 是函式可執行契約的一部分：只有能證明產生的程式碼、runtime-function
record、語言表與防護表彼此一致時，NeverD 才允許重寫。

本文區分三種支援層級：

- **分析**：把原生表示解碼成經過檢查的正規化 record，並提供給 IR pipeline。
- **反編譯**：把可規約保護區表示為明確的 HighIR 例外節點；其他形狀保留確定性的
  原生註解，不遺失 handler 或狀態轉移。
- **原生重建**：patch 模式可要求 LLVM 發射完整替代例外契約，並安裝到最終 PE。

支援分析不代表支援原生重建。

## 支援矩陣

| 原生形式 | 提升與分析 | 高階輸出 | Patch 模式 |
|----------|------------|----------|------------|
| x64 unwind v1/v2 | 完整、經檢查的 unwind record、operation、chain、handler data 與來源 | frame/unwind 摘要，並在適用時提供結構化語言區域 | 支援完整 primary record；產生的 `.pdata` 與 `.xdata` 取代被覆蓋的 closure |
| x64 unwind v3/APX | 獨立的 v3 payload、epilog 與 operation 計數 | 明確 v3 註解 | 僅分析；拒絕修改涉及的函式 |
| ARM32/ARM64 packed unwind | 函式範圍、packed 欄位、primary/fragment 身分 | frame/unwind 摘要 | 僅當 record 完整、沒有語言 handler，且映像無可獨立定址 fragment 時支援 |
| ARM32/ARM64 unpacked unwind | 經檢查的 xdata header/code 範圍、handler 關聯與 fragment | frame/unwind 摘要 | 僅當 record 完整、沒有語言 handler，且映像無可獨立定址 fragment 時支援 |
| `__C_specific_handler` | scope 範圍、filter、finally target、handler 與 continuation target | 可規約區域變為 `__try`/`__except`/`__finally`；不完整或不可規約區域保留註解 | 對完整且可表示的 scope graph 執行原生 x64 重建 |
| `__CxxFrameHandler3` | unwind map、try map、catch、catch-object/frame offset、continuation 與 IP-to-state map | 可規約狀態區間變成明確 C++ HighIR，並帶 C 相容型別註解 | 對下文所述嚴格受限且 verifier-clean 的子集執行原生 x64 重建 |
| `__CxxFrameHandler4` | 有界變長解碼到共用 C++ graph，包括 action kind 與 object offset | 同一 HighIR graph 並保留 FH4 來源 | 僅分析；拒絕修改涉及的函式 |
| `__GSHandlerCheck_SEH/EH/EH4` | 包裝後的 personality 與經檢查的 GS cookie 來源 | 基礎語言 graph 加 wrapper 註解 | 僅分析；拒絕修改涉及的函式，不做降級 |
| x86 registration-chain EH | 經檢查的 SEH 鏈與 C++ 圖 | 保留 callback 身分的 HighIR 區域 | 對已證明的子集執行 PE32 重建；參見詳細契約 |

純量引用 `catch` 內的 `try` 可保留仍存活的外層例外物件，並恢復其私有堆疊。共享 callback 與通用物件生命週期仍不屬於原生重建子集。 [PE32 C++](../windows-exception-reconstruction.md).

畸形 record 絕不會當成一般完整 record。部分解碼 record 仍可用於檢查，但不能授權產生
原生 metadata。如果 ARM xdata header 仍可證明有界可執行 fragment 範圍，而後續
unwind body 已損壞，反組譯仍可使用該範圍；record 會標記為 malformed，且不會升級為
可 patch 函式。

## 正規化模型

`ExceptionInfo` 由 `BinaryImage` 擁有。每個 `ExceptionFunction` 包含：

- 經檢查的半開 code range；
- primary、chained 或 fragment 身分；
- 原生 unwind encoding 及精確 runtime/unwind 來源；
- 正規化 unwind operation 與 epilog；對語意未完全理解的 operation 保留 opaque
  operand bytes；
- 精確 personality 身分及 handler data；
- 可選 SEH scope、C++ state map 與 GS cookie data；
- `Complete`、`Partial` 或 `Malformed` 狀態，以及確定性 diagnostic。

loader 不透過此模型暴露原始檔案指標。原生 RVA 保留供 diagnostic 與 patch 取代；
IR consumer 只操作已驗證 VA 與 range。

全映像 index 允許 chained/fragment record 重疊，並回傳覆蓋地址的最具體函式。任何
損壞 directory、range、pointer、count、state transition、compressed integer、chain
cycle 或 decode budget 耗盡都會降低相關 parse status。

語言表限制同時按每張原生表與單一函式的完整正規化 graph 累計執行。因此，即使多個
try-map entry 重複使用同一 handler map，解析工作也不能超過總預算。共享相同
`FuncInfo` 與 personality 的 FH3 record 會當作有界函式群組解碼，使父函式的
IP-to-state map 能合法指向其 catch funclet，同時排除不相關 runtime function 地址。

窄整數參數保留已證明的 8、16 或 32 位元 ECX/EDX 寬度，實體堆疊槽仍為 32 位元。
符號與零擴充由來源指令決定；FS 發布前的載入與區域保存不得修改 ESP、EBP 或註冊欄位。

產生的 PE32 C++ 入口在完整來源證明通過後，可再次載入、提升及重建。loader 從映像
位元組核驗精確的 FS:[0] 寫入、對齊框架及 SafeSEH 指標用途。安裝器允許修改先前產生的
可執行節內經過認證的入口，但要求虛擬位址與原始檔案儲存皆唯一，且位元組與分析輸入一致。
cdecl/stdcall/thiscall/fastcall 樣本使用 Microsoft x86 CRT 驗證兩代重建、兩種 patch 模式
及強制重定位。每一代均重新進行 LowIR 與 LLVM 證明，舊憑據不能授予重寫權限。
產生的 ESI cleanup relay 在區域框架基址與保存的入口 EBP 完全符合已認證父函式時，
也支援第二次重建。快取的位元組證明必須逐次綁定派送框架，LowIR 證明物件借用與保存框架
的生命週期。真實 MSVC 按值／參考樣本驗證兩代程式碼的有序解構、參考寫回、兩種 patch
模式及強制重定位。一般物件生命週期與型別轉換仍待支援。

PE32 平凡複製物件也支援按值或參考捕獲、直接拋出與重新拋出。不可變 ThrowInfo
必須只有一個可捕獲型別，不含位址調整、複製建構或轉送回呼。每個來源位元組
都必須已初始化，私有框架指標不得逸出。O0/O1 測試涵蓋 8 與 12 位元組記錄、欄位
修改、catch 分支、兩種 CLI 模式及 Microsoft CRT 重定位。PHI 複製區塊保留回呼
歸屬；獨立安裝驗證拒絕額外呼叫、別名記憶體與變更的 CFG 目標。RTTI 不提供成員
配置，C++ 語法檢查使用樣本的真實型別宣告；輸出保留原生偏移與未知聚合型別的拋出呼叫。

例外物件可帶經獨立 LowIR 證明的解構函式：必須是能返回的葉函式，使用私有堆疊，
且 ECX 相對存取不超出物件。其程式碼與映像記憶體效果納入保留的呼叫契約。O0/O1
測試核對解構次數、順序與物件內容，涵蓋重新拋出及兩次重建。

非平凡執行期複製建構可經獨立 LowIR 證明後重建：ECX 目標物件與堆疊傳入的來源
指標分屬獨立位址域，來源唯讀，存取不越界，每條返回路徑都完整初始化目標，並以
`RET 4` 恢復呼叫堆疊。回呼不得洩漏指標、觀察 CRT 呼叫者位址或呼叫未證明的目標。
O0/O1 測試逐次核對四次複製與十二次解構，涵蓋兩代重建。未知聚合型別保留原生
拋出呼叫與初始化，不以 RTTI 猜測 `throw Type()`。一般建構呼叫圖、型別轉換、
虛擬基底複製與通用解構呼叫圖仍待支援。

## IR 契約

例外 metadata 貫穿每一種 IR 表示，不改變一般 CFG 的意義：

- LowIR 在 protected-range boundary、state transition、filter、handler、cleanup
  action 與 continuation target 處拆分 basic block。
- 例外 successor/predecessor 與一般 successor/predecessor 分開保存，因此現有
  dominator 與 structuring 演算法不會把 runtime dispatch edge 誤認為 machine branch。
- MedIR 保留正規化 function descriptor 與穩定例外 edge。
- HighIR 使用不同的 `SEHTry` 與 `CxxTry` statement。clause descriptor 保留原生
  target VA、type descriptor、adjective、catch-object/parent-frame offset、cleanup
  action kind/object offset、state 與 continuation VA。

HighIR structurer 對區間採保守策略。它只移動地址完整位於 complete protected range
中的連續 statement slice，並由內向外處理巢狀區域。交叉區域、partial graph、無地址
歧義邊界及 out-of-line funclet 保留原控制流程，並增加函式 unstructured-EH 計數。

C backend 為可規約 single-clause SEH 區域發射 MSVC SEH 語法。HighC 是 C backend，
因此 C++ catch 與 cleanup state 以確定性 C 相容註解輸出，不聲稱產生可編譯 C++。
out-of-line 原生 funclet 保留精確地址。

## LLVM 中繼資料結構描述

每個與已發射函式關聯的已解析例外函式都會取得無損 LLVM metadata，即使不能使用原生
WinEH lowering：

- function attachment：`neverd.windows.eh`；
- native-lowering marker：`neverd.windows.eh.native`；
- module table：`neverd.windows.eh.functions`；
- current schema version：`3`。

固定函式 record 攜帶 parse status、encoding、code range、原生 runtime/unwind RVA、
runtime-record kind 與 chain 來源、packed-unwind word、frame description、canonical
與 resolved personality name、handler data、精確原生 unwind bytes、正規化 operation
（含 native slot count）與 epilog、SEH scope、C++ header/map、GS data、diagnostic 與
regeneration flag。patch 驗證要求 schema version 精確相符，且 range 與載入映像完全
一致。具有例外契約的自動命名 lifted function 不能靜默省略 attachment。

原生 x64 SEH lowering 使用 LLVM WinEH 結構；只有完整 scope graph 可表示時才發射
verifier-clean `invoke`/funclet 控制流程。原生 FH3 lowering 更嚴格，要求：

- x64 COFF、unwind v1/v2、完整 metadata、有效同步 FH3 state graph；
- 不含 `noexcept`、asynchronous、separated-funclet、GS-wrapper、FH4 或未知 flag 語意；
- protected interval 巢狀或互不相交，不可交叉；
- 不含 destructor/unwind action、catch-object construction 或 parent-frame dependency；
- handler 是 lifted function 中無一般 predecessor 且無 call 的 block；
- 每個可能 unwind 的 protected operation 都以 LLVM `invoke` 表示。

任一條件不符時，lifted LLVM 仍可分析並保留無損 metadata，但 patch planning 會拒絕
取代原生語言表。PE entry point、TLS callback 與 CRT callback root 是保留邊界，
不是一般 ABI rewrite candidate。

## Patch 交易

對於受支援的重寫，NeverD 把例外重建視為單一 PE 交易：

1. 根據載入的例外 graph 與 LLVM metadata attachment 驗證每個受影響函式。
2. 編譯替代程式碼，同時保留 section identity、alignment、allocation flag、code/data
   trait 與 semantic symbol-index reference。code generation 前將本地模型化的 Windows
   personality externalize，使 emitted xdata 綁定到已證明的原始 executable handler，
   而不是重新編譯 private ABI routine。
3. 保留未受影響的 runtime-function entry，並移除每個受影響 primary function 被取代的
   完整原生 closure，包括相關 chained record。
4. relocation generated code/xdata，合併 generated/retained pdata，依 begin RVA 排序並
   拒絕重疊；證明每個 redirected language-EH entry 都由相同 personality class 的
   generated runtime-function record 覆蓋，然後安裝唯一 replacement PE exception
   directory。
5. 保留輸入 CFG instrumentation mode，解析 `.gfids` semantic reference，並將 target
   與 redirected entry 合併到原 Guard CF table。解析 `.gehcont` reference 為 generated
   executable VA，合併到原 Guard EH continuation table，並在保留 guard flag 時更新
   load-config pointer/count。未解析 CFG dispatch/check helper 會中止交易。需要不同
   code-generation contract 的 guard mode（CFW、return-flow guard、retpoline、XFG）
   僅分析並拒絕重寫。
6. 寫入磁碟前重新解析完整 byte image。

LLVM fork extension 刻意保持通用：final-image writer 保存 object section 扁平化時會
遺失的 section trait 與 semantic symbol-index reference。PE parsing、MSVC language
table decoding、policy、directory merging、load-config update 與 final validation
仍位於 NeverD。

原 Guard CF 與 Guard EH continuation entry 會保留，因為原 entry trampoline 仍是有效
indirect target。generated target 必須指向 emitted code；結果表必須嚴格依 RVA 排序。

## 最終映像驗證

除非滿足下列全部條件，否則拒絕 patched PE：

- LLVM 接受 bytes 為 COFF object，且 PE machine、class、section table、optional-header
  directory bounds、image base 與 image extent 一致；
- 每個 section 的 raw/virtual extent 在界內，且 section range 不重疊；
- exception-directory extent 由檔案承載並位於映像內；
- runtime-function entry 已排序、非空、無重疊且完全位於 executable region；
- x64 unwind RVA 對齊，header/code array 由檔案承載，version/flag 受支援，handler
  target 可執行，chained record 無環且符合 depth limit；
- 在記憶體重建最終 import、export 與 COFF symbol，使已知 SEH/FH3 personality 可從
  完整 bytes 再解析 scope/state table；
- ARM runtime entry 與 xdata 識別有效且受支援的 version/range；
- guard flag 宣告 table 時，load-config 存在 Guard CF 與 Guard EH continuation field；
- guard pointer/count/stride 同時位於 PE image 與檔案範圍內，且每個 entry 嚴格排序並
  指向 executable target。

驗證失敗會中止 patch。NeverD 不會在驗證失敗後寫出 best-effort image。

## 聚焦驗證

建置 lift suite，並執行 Windows EH model、parser、IR、codegen 與 PE integration case：

```bash
cmake --build build --target NeverDLiftTests --parallel 4
build/bin/NeverDLiftTests \
  --gtest_filter='COFFException*:*PatchCOFF_X64.ReconstructsGuardedSEHAndContinuationTable:*PatchCOFF_X64.ReconstructsNativeFH3StateGraph:*PatchCOFF_X64.RejectsInteriorExceptionDirectoryPadding:*PatchCOFF_X64.RebuildsSortedExceptionDirectoryInAppendedSection'
```

受保護 x64 fixture 使用 `/guard:cf` 與 `/guard:ehcont` cross-assemble 及 link。整合測試
載入其 SEH scope 與 guard table，檢查 structured HighC output、patch image、重新載入，
並驗證更新後 table count、排序與 executable target。

獨立連結的 x64 FH3 fixture 透過相同完整交易涵蓋受支援 C++ closure。它驗證原固定表、
HighC state annotation、personality binding 保留、重建 try/catch graph，以及 patch 後
重新載入的 IP-to-state map。

修改 parser 時也要執行現有 ARM format case，因為 ARM packed/unpacked xdata 共用
正規化模型與 final runtime-entry check。

## 擴充原生支援

新增原生重建支援時，必須在同一變更中包含：

- 完整有界 parser 與正規化模型 invariant；
- HighIR 及 LLVM metadata round-trip coverage；
- 每種新接受 graph shape 對應的 verifier-clean native IR；
- 必要的 emitted-section 與 semantic-reference retention；
- 對精確 architecture/personality/version 的 linked PE fixture；
- exception-directory、load-config 與 final-image structural validation；
- 對最接近不支援形狀的明確 rejection test。

不能只因能解碼新 record 就擴大 allow-list。接受標準是最終 linked image 中的 runtime
exception behavior 得到保留。

所選 handler 的 cleanup 可跳至同一父框架內的原 capture 或另一有效 capture，並改變純量返回值（零轉為一）。各目標與值分別保留其框架效果，恢復實際目標保存的暫存器、ESP 和展開邊界，並終止被掛起的巢狀 finally 呼叫。MedIR 將替換綁定至準確的回呼呼叫點與 capture，要求無環轉移圖中的每條路徑都有完整結果。剩餘 cleanup 全程檢查兩個緩衝區；重疊寫入、過期緩衝區、未證明的循環及框架位址逸出均被拒絕。

被掛起的 finally 內部呼叫 RaiseException 時，搜尋 filter 也可跳至原 capture 或另一有效 capture，並在其他分支返回。返回與跳轉的框架效果分別記錄；跳轉終止 filter 及所有被掛起的巢狀 finally，保留自己的目標與值。

finally 回呼與搜尋 filter 中的有限迴圈按每次執行的完整框架分別求值，涵蓋暫存器計數器、父框架單元及回呼私有堆疊。完整狀態重現、無法證明終止或預算耗盡均拒絕重建。PHI 複製區塊必須保留準確來源邊與同一回呼歸屬；安裝器檢查還原純量儲存槽的 escape 索引及所有別名，只允許私有、非原子存取。

經檢查的固定框架 SEH3/EH4 finally 可恢復 SavedESP，直接跳至已確認屬於父函式的
續接點。原生生成以私有 SjLj 上下文恢復生成程式的堆疊與 FS:[0]，保留目前邏輯暫存器
及 callback 對來源框架的寫入，並進入精確的來源 scope 邊界。安裝器獨立檢查上下文
別名、擷取、轉移與派發；來源緩衝區不能取代此上下文。執行階段退出可能略過 CRT 的
暫時展開節點：再次呼叫或執行可能引發例外的操作前，來源必須重新連接其存活的
registration，或在返回時移除它。無法證明鏈結恢復或目標不屬於已檢查父函式 CFG 時拒絕重建。

續接點也可僅由 finally 跳轉到達：其無環尾部的每條解碼路徑都必須匯入已確認的
父函式程式碼，且不能穿過 filter 或 finally 入口。此實體歸屬證明不會授予執行階段
handler 的記憶體存取權限；SavedESP 轉移與到達狀態仍須獨立驗證。沒有父函式錨點的
返回或循環不能依此規則取得父函式歸屬。


一般 finally 呼叫透過私有父框架槽明確傳遞 EAX/ECX/EDX/EBX/ESI/EDI，
並接收實體近返回時的目前值。執行階段入口維持自己的暫存器契約，不借用前一次一般
呼叫的輸入。即使沒有來源 try level 啟用某個 scope，只要它由經過證明的一般 finally
呼叫引用，重建仍會保留該 scope。

真實 MSVC x86 `/Od` 與 `/O2` 的 `nonlocal_finally_return` 已涵蓋 `/GS-` 與 `/GS`、最佳化前後的原始碼 LLVM、兩種修補模式及兩個強制基底位址。外層 SEH 觀測器檢查正常與例外回傳、堆疊哨兵及例外鏈還原。GS 路徑證明純量輔助函式無法觀察呼叫者堆疊框架後，保留原始例外碼正規化包裝器。

`/O2` 直接回傳父函式需要驗證相鄰的實體呼叫、已儲存 ESP 的還原、原始例外鏈移除及完整的父函式尾聲。LowIR 證明這些來源操作，MedIR 綁定保留下來的操作，COFF 安裝器獨立重播此契約。未使用的合成暫存器傳遞不會增加父函式的實體參數；實際使用的值仍保留相依性。經過驗證的 MSVC 非區域 `goto` 形狀使用下述完整展開契約。

經過檢查的 `_local_unwind2` 與 `_local_unwind4` 呼叫保留精確的來源操作、已驗證的匯入槽、實際父框架引數、無號展開界限及返回狀態配對。EH4 也要求證明 cookie 位址與框架內 cookie 已初始化。匯入儲存被改寫、帶條件保護的呼叫或來源身分不符，都會撤銷證明。MedIR 精確恢復兩個或三個堆疊引數，不將偶然存活的暫存器提升為引數。原生替換獨立綁定實體父框架橋接、SavedESP 還原及來源操作後，支援展開至 EH3 `-1` 或 EH4 `-2` 的完整展開。真實 MSVC `nonlocal_finally_goto` 已涵蓋 `/Od`、`/O2`、`/GS-`、`/GS`、最佳化前後的 LLVM、兩種修補模式及兩個強制基底位址。部分展開界限及仍有活動外層 scope 的恢復路徑，仍需要額外的原生契約。

**語言**：[English](../lua-recovery.md) | [简体中文](../zh-CN/lua-recovery.md) | [繁體中文](lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](../ko/lua-recovery.md) | [Français](../fr/lua-recovery.md) | [Deutsch](../de/lua-recovery.md) | [Español](../es/lua-recovery.md) | [Italiano](../it/lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← 文件索引](README.md)

# Lua 原始碼還原

直接將檔案拖進[工作台](gui.md)，即可比對原始碼與原始指令。

> 本頁是[英文指南](../lua-recovery.md)的精簡版，保留指令、版本與設定檔表格、結果狀態、安全限制和驗證指令；各版本的位元組碼結構與原始碼產生細節請見英文指南。

執行 `neverd lua`，或選擇 **命令選擇區 → 還原 Lua 原始碼…**。兩者使用同一個離線 C++ 讀取器，工作台會把要求交給分析工作處理序。標準編譯器產物請選擇 **上游 Luau**；若要求該版本的位元組碼與型別版本，請選擇 **上游 Luau 0.659**。Luau 位元組碼沒有可供辨識的簽章，僅憑檔名無法確定其運算碼編碼。

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

預設的原始碼檢視會選取進入點函式原型。JSON 報告列出從零開始的函式原型 ID、程式碼、診斷與導覽資訊。在工作台中選取函式原型與位元組碼列，即可跳到對應的原始碼行；**證據** 顯示檔案標頭、除錯中繼資料與輸入的 SHA-256。複製與匯出原始碼作用於所選函式原型，匯出報告則包含全部函式原型，匯出檔案一律建立新檔。在 CLI 按 Ctrl+C、在對話方塊按 **取消** 都會要求停止，關閉對話方塊則會釋放其工作處理序。

## 版本涵蓋範圍

| 輸入或所選設定檔 | 辨識依據 | 驗證對象 |
| --- | --- | --- |
| UTF-8 `.lua`、`.luau` | 副檔名與文字檢查 | 擷取、複製/匯出，以及 CLI 與 GUI 一致性 |
| PUC Lua 1.0、1.1、2.1、2.2 | 原始碼輸入；這些版本發行時還沒有外部的二進位編譯器 | UTF-8 擷取 |
| PUC Lua 2.4 | 簽章與磁碟版本 0x23 | 2.4，包括一個原版 32 位元產生端 |
| PUC Lua 2.5 與 3.0 | 共用的磁碟版本 0x25 | 2.5 與 3.0 |
| PUC Lua 3.1 與 3.2 | 各自獨立的磁碟版本 0x31 與 0x32 | 3.1 與 3.2.2 |
| PUC Lua 4.0 | 簽章、版本 0x40 與數值探測 | 4.0.1 |
| PUC Lua 5.0 | 簽章、版本 0x50、指令結構與數值探測 | 5.0.3 |
| PUC Lua 5.1 | 簽章、版本 0x51、ABI 標頭 | 5.1.5 |
| PUC Lua 5.2 | 簽章、版本 0x52、ABI 標頭與尾部 | 5.2.4 |
| PUC Lua 5.3 | 簽章、版本 0x53 與數值探測 | 5.3.6 |
| PUC Lua 5.4 | 簽章、版本 0x54 與數值探測 | 5.4.8 |
| PUC Lua 5.5 | 簽章、版本 0x55 與四種數值表示探測 | 5.5.0 |
| LuaJIT 1.0 與 1.1 | 明確的執行階段設定檔，共用 Lua 5.1 標頭 | 1.0.3 與 1.1.8 |
| LuaJIT 2.0 | ESC-LJ、傾印 v1 | 修訂 `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ、傾印 v2 與相容性旗標 | 修訂 `3bfb8fa4ab970b36d42d108ead04e92341c49998` 的兩種傾印框架結構 |
| 上游 Luau 0.659 | 明確的設定檔、位元組碼 6、型別版本 3 | 編譯器 `f8a1e0129dce62c8c07ed5828781438e74452671`、`-O0`，含 `-t1` 型別中繼資料 |
| 上游 Luau | 明確的設定檔、序列化版本 1 到 14，型別版本 1 到 3（存在時） | 每個序列化版本以及全部三種型別編碼的自有編譯器輸出 |
| 其他修訂、編碼或內嵌形式 | 保留已有的版本與設定檔證據；不支援的結構在邊界處停止 | 未驗證 |

- 已知產生端是 LuaJIT 1.0 時，請選擇 `luajit-1.0`：它的 Lua 5.1 alpha 標頭與後來的檔案簽章相同，但函式原型結構不同。`luajit-1.1` 設定檔用於記錄呼叫端指定的執行階段，對應穩定的 5.1 格式。自動偵測會回報序列化格式家族，並在穩定結構失敗時嘗試 alpha 的記錄順序；兩次嘗試共用同一份工作預算。
- PUC 測試樣本使用 32 位元 C `int`、binary64 數值與小端序指令字。讀取器遵循標頭中的位元組順序，以及序列化的 4/8 位元組 `size_t`；整數型 `lua_Number`、非標準的區塊格式編號與其他數值表示會得到「不支援」的結果。
- 僅憑 LuaJIT 傾印的位元組無法得知產生端的修訂版本與 GC64 設定。Luau 設定檔涵蓋上游標籤直至 0.748 的穩定序列化格式；實驗性的 class 位元組碼 100 與自訂運算碼編碼器需要各自的結構。

## 閱讀結果

- `language-recovery-v1` 記錄輸入的 SHA-256、所選設定檔、標頭證據、根函式原型與函式清單。指令位移是檔案位元組位移，PC 依序列化字計數，原始碼行號從 1 開始。原始的除錯名稱與行號，和產生的暫存器名稱、upvalue 名稱相互獨立。
- 整個檔案與每個函式都有明確的狀態：純文字得到 `extracted_source`，完整表達的函式本體得到 `reconstructed_source`。出現未解析的指令、開放結果視窗、擷取生命週期或分支時，得到 `partial_reconstruction`，並附上針對該函式原型的診斷；已完成的同層函式與位元組碼證據仍可檢視。
- 記錄格式錯誤、未知設定檔、I/O 失敗、預算耗盡與取消各有不同的結果。CLI 在還原不完整時回傳非零結束碼，仍可用 `--json` 匯出證據。
- 剖析器只讀取不可變的位元組，不會呼叫 Lua 載入器、虛擬機器或外掛。單次要求最多接受 512 KiB 輸入、8,192 個指令字與 32,768 個清單/解碼項目；文字展開與巢狀深度各有獨立限制。不會從已移除除錯資訊的資料推導原始識別字或產生端版本。

## 驗證

- `unittests/lua/fixtures` 中的自有原始碼與編譯器清單涵蓋含除錯資訊與已移除除錯資訊的產物、控制流程、可變引數、整數子型別、元方法順序與終結處理。行為驗證指令碼會編譯這些自有輸入，核對記錄的位元組雜湊，並以相符的直譯器分別執行原始與還原出的**原始碼文字**。提交的位元組碼絕不會被執行。
- 發行清單記錄編譯器、參數、輸入雜湊與獨立的指令觀測。以 `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH` 可重現其中一項。
- `unittests/lua/LuaRecoveryTests.cpp` 涵蓋損毀的運算元、缺少的輔助字、代表性區塊的每個截斷前綴，以及取消。`tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp` 比對真實的 CLI 與桌面匯出結果。

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

序列化格式的參考資料包括 [PUC Lua 發行頁](https://www.lua.org/versions.html)、[LuaJIT 傾印定義](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h)與 [Luau 0.659 位元組碼定義](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h)。

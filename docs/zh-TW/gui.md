**語言**：[English](../gui.md) | [简体中文](../zh-CN/gui.md) | [繁體中文](gui.md) | [日本語](../ja/gui.md) | [한국어](../ko/gui.md) | [Français](../fr/gui.md) | [Deutsch](../de/gui.md) | [Español](../es/gui.md) | [Italiano](../it/gui.md) | [Русский](../ru/gui.md) | [العربية](../ar/gui.md)

[← 文件索引](README.md)

# NeverD 桌面工作台

> 本頁概述[英文指南](../gui.md)；完整的快速鍵表、對話方塊行為與各種邊界情況請見英文版。

桌面工作台是以 Qt Widgets 製作的應用程式，瀏覽與耗時的分析分別由獨立的 `neverd-worker` 行程負責。它以經典互動式反組譯器的版面啟動，沿用該版面的視窗名稱、功能表與預設快速鍵，配色採用 Visual Studio Code 的 Dark+（預設）、Light+ 與高對比主題。多數圖示是 Visual Studio Code 的圖示 Codicons（CC BY 4.0，已在「關於 NeverD」中標示），依命令類別各塗上一種契合主題的純色；運算元格式為 JetBrains Mono NL 字形描邊；控制項鉻、快速開始字形和徽標為 NeverD 的。worker 透過公開的 C ABI 連結與 CLI 相同的 `libneverd` 共用程式庫，因此分析與反編譯都留在程式庫內，Qt 只負責呈現結果與協調要求。原始碼與圖形的要求使用用完即棄的唯讀 worker，長時間的反編譯不會拖慢函式清單或反組譯的要求。GUI 既不連結 LLVM，也不連結 CLI，瀏覽二進位檔不需要任何模型服務。

## 建置

Qt 為選用相依性，只有在 `NEVERD_BUILD_GUI=ON` 時才會搜尋：

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

若要快速進行桌面開發，可針對現有且版本相符的共用引擎建置：

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| 用途 | 命令列 (CLI) | GUI |
| --- | --- | --- |
| 分析二進位檔 | `neverd` | `neverd-gui` |
| 處理 Harness 專案 | `neverd-harness` | `neverd-harness-gui` |

`bin/` 提供四個簡短指令：`nd` 和 `nd-gui` 分別啟動 NeverD 的命令列和圖形介面，`ndh` 和 `ndh-gui` 則對應 Harness。Windows 使用 `.cmd` 啟動指令碼，macOS 的圖形介面使用 shell 啟動指令碼，其餘簡短指令使用相對符號連結。設定時加上 `-DNEVERD_COMMAND_ALIASES=OFF` 即可停用。

在 Windows 上，每個名稱都會加上 `.exe`。在 macOS 上，請開啟建置目錄中的 `bin/neverd-gui.app` 或 `bin/neverd-harness-gui.app`；打包後的 `NeverD.app` 與 `NeverD Harness.app` 把 worker 放在應用程式套件內，兩個 CLI 命令則位於 `bin/`。Windows 提供 ZIP，Linux 提供 tar.xz 壓縮檔，Debian 與 Ubuntu 另有選用的 `.deb`，Arch Linux 另有原生的 `.pkg.tar.zst`。在 Linux 上，請執行 `build-gui/bin/neverd-gui FILE`，或使用已安裝的桌面項目。

建置需要 C++20、CMake 3.24+、Qt 6.12+（Core、Gui、Widgets、Network、Svg、附 SQLite 驅動程式的 Sql、Concurrent 與 LinguistTools，加上 GuiPrivate 與 WidgetsPrivate 標頭），測試與 MCP 配接器另需 Python 3.10+。第一次設定時會依固定的 SHA-256 雜湊值下載 nlohmann/json 3.11.3 與 KDDockWidgets 2.4.1。桌面 CI 固定使用 Qt 6.12.0；所需的安全性修補請見[打包指南](../../tools/neverd-gui/PACKAGING.md#qt-baseline)，發佈時必須附上編譯私有標頭所用的那份 Qt 建置。在 Windows 上，請把 `NEVERD_ENGINE_LIBRARY` 設為執行階段 DLL，把 `NEVERD_ENGINE_IMPLIB` 設為對應的匯入程式庫 `.lib`。也可以不依賴 Qt 單獨建置 worker：使用 `NEVERD_BUILD_WORKER=ON`，或單獨設定 `tools/neverd-worker`。

## 開啟檔案

使用 **檔案 → 開啟** 開啟二進位檔或專案，也可以把單一檔案拖到快速開始、工作台或浮動檢視上；目錄與網頁 URL 不會被開啟，原始檔案保持原位。**檔案 → 新增執行個體** 會啟動另一個擁有獨立 worker 的工作台。已被另一個工作台開啟的檔案不會重複開啟，因為寫入鎖限定每個檔案只能由一個工作台持有。已開啟程式時，**檔案 → 開啟**、最近使用的檔案與拖入的檔案會像 IDA 預設那樣在另一個工作台中開啟，目前的工作台及其未儲存的編輯維持不動；在 **選項 → 一般** 中關閉 **在新的執行個體中開啟其他檔案** 即可取消這個行為。

將 [Lua](lua-recovery.md)、[Java](jvm-recovery.md) 或 [Python](python-recovery.md) 檔案拖到快速開始或工作台。若是 JAR 或 Python 套件，可在反組譯區上方切換成員。在左側選取函式，**位元組碼** 顯示虛擬機器的原始指令，**虛擬碼** 顯示還原的原始碼。有行號對應時，可從任一側定位到另一側。純原始碼檔直接顯示原文，不會產生位元組碼。關閉文件即可還原工作台配置。

也可以直接將 WebAssembly 二進位模組或 .NET CLI 組件拖到主視窗。左側選函式或方法，中間看原始指令，右側看還原的 C，並非 C#。無法還原的方法會保留診斷。原生 DLL 仍以原生映像開啟。

本機 UTF-8 網頁原始碼（`.js`, `.mjs`, `.cjs`, `.html`, `.htm`, `.css`, `.jsx`, `.tsx`）會在中間顯示原文，右側顯示選取的片段。離線剖析器可列出 JavaScript 頂層函式和 HTML 內嵌指令碼。若無可靠的剖析結果，仍可閱讀全文；不會執行網頁或下載指令碼。

若 `.js` 檔案不符合一般指令碼語法，讀取器會嘗試以 ES 模組解析。右側預設選取第一個可用片段，行號與原文一致。選取檔名可查看全文。

在任一程式碼窗格按 `G`，輸入左側欄位的數字。原始碼依行號跳轉，Web 片段沿用原文行號。位元組碼則要輸入目前函式內實際指令的十進位 PC。按 `Ctrl+P` 篩選函式，用方向鍵瀏覽，按 Enter 開啟。`Ctrl+F` 在函式清單中篩選名稱，在程式碼窗格中搜尋目前的文字。即使切換到同一個 JAR 或 Python 套件內的其他成員，上一個位置與下一個位置仍會還原兩個窗格的游標位置。若無法重新核對目標成員，目前的檢視與記錄都會保留。

開啟程式碼引用時，只會將目標分頁或浮動窗格帶到前景。若只有原始碼或只有指令，工作台聊天會使用有內容的窗格中的位置。

工作台聊天會標示目前的成員、函式和行號。移除標籤即可省略該選取範圍。按證據編號先預覽，再按「在工作台開啟」才定位。返回聊天時會保留草稿。

**快速開始**的檔案圖示附有格式標籤。除了專案檔以外，工作台會依檔頭判斷格式，無法辨識時顯示 `BIN`。**檔案**選單和檔案選擇器的圖示只依副檔名提示檔案類型。

選取標示為**檔案不存在**的記錄，可透過右上角的**選擇檔案…**開啟其他檔案。在任一筆記錄上按右鍵，選擇**清除歷史記錄**並確認，只會清除最近開啟的路徑與時間，不會刪除檔案。

**選項 → 一般 → 開啟檔案時自動套用內建簽章** 預設關閉。啟用後，會從解析後的簽章樹自動選擇簽章：先是執行檔旁的 `signature/`，然後是 `NEVERD_SIGNATURE_DIR`，只有以憑證簽署的 macOS 發行版才會繼續查找使用者資料目錄。載入失敗不影響開啟檔案，也仍可手動載入。

**檔案 → 載入檔案 → 載入內建簽章庫** 會立即將同一簽章樹套用到目前開啟的檔案，無需選擇目錄；函式清單的右鍵選單（在列上或列下方空白處）也提供此命令。若找不到簽章庫，工作台會先顯示儲存位置：程式或 `.app` 旁的 `signature/`，只有以憑證簽署的 macOS 發行版才寫入使用者的 Application Support。下載時顯示階段和已接收的資料量，已知總大小才顯示百分比。可取消下載、失敗後重試或讓解壓縮在背景繼續。

缺少結尾 TLS 或憑證資料的 PE 擷取檔仍可載入，並會回報無法取得的中繼資料；無法使用的進入點或匯入中繼資料會回報在 **輸出** 中，未知的進入點則在已對應的程式碼區域開啟供瀏覽，不會重建程式的 OEP。本機路徑在所有平台上都使用 UTF-8，因此中文名稱、空格與其他 Unicode 字元不必變更 Windows 系統字碼頁即可使用。功能表與清單使用隨附的 Noto 字型家族，大小取平台預設值，程式碼檢視使用隨附的 JetBrains Mono NL，按住 Ctrl 並滾動滾輪（macOS 上為 Command）可調整程式碼字型，**重設字型大小** 會還原為平台預設值。

Windows 版預設至少使用 13 個邏輯像素，介面的拉丁文字使用 Noto Sans SemiBold，程式碼使用 JetBrains Mono NL Bold。以 `neverd-gui --default-code-font` 啟動即可在本次工作階段試用內建的程式碼字型，保留先前的設定。

在程式碼檢視中按兩下函式名稱，會在同一個視窗中跟隨它。上一步與下一步一律停留在目前的程式碼視窗，並回到離開時的位置：每次跳轉在歷程記錄中增加一個停靠點，跳轉之後的點按與按鍵不會增加，工具列按鈕旁的箭頭會列出它能到達的停靠點。按兩下 goto 標籤會移到它所標記的區塊，上一步則回到 goto。

## 版面

沒有檔案時啟動只會顯示快速開始，**啟動時顯示** 決定下次啟動是否再次顯示；**檔案 → 快速開始** 隨時都能叫出它。每個最近使用的檔案都會顯示其格式（ELF、PE、Mach-O、NeverD 資料庫或一般二進位檔）、名稱、所在資料夾與上次開啟的時間。主視窗的位置、大小與最大化狀態只在啟動時還原一次，F11 全螢幕只在本次執行期間有效，**視窗 → 載入桌面配置** 還會一併還原已儲存的視窗幾何。預設桌面包含：

- 工作台自行繪製的標題列：應用程式圖示、功能表、顯示目前檔案名稱並開啟命令面板（**Ctrl+Shift+P**）的命令中心，以及視窗按鈕；
- 頂端的導覽帶：依程式庫函式、一般函式、指令、資料、未探索的位元組與外部符號為整個位址空間著色，並標出目前位置；點按或拖曳即可導覽；
- 左側的 **函式** 視窗，由 worker 分頁提供，因此一百萬個函式也只佔用可見列的成本；
- 中央的 **NeverD 檢視-A**，以 **十六進位檢視-1**、**匯入表** 與 **匯出表** 為分頁；
- 底部的 **輸出** 視窗，附有可輸入運算式與工作台命令的命令列；
- 狀態列，含分析指示器（`AU: idle`、`AU: loading`、`AU: finding functions`、`AU: indexing references` 與 `AU: analysis finished`）、搜尋方向與可用磁碟空間。

開啟檔案時，工作台不會被等待對話方塊擋住：**NeverD 檢視-A** 上方的卡片會顯示檔案名稱、引擎目前的步驟、已經過的秒數與一條細進度列，**輸出** 會記錄初始分析花了多久。每個視窗都是停駐面板：拖曳分頁即可分割、堆疊或浮動，把浮動視窗的內部標題列拖到停駐目標上即可放回。**視窗 → 儲存桌面配置** 會記住目前的排列，**重設桌面配置** 則還原為預設。

首次開啟字串或區域型別等子檢視時，新分頁會與剛才使用的反組譯檢視放在同一群組。關閉反組譯檢視後，工作台會優先使用其他現有的文件分頁群組。桌面環境允許時，跳轉、交叉參照和尋找視窗會顯示在呼叫它們的窗格上方。

若還原桌面後「字串」仍在反組譯下方，按一下工具列的「字串」或按 Shift+F12，第一次叫出時就會將它移回反組譯所在的分頁群組。即使儲存桌面時已關閉該分頁也一樣。從「視窗」選單切換不會移動分頁，仍可拖曳分欄。

在反組譯中按 F5 或 Tab 可左右對照閱讀。即使儲存桌面時虛擬碼在下方，第一次開啟虛擬碼或 IR 時仍會顯示在反組譯右側。後續的程式碼文件在右側以分頁切換。

外掛工作也會在同一群組的分頁中開啟。搜尋結果則顯示於文件下方，方便逐項對照反組譯內容。

## 檢視

[物件檢查器](object-inspector.md)會跟隨工作台目前開啟的主程式或指令碼。還原版面配置後會顯示目前的檔案，切換檔案時會更新，關閉專案後會清空。程式分析開始前即可查看檔案、成員與虛擬位址範圍。

未開啟專案時，可將獨立的物件檔或資料夾直接拖曳到分頁，也可在 **命令選擇區** 中選擇 **檢查物件檔案…** 或 **檢查成品資料夾…**。分頁內沒有選取檔案或資料夾的按鈕。

在要修改的列上按一下滑鼠右鍵，選擇 **編輯值**。也可以按兩下該列，或選取後按 F2 或 Enter。按 Enter 確認，按 Esc 取消。選擇 **另存新檔…** 即可將通過驗證的副本存成新檔，不會覆寫原始檔。

**反組譯** 是整個映像依位址排序的單一清單，採用經典格式：區段標頭、帶屬性與堆疊變數的函式標頭、`proc`/`endp`、`loc_` 標籤、資料項目、對齊與交叉參照註解，以及經典的指令寫法（`retn`、`[rbp+var_30]`）。箭頭邊欄會畫出分支，點按識別字會醒目提示它的所有出現位置，**搜尋 → 鎖定醒目提示** 最多可同時保留八個單字的醒目提示，各用不同的顏色。在指令上按 **Shift+V** 可開啟指令檢視器：它說明這條指令的作用，並對原生指令列出其位元組、有序的 LowIR 運算與對應的 MedIR 運算（見[指令導覽指南](../gui-instruction-navigation.md#inspect-one-instruction)）。**圖形檢視**（Space）把目前的函式分層排列，附有綠色與紅色的條件邊與圖形總覽。

開啟檔案時只顯示反組譯。**F5** 會為目前的函式開啟獨立的虛擬碼視窗，**Tab** 切換到最近使用的程式碼視窗；在原始碼視窗內按 F5 會重建該函式的分析。兩種檢視的游標會互相跟隨，與 Hex-Rays 相同：在任一檢視中移動，另一檢視會選取對應的列且不增加歷程記錄，程式碼視窗功能表中的 **與反組譯同步** 可關閉這個行為。切換分頁時，已開始的反編譯會在背景繼續完成，**取消擱置中的要求** 則會明確停止工作。

一般 F5 的 HighC 和 LLVM C 預設直接顯示堆疊上的區域變數，隱藏產生的儲存結構和未引用的填補空間。開啟 **堆疊配置** 即可查看原始配置。這項選擇會同步到本次工作階段的視窗，無須重新分析。複製全文和匯出時都會保留原始配置。

虛擬碼以函式原本使用的語言呈現：符號顯示是 C++、Rust 或 Go 的就用該語言，否則用 C；視窗功能表中的 **C** 會把所有函式都以 C 顯示。`neverd decompile --language=rust`、`go` 或 `source` 可在 CLI 中輸出相同的檢視。**快速** 開關會顯示快速反編譯路線產生的文字，方便快速閱讀，精確度較低，Ctrl+F5 仍會寫出完整的反編譯結果。數字預設以十六進位顯示，除非十進位才是它的自然讀法；在數字上按右鍵可選擇進位制，**H** 在十六進位與十進位之間切換。大括號區塊可以用行號旁的箭頭摺疊，也可以用 Ctrl+Shift+[ 與 Ctrl+Shift+] 摺疊與展開，複製時一律包含被隱藏的程式碼。

原生 HighC 預設略過選用的符號運算式化簡；原始碼視窗的 **最佳化** 功能表可以啟用它，**所有函式都符號化簡** 會把它設為預設。經由 LLVM 產生的 C 預設啟用控制流程還原與 O2，另有 O0、O1、O3 與自訂的最佳化階段選擇。對應的 CLI 選項是 `--llvm-opt=O2`、`--llvm-control-flow=true` 與 `--symbolic-simplify`。**LLVM IR** 檢視顯示把暫存槽提升為 SSA 的提升後 IR，它是可獨立閱讀與組譯的單一模組，`neverd export --format ir --func` 會寫出同一個模組。

預設以 ASCII、UTF-8、UTF-16LE 與 UTF-32LE 尋找字串，並在一次掃描中依常見字碼頁（windows-1252、GBK、Big5、Shift-JIS 與 EUC-KR）尋找 C 字串；**選項 → 字串常值** 用於選擇編碼、偏好的字碼頁與最小長度。**搜尋 → 字串參照**（Ctrl+Shift+F12，或命令列中的 `strref [text]`）會列出所有參照字串的指令。**十六進位檢視-1** 跟隨反組譯游標，其右鍵功能表中的 **文字編碼** 可用其他編碼讀取文字欄。

**匯入表**、**匯出表**、**名稱**、**字串**、**區段** 與 **書籤** 是附有快速篩選與可排序欄位的選擇清單，進行中的篩選可以取消並繼續。**跳至任意位置**（G）接受位址、名稱或 `main+0x10` 這類運算式，並預覽按 Enter 會到達的位置。交叉參照（X、Ctrl+X、Ctrl+J）列出來自 worker 參照索引的呼叫（`p`）、跳轉（`j`）、讀取（`r`）、寫入（`w`）與位移（`o`）參照。**檢視 → 開啟子檢視 → 型別庫**（Shift+F11）列出其型別會併入程式的系統程式庫，專案會在 `libraries.json` 中保存這項選擇。**檢視 → 開啟子檢視 → 路徑搜尋器** 用於尋找函式之間的呼叫路徑：Shift+F9 從游標所在的函式開始一條路徑，Ctrl+Shift+F9 加入下一個途經點。輸出視窗的命令列預設以十六進位計算運算式，並可執行 `g`、`x`、`n`、`c`、`d`、`f`、`graph`、`hex`、`strref`、`analyze` 與 `save`；`help` 會列出它們。

## 連結

**編輯 → 複製連結** 會複製一個 `neverd://` 連結，指向目前聚焦的檢視所顯示的位置（位址、函式或虛擬碼列、清單列或本機型別）。連結採用 IDA 的形式 `neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`，位址相對於映像基底位址，並帶有輸入檔 SHA-256 的前幾位，使 NeverD 能拒絕指向其他建置的連結。**跳轉 → 跳至連結** 會跟隨 `neverd://` 連結或 IDA 的 `ida://` 連結。`neverd-gui --list-instances` 列出執行中的工作台，`neverd-gui neverd://…`（或 `--link URL`）把連結傳給已載入該程式的工作台，`neverd-gui --register-link-handler` 則讓這類連結在任何地方點按都能這樣開啟。伺服器位於使用者的執行階段目錄中，會拒絕其他使用者的連線。

## 鍵盤

命令的預設鍵沿用 IDA 的傳統方案，再加上反編譯器的 F5、Tab 與 Ctrl+F5；**選項 → 快速鍵** 會列出每個命令及其按鍵。單鍵快速鍵只在分析檢視擁有鍵盤焦點時才會生效。

| 按鍵 | 動作 |
| --- | --- |
| G | 跳至位址、名稱或運算式 |
| Esc / Ctrl+Enter | 上一個 / 下一個位置 |
| Enter / Alt+Enter | 跟隨運算元 / 在新檢視中跟隨 |
| Space | 切換圖形檢視與文字檢視 |
| F5 / Tab | 開啟虛擬碼 / 在反組譯與最近使用的程式碼視窗之間切換 |
| X / Ctrl+X / Ctrl+J | 運算元的參照 / 該項目的參照 / 來自該項目的參照 |
| N | 重新命名游標下的名稱或該位址 |
| P | 在該位址建立函式 |
| D / A / U | 把該項目變為資料 / 字串 / 位元組 |
| T / Y | 把運算元顯示為結構位移 / 設定型別 |
| ; 或 / | 輸入或編輯目前位址的註解 |
| Alt+M / Ctrl+M | 標記位置 / 跳至已標記的位置 |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | 搜尋文字 / 位元組，並可重複搜尋 |
| Ctrl+Shift+Up / Ctrl+Shift+Down | 上一個 / 下一個函式 |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | 函式、名稱、區段、字串 |
| Ctrl+F | 清單中的快速篩選；在程式碼視窗中尋找文字 |
| Ctrl+W | 儲存專案 |
| Ctrl+Shift+P | 命令面板 |

標題列中央在尚未開啟檔案時顯示「命令面板」，開啟後顯示檔名。空間足夠時，旁邊會顯示快速鍵。在命令面板和快速鍵清單中，可用 ↑、↓ 選取結果，用 **Page Up**、**Page Down** 翻頁，不必離開搜尋欄。

`;` 與 `/` 都會開啟同一個註解編輯器。在對話方塊中，Return 會按下預設按鈕（通常是 **確定**），與 IDA 和 Windows 一致。**編輯 → 複製**（Ctrl+C）複製聚焦視窗中的選取範圍；在沒有選取範圍的反組譯或程式碼視窗中，則複製游標下的單字。**編輯 → 匯出資料**（Shift+E）把選取的項目或十六進位檢視的位元組匯出為十六進位文字、C 字串或 C 陣列。`scripts/compare_gui_with_ida.py --ida <installation>` 會對照 IDA 安裝檢查快速鍵表。

## 載入新檔案

沒有專案的二進位檔會先顯示 **載入新檔案**，與 IDA 一致。清單列出引擎能讀取該檔案的每種方式，例如 `ELF64 for x86-64 (Shared object) [elf]` 與 `Portable executable for AMD64 (PE) [pe]`，最後是 `Binary file`。NeverD 無法載入的列會呈現為灰色，原因寫在提示中，並預設選取第一個可載入的列。**Binary file** 把任意檔案當作某一種處理器的程式碼來讀取，韌體與記憶體傾印需要這樣做：NeverD 以 28 種指令集的統計模型從位元組判斷處理器，說明位元組顯示了什麼，無法確定時則把選擇權交給你。**映像基底位址**、**檔案位移**、**載入大小** 與 **進入點** 皆為十六進位，**平台**（預設為 **從程式碼識別**）決定呼叫慣例與 C 型別的大小。所選內容保存在 `load.json` 中；CLI 以 `--loader binary --processor aarch64 --load-base 0x80000`（另有 `--load-offset`、`--load-size`、`--load-entry` 與 `--platform`）傳入，`neverd identify <input>` 會列出同樣的列。**檔案 → 載入檔案 → 重新載入輸入檔案** 透過全新的 worker 再次讀取輸入，並保留已儲存的註解。

偵錯資訊會在檔案載入前詢問，只針對新開啟的輸入，專案會保存每次的回答：

- 在 CodeView 記錄中指明了 PDB 的 PE 會詢問 **載入 PDB 檔案**。選擇 **是** 會載入相符的副本，或從搜尋路徑中第一個有該檔案的符號伺服器下載（`_NT_ALT_SYMBOL_PATH` 與 `_NT_SYMBOL_PATH`，預設是 Microsoft 的公用伺服器），只傳送 PDB 的名稱與建置識別；CLI 使用 `--symbol-path` 與 `--download-symbols`。
- 帶有 DWARF 的 ELF 或 Mach-O 映像會詢問 **找到 DWARF 資訊**。對話方塊會指出存放它的檔案，尋找順序與 GDB 相同（`.dSYM`、build-ID 目錄、`.gnu_debuglink` 與拆分的 `.debug` 檔案）；CLI 以 `--no-dwarf` 拒絕它。
- 連結器 MAP 只會載入到沒有 PDB 或 DWARF 描述的映像上，載入前會詢問 **找到 MAP 檔案**；`--map`、`--no-map` 與 `--map-unchecked` 控制它。
- 帶有靜態符號表的映像會先詢問 **找到符號表**，因為任何人都可以往裡面寫入誤導性的名稱；`--no-symtab` 會略過符號表。

**檔案 → 載入檔案** 之後可以把 **PDB 檔案**、**DWARF 檔案** 或 **MAP 檔案** 載入到已開啟的映像中，**C 標頭檔**（Ctrl+F9）則用標頭中的宣告開啟本機型別編輯器。沒有 CodeView 識別的 PE，可以在通過機器類型與區段配置檢查後，確認所選的 PDB 用於分析，命令列中的 `--pdb <file> --pdb-unverified` 效果相同。

## 儲存與共用專案

二進位檔的專案是緊鄰它的一個資料夾，以它命名：`ls` 的專案保存在 `ls.neverd/` 中。重新命名、函式編輯、資料項目、運算元格式、程式碼編輯、本機型別、書籤、偵錯檔案與型別庫都會隨操作即時寫入，註解則先暫存，直到 **檔案 → 儲存**（Ctrl+W）。資料夾內每種編輯對應一個 JSON 表（`project.json`、`annotations.json`、`renames.json`、`functions.json`、`items.json`、`operands.json`、`code.json`、`types.json`、`load.json`、`bookmarks.json`、`debug.json` 與 `libraries.json`），另有自帶的 `.gitignore` 與 `.gitattributes`，以及一個 `local/` 目錄，存放每位使用者自己的復原歷程記錄、日誌、桌面配置與寫入鎖，不納入版本控制。表以排序後的鍵寫出，列依位址排序，因此差異只會顯示編輯內容。`project.json` 記錄二進位檔的名稱、大小與 SHA-256，以另一個建置開啟專案時，輸出視窗會提示。

團隊透過 git 共用該資料夾，不需要專案伺服器。在每個複本中執行一次 `neverd setup-git`：它會設定合併驅動程式 `neverd merge-project`，逐列、逐欄位合併每張表，因此不同位址上的編輯不會衝突，只有雙方以不同方式修改的同一列才會標示為衝突。工作台會監看該資料夾，並在開啟期間載入 git 或其他工具所做的變更。指令碼與 AI 代理程式可以直接編輯這些 JSON 檔案；在沒有工作台持有專案時，也可以使用 CLI（`neverd annotate`、`rename`、`function-edits`、`items`、`operands`、`bookmarks`），有工作台持有時則使用該工作台的 MCP 連線。

## 資料庫

**檔案 → 打包資料庫** 把專案及其二進位檔寫入一個 SQLite 檔案（`ls` 對應 `ls.nddb`），並先儲存暫存的註解；每次打包是一筆交易，因此資料庫不會停在寫到一半的狀態。直接開啟 `.nddb` 檔案即可在任何地方繼續專案，甚至不需要原始的二進位檔：輸入會被解包到工作目錄並核對其 SHA-256，**檔案 → 儲存** 會把編輯寫回資料庫，如果其中的專案在這段期間有變動，會先詢問。位於不可寫入資料夾（例如 `/usr/bin`）中的二進位檔同樣可以開啟，資料庫、註解檔案與寫入鎖保存在使用者資料目錄中。每個資料庫都帶有 SQLite 應用程式 ID `NDDB`，重新命名後仍可開啟，而其他應用程式的 SQLite 檔案絕不會被讀取或寫入。

## 編輯、歷程記錄與分析

註解先暫存、明確儲存，而重新命名、函式編輯與資料項目會立即提交。開啟另一個檔案、重新啟動 worker，或帶著未儲存的編輯結束時，會提供儲存、捨棄與取消。註解、重新命名、函式編輯與資料項目的命令都有與輸入雜湊綁定、有上限的復原與重做歷程記錄，預寫日誌可還原被中斷的儲存，每個可寫入的輸入由一個 worker 透過作業系統的建議性鎖定獨佔持有。

- **編輯 → 函式 → 建立函式**（P）在游標處建立函式，**刪除函式** 則不再把它視為函式；**編輯函式**（Alt+P）開啟 IDA 的對話方塊，可設定名稱、顏色與 **不返回**。這些編輯保存在 `functions.json` 中，`neverd function-edits <input>` 也會讀寫它。
- **編輯 → 重新命名**（N）依反組譯清單與虛擬碼顯示的方式為任意位址命名。名稱不能含空格，也不能是 `sub_1234` 這類自動名稱。名稱保存在 `renames.json` 中，`neverd rename <input> --addr <address> --to <name>` 會寫入它們。
- **編輯 → 程式碼**（C）從所選位元組開始，到一個基本區塊結束為止定義原生指令，**資料**（D）依序切換位元組、字、雙字與四字，**字串**（A）把該處的字串定義為一個項目，**取消定義**（U）把位元組還原為位元組顯示。這些項目保存在 `items.json` 中（`neverd items <input> --data <address> --size 4`）。
- **編輯 → 運算元類型** 可把運算元的數值顯示為十六進位（Q）、十進位（H）、二進位（B）、字元（R）、位移（O）、變號（`_`）或位元反相（`~`）。**結構位移**（T）依函式透過同一個指標所做的存取對本機型別排序，並把成員套用到所有使用它的指令。
- **編輯 → 設定型別**（Y）為函式、參數、區域變數或全域變數指定取自程式本機型別的 C 宣告，輸入時即時檢查。虛擬碼功能表還提供 **拆分變數**、**對應至變數** 與 **取消變數對應**。每次變更是一步復原，型別斷言保存在 `code.json` 中。

開啟檔案絕不會啟動整個程式的分析：反組譯清單、函式清單、參照與圖形來自載入器與逐函式的工作，閒置的 worker 會補上偵測器找到的函式，再平行建立參照索引。**選項 → 分析 → 全程式分析** 在需要時執行完整流程，並把還原出的 switch 跳轉表加入清單。開啟閒置時分析後，第一個分析 worker 還會在你第一次造訪之前預先轉譯虛擬碼，從最小的函式開始，把精簡文字保存在 `local/render-ahead`、清單事實保存在 `local/listing-facts` 中，這兩個目錄你可以隨時刪除。

## 呼叫點型別

HighC 會沿著區域副本、私有堆疊儲存與分支合流追蹤記錄指標，因此當各條路徑對型別看法一致時，成員存取會保留欄位名稱。對於 ELF 與 Mach-O 中常見的 Itanium 主虛擬函式表，具型別的接收者與經過驗證的重定位槽位可以確定所宣告的虛擬方法：呼叫處會顯示 `virtual` 註解，並新增 `vcall` 與 `vslot` 參照。這些參照描述的是靜態型別的宣告，並不證明執行階段的覆寫目標。在 **虛擬碼** 或 **LLVM C** 中，把游標放在呼叫列上，選擇 **設定呼叫型別**：輸入完整的 C 宣告，例如 `int log(const char *format, ...);`，並逐行列出實際的尾端引數型別。該原型會在兩種 C 檢視中套用於這次呼叫。此功能支援 x64 與 AArch64 上 PE、ELF 與 Mach-O 的純量與指標 C ABI；暫存器值、傳出堆疊寫入或可變引數浮點載體無法證明時，會拒絕該編輯，不會虛構引數。

## 語言、查詢與 MCP

介面預設使用英文，並內建全部 11 種專案語言；**選項 → 語言** 不必重新載入分析即可立即切換，阿拉伯文會鏡射視窗外框，而程式碼與位址仍維持由左至右。**選項 → 一般** 用於選擇佈景主題（Dark+、Light+、深色高對比、淺色高對比，或「系統」：跟隨桌面的淺色或深色模式及其高對比設定）。

**檢視 → 開啟子檢視 → 分析查詢** 執行內建的映像中繼資料、函式與字串查詢，**匯入查詢** 則從有版本的 JSON 檔案加入唯讀的查詢定義；它們不能執行指令碼（資訊清單結構描述見 [worker 通訊協定](../../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests)）。CLI 提供相同的類別，每個都帶有 `--json`：

開啟後焦點在查詢清單，可直接用方向鍵選擇。空間足夠時，清單會自動加寬以顯示指令名稱；拖曳分隔線可自行調整寬度。

| 查詢操作 | CLI 範例 |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

若要重複使用某個查詢，可把它的命令與選項儲存到文字引數檔中，例如 `functions.args`：

```text
funcs
--json
```

對任意輸入執行 `neverd @functions.args binary` 即可。**檢視 → 開啟子檢視 → MCP 連線** 只在你要求時才啟動連線：附明確引數清單的本機 stdio 程式，以及啟用 TLS 驗證、選用 bearer 憑據與自訂 CA 檔案的 Streamable HTTP。這裡的 MCP 是互通用戶端，不是模型提供者。NeverD 自己的原生 MCP 伺服器 `neverd-mcp` 使用 MCP 2025-11-25 的換行 JSON-RPC，並在自己的行程中執行引擎：

```sh
neverd-mcp --file /absolute/path/to/binary
```

若要共用已開啟的 GUI 專案，請在 MCP 連線中啟用工作階段共用，並以其憑據檔附加：

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

附加的用戶端查詢同一個 worker 與修訂，不會啟動另一個專案寫入端，並在共用結束、GUI 關閉或專案變動時結束。詳見 [MCP 說明](../../tools/neverd-mcp/README.md)。

## 打包與驗收

`cmake --install build-gui --prefix dist` 會呼叫 Qt 的部署指令碼，處理 Widgets、Svg 與 Sql 外掛程式；可散佈的套件還必須附上相符的引擎及其相依項目。macOS 可以建立 ad-hoc 簽章的開發套件：

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

這是開發用的應用程式，不是經過公證的發行版。公開發佈前，請在每個目標平台上測試原生對話方塊、輸入法、無障礙功能、混合 DPI 螢幕與平台打包，因為離屏測試無法證明這些。`--startup-benchmark` 會寫出從主程式進入點到第一次繪製反組譯清單的啟動里程碑（見[基準測試工具](../../tools/neverd-gui/benchmarks/README.md)）。相依項目與授權輸入請見[打包指南](../../tools/neverd-gui/PACKAGING.md)，實測證據與尚未滿足的發佈標準請見[驗收紀錄](gui-qualification.md)。

## 互動式位元組修補

在分析檢視或十六進位檢視中按 **J** 開啟修補，再按第二個鍵選擇動作：J（NOP）、A（組譯）、B（位元組）、F（填滿所選的指令範圍）、G（一律分支）、N（從不分支）、I（反轉）、S（略過呼叫）、K（略過並傳回值）、C（立即值）、W（重寫函式）、R（還原）、P（已修改位元組）與 E（匯出）。**編輯 → 修補** 與右鍵功能表中也有相同的動作。在反組譯與十六進位檢視中，**JJ** 立即套用 NOP，**JG**、**JN**、**JI** 與 **JS** 在引擎驗證後套用各自的單一指令變更，Ctrl+Z 與 Ctrl+Shift+Z 可復原與重做。組譯編輯會以 Intel 或 AT&T 語法即時預覽編碼，較短的編碼以 NOP 補齊；在十六進位檢視中，**F2** 編輯目前的位元組。

已修改的清單列帶有標記與底色，已修改的十六進位位元組加上底線；**Ctrl+Alt+P** 開啟 **已修改位元組** 表，輸出視窗會記錄每次提交的變更。輸入檔保持不變，覆蓋層保存在 `patches.json` 中。**以 C 重寫函式** 以 clang、NeverC 或 GCC 編譯替換程式碼，產生新的二進位檔與一份收據。**產生修補後的二進位檔案** 從不可變動的輸入重播覆蓋層，寫入新檔案，拒絕已存在的目的地，重新計算 PE 檢查碼，只有在明確要求時才移除程式碼簽章。CLI 可預覽、套用、還原與匯出位元組修補：

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python 提供 `preview_byte_patch`、`apply_byte_patch`、`revert_byte_patch`、`byte_patches`、`save_byte_patches`、`load_byte_patches`、`assemble` 與 `export_byte_patches`。

## 外部行程外掛程式

**外掛 → 外掛管理員** 匯入行程資訊清單，變更已儲存的啟用狀態，重試啟用，顯示診斷資訊並解除安裝註冊項目。命令與工作歷程記錄依外掛名稱與穩定 ID 分組，提供者執行於 GUI 之外，因此關閉工作窗格不會中斷它們的工作執行階段。見 [GUI 行程外掛程式](gui-plugins.md)、[NPH](plugin-host.md) 與[獨立 SDK 範例](process-plugin-sdk.md)。

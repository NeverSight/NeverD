**語言**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: c0788a2ab798f04f35b63c42d39ab22e4bea54ed4c559e3e02df28c57c8ee8b7 -->

[← NeverD 專案](project.md)

# NeverD 文件

專案概覽、建置與 CLI 說明見儲存庫 README。面向貢獻者的設計與測試資料統一收錄於此。

在 Linux 或 macOS 上用 `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh` 安裝或更新獨立 CLI。在 Windows PowerShell 上使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`。可用 `NEVERD_CHANNEL=stable` 或 `NEVERD_VERSION=v3389.0.1` 固定版本，然後執行 `neverd update`。從 nightly `v3389.0.1-nightly.20270101` 開始，macOS 獨立 CLI 已使用 Developer ID 簽署並經過 Apple 公證。`curl ... | sh` 安裝程式使用 `neverd-<version>-cli-macos-arm64.tar.xz`，也可以手動下載 `neverd-<version>-cli-macos-arm64.zip`。透過 `curl ... | sh` 安裝後即可直接使用；透過瀏覽器手動下載的 ZIP 也無須再執行 `xattr`，因為 macOS 會在首次執行時連線驗證公證。所有平台的 CLI 套件均不內建簽章資料庫，需要時會依需求下載。

**桌面版安裝。** 可從 [GitHub Releases](https://github.com/NeverSight/NeverD/releases) 下載桌面版套件。從 nightly `v3389.0.1-nightly.20270101` 開始，macOS 提供兩種桌面版套件：

- **已簽署並公證（建議）：** `neverd-<version>-macos-arm64.pkg` 使用 Developer ID 簽署並經過 Apple 公證，可直接安裝，不會出現 Gatekeeper 警告，也無須執行 `xattr`。此套件不包含體積較大的簽章資料庫。首次套用簽章時，桌面工作台會提示從 GitHub 下載簽章資料庫並儲存至 `~/Library/Application Support/NeverD/signature`，這需要網際網路連線。如果將 `NEVERD_SIGNATURE_DIR` 設定為包含現有簽章資料庫的目錄，NeverD 也可以從該目錄讀取。
- **未簽署：** `neverd-<version>-macos-arm64.tar.xz` 未簽署，但內建簽章資料庫，可離線使用。首次啟動前，請執行 `xattr -dr com.apple.quarantine <path>`。

Linux 和 Windows 的完整桌面版套件仍然內建簽章資料庫。

**Windows 安裝。** 請依電腦選擇 `<arch>` 為 `x64` 或 `arm64`。兩種桌面版套件都內建簽章資料庫。

- **安裝程式（建議）：** 執行 `neverd-<version>-windows-<arch>-setup.exe`。預設會要求系統管理員權限，並為所有使用者安裝到 `%ProgramFiles%\NeverD`；也可以選擇只為目前使用者安裝到 `%LOCALAPPDATA%\Programs\NeverD`。安裝程式會為 NeverD 和 NeverD Harness 建立「開始」功能表捷徑，並預設建立桌面捷徑及將命令列工具加入 PATH。內建的更新程式會使用新版安裝套件自動升級已安裝的版本。您也可以手動執行新版安裝程式，在原位置升級。若要解除安裝，請開啟 Windows 設定 → 應用程式；AppData 中的使用者資料會保留。
- **可攜式 ZIP：** 將整個 `neverd-<version>-windows-<arch>.zip` 解壓縮到空資料夾，然後執行 `bin\neverd-gui.exe` 或 `bin\neverd-harness-gui.exe`。ZIP 版不會建立捷徑。
- **PowerShell CLI：** 使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` 只安裝獨立的命令列工具，其中包括終端機工作區。

Windows 套件目前尚未簽署。第一次執行從瀏覽器下載的安裝程式時，Windows SmartScreen 可能會顯示未知的發行者警告。選擇一次 **其他資訊 → 仍要執行** 即可。之後開啟已安裝的應用程式不會再次出現此警告。使用 PowerShell 命令安裝 CLI 不會觸發 SmartScreen。

**行動平台支援（實驗性 CLI）：** `neverd mobile` 支援從 [Android](android.md) APK、DEX、smali 恢復 Java，以及從 [iOS](ios.md) IPA、`.app`、Mach-O 恢復原生 C 與受支援的 Objective-C/Swift 原始碼。JSON 報告記錄恢復結果及涵蓋範圍。先閱讀[行動平台總覽](mobile.md)，再參考平台指南的命令與限制。

英文指南直接位於 `docs/`。譯文按語言分布於 `ar/`、`de/`、`es/`、`fr/`、`it/`、`ja/`、`ko/`、`ru/`、`zh-CN/` 與 `zh-TW/` 目錄。各語言目錄包含文件索引 `README.md`、專案概覽 `project.md`、主題指南、`CONTRIBUTING.md`、`ATTRIBUTION.md` 與 `roadmap.md`。共用圖片位於 `assets/`。

| 文件 | 說明 |
|------|------|
| [專案說明（繁體中文）](project.md) | 概覽、快速開始、建置、SDK、CLI |
| [貢獻指南](CONTRIBUTING.md) | 開發環境、建置設定、工作流程、風格與 PR 要求 |
| [架構](architecture.md) | IR 路徑、元件邊界、嚴格提升、支援深度與修改位置 |
| [物件檢查器](object-inspector.md) | 透過 CLI、工作臺與 SDK 檢視磁碟欄位、實體範圍並匯出經驗證的副本 |
| [原始碼與原生物件 patch](source-patching.md) | 編譯器選擇、原生物件、位址繫結、例外、發佈交易與已驗證設定 |
| [離線模型安全掃描](model-scan.md) | GGUF、分片 Safetensors、配套範本、ONNX 結構與本機基準比對 |
| [離線 Web 分析](web-analysis.md) | C++ 製品、原始碼、繫結與映射檢查，中繼資料策略、SDK 與目前驗證範圍 |
| [JavaScript 基礎重寫](web-source-rewrite-profile.md) | 明確處理步驟、局部替換檢查、精確逆轉換與受驗證憑據約束的本機匯出 |
| [Bun 獨立程式設定](web-bun-profile.md) | 限定範圍的 x64/ARM64 ELF、單架構 Mach-O 與 PE 擷取、原始範圍及固定測試樣本的來源 |
| [ASAR 擷取設定](web-asar-profile.md) | 封裝內外擷取關聯、完整性狀態、成員使用者及原生 Unicode 相依項 |
| [Electron 證據設定](web-electron-profile.md) | 擷取的進入路徑、清單與原始碼範圍、視窗和橋接證據及 IPC 通道候選 |
| [HTML 原始碼設定](web-html-profile.md) | 有界 C++ 指令碼清單、擷取的本機參照與原始行內原始碼錨點 |
| [MIPS 分析](mips.md) | MIPS32/64 ELF 設定、延遲槽、整數 ABI、驗證與 TP-Link 韌體範例 |
| [測試](testing.md) | 測試套件、產生的 fixture、Unicorn 往返與增量命令 |
| [桌面工作台](gui.md) | 經典反組譯器版面、獨立工作行程、專案資料庫、在地化與 MCP 連線 |
| [NeverD Harness](../../tools/neverd-harness/README.md) | 專案對話、模型協定、委派分析、可攜式記憶與 GUI 聊天外掛 |
| [Harness 工具中心與 MCP 閘道](harness-tools.md) | 集中設定本機 MCP 伺服器和程序外掛，分別授權 Harness 與外部用戶端 |
| [Harness 與工作台的產品架構](harness-architecture.md) | 跨物件調查、證據定位與在目前專案中審閱變更的職責分工 |
| [分析映像區段](analysis-sections.md) | 透過 C ABI、工作處理序、CLI 與工作台加入已具體化的程式碼與資料；原生檢視及專案持久化 |
| [函式庫識別](library-recognition.md) | 以證據支持的 STL、ATL/MFC、COM 與 libc 身分、設定及可還原的 C 原始碼摺疊 |
| [桌面驗收紀錄](gui-qualification.md) | 已量測的 GUI 證據、封裝邊界與尚未完成的平台驗收 |
| [直譯器原始碼還原](interpreter-recovery.md) | 實驗性 x64 直譯器特化、HighC/LLVMC 輸出、執行前提、證據與限制; 巢狀迴圈證明候選; 明確的探索預算與版本化 C API; 精確的原生到 LLVM 證明 API |
| [Windows 例外重建](windows-exception-reconstruction.md) | SEH/C++ 展開支援矩陣、IR 契約、原生 patch 規則與 PE 驗證 |
| [CPU 執行與客體環境](emulation.md) | 後端選擇、來賓環境、原生驗證與目前限制 |
| [CPU 執行](cpu-execution.md) | 組態、能力查詢、後端可用性與型別化結果 |
| [Bitvector 證明後端](solver.md) | 選用 Z3 證明、門控合成、獨立檢查與查詢匯出 |
| [Linux 與 Android 核心映像檔和模組](../linux-kernel.md) | 解析開機映像檔、還原符號、讀取核心匯出表、連結模組，在 x86-64 與 arm64 上依預算呼叫函式 |
| [客體程序模擬](process-emulation.md) | Linux ELF 設定檔、程序啟動、服務、限制與測試 |
| [macOS/iOS 行程環境](darwin-emulation.md) | Mach-O 啟動、裝置與模擬器平台、Darwin 服務及分頁規則 |
| [macOS HVF](macos-hvf.md) | 主機同架構硬體執行、簽章權限、封裝與驗證 |
| [Windows 驅動程式模擬](driver-emulation.md) | 有界 x64 WDM/KMDF 生命週期、請求、硬體情境、SEH、PnP 子集、後端選擇及限制 |
| [記憶體安全掃描](memory-safety.md) | 堆積生命週期與拷貝越界分析：各格式身分契約、匯/源目錄、判定、預算與 JSON 模式 |
| [行程外掛 SDK](process-plugin-sdk.md) | 獨立 Python 輔助程式、通訊協定與獨立範例 |
| [Tools 層](tools-layer.md) | 精確外掛呼叫、凍結的使用方步驟與操作記錄 |
| [GUI 行程外掛](gui-plugins.md) | 管理員、功能表位置、工作結果與行程提供程式通訊協定 |
| [NPH 行程外掛宿主](plugin-host.md) | 共用擁有權、工作准入、通訊協定與行程生命週期 |
| [原生外掛](plugins.md) | 純 C 描述元 ABI、回呼與事件、建置/連結流程、探索順序及相容性規則 |
| [Java 產物還原](jvm-recovery.md) | JVM class 檔版本、JAR 版本選擇、具型別的 IR 及逐方法 Java 還原 |
| [Python 產物還原](python-recovery.md) | CPython 版本支援、PyInstaller 元件、原生程式分析與原始碼驗證 |
| [Python 外掛](python-plugins.md) | 外掛撰寫、工作階段與事件 API、隔離、測試及發佈 |
| [架構外掛](architecture-plugins.md) | 直接使用隨附的 Zenella 或註冊 Tiny8，檢視反組譯與控制流程圖，按 F5 產生虛擬碼 |
| [行動平台支援總覽](mobile.md) | Android / iOS 輸入、原始碼輸出、CLI 流程與限制 |
| [Android Java 還原](android.md) | APK（multidex）、DEX、smali 檔案／目錄 → Java。CLI 流程、執行環境、選項、JSON 報告、錯誤處理與驗證限制 |
| [iOS 原始碼還原](ios.md) | IPA、`.app`、Mach-O → 原生 C 與受支援的 Objective-C / Swift 原始碼。輸入選擇、方法與配置、CLI/export、JSON 覆蓋率報告、限制及執行驗證 |
| [EVM 反編譯](evm.md) | EVM 輸入、硬分叉、分級 IR、C/LLVM host ABI、Solidity 重建與限制 |
| [Solana SBF 反編譯](sbf.md) | SBF v0-v4、LLVM IR、C/Rust 輸出、驗證與已知限制 |
| [路線圖](roadmap.md) | 狀態：原生格式、EVM 與 Solana SBF 均已實作 |
| 本地化文件 | 使用上方語言連結開啟各語言的文件索引與專案概覽 |
| [加殼可執行檔的脫殼](unpack.md) | 透過觀察有界來賓行程還原加殼的 PE32+ 映像：入口規則、重建的映像、識別與限制 |

- [明確的執行階段模組與持續執行](runtime-modules.md)

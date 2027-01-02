**語言**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**對 AI 友善的二進位分析與反編譯引擎——基於 LLVM 的 1:1 提升**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; C + Python SDK

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#建置)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-與外掛)

[文件](README.md) · [Android](android.md) · [iOS](ios.md) · [路線圖](roadmap.md) · [貢獻指南](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## 使用規範

借助 AI 的逆向工程如今已能將用戶端防護還原得相當完整，足以公開發表可重現的破解方法，讓維護這些用戶端的一方更難防禦。為保護用戶端的資安生態，請勿使用 NeverD 公開任何用於破解、停用或破壞用戶端防護的方法、程式碼或技術文章。

在資安相關工作中，請僅將 NeverD 用於分析惡意程式或 Claude Code。請勿用它入侵系統、中斷或破壞服務、竊取資料或認證資訊，或以其他方式危害網路安全。使用者須遵守適用法律，並自行承擔濫用的後果；作者與貢獻者不承擔這些後果。

NeverD 依據 [GNU AGPL 第 3 版](../../LICENSE)發布。本聲明不改變該授權條款，包括其中的免責聲明與責任限制。

<!-- i18n-section: overview -->

## 概覽

NeverD 是一款針對原生程式與智慧合約的分析與反編譯引擎，核心為 **1:1 指令級提升**：語意全部手寫，因此每個受支援的指令在輸出中都能維持可觀察行為不變。它可載入 **PE**、**ELF**、**Mach-O**、傳統 **EVM** 位元組碼與 Solana **SBF** 程式，並產生 **LLVM IR**、**C**、適用於 SBF 的 **Rust**、適用於 EVM 的 **Solidity**；在原生目標上還能產生**重寫後的二進位檔**。原生程式碼由 [Capstone](https://www.capstone-engine.org/) 解碼；EVM 與 SBF 則使用專用的版本感知解碼器與分階段 IR。

- **失敗即報錯**：預設啟用嚴格模式，沒有提升實作的指令會拋出 `UnliftedInstruction`，絕不會被略過、猜測，也不會被悄悄替換成 `NOP`。
- **一條管線，多種輸出**：`lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → 重寫後的 PE / ELF / Mach-O（區段跳板或原地覆寫）。
- **專為 AI 與整合方設計**：CLI、整合方與 AI 代理透過純 C API 共用同一個引擎 **`libneverd`**，錯誤行為確定，並提供結構化的 C、LLVM IR 與 JSON 輸出。它們都不會直接連結 Capstone、LLVM 或內部 C++ 程式碼。
- **分析工具組**：偵錯資訊、簽章、外掛與選用的混淆轉換。
- **客體執行**：受限行程、Android 原生程式庫、[Linux 與 Android 核心函式和模組](../linux-kernel.md)與 x64 Windows 驅動程式執行於 Unicorn（x64/ARM64 軟體執行）之上；在相符的主機上也可使用 KVM（Linux）、WHP（Windows）或 HVF（macOS）。請參閱 [CPU 執行與客體環境](emulation.md)。

<!-- i18n-section: supported-targets -->

## 支援的目標

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE**（Windows） | ✓ | ✓ | ✓ | ✓ |
| **ELF**（Linux / Android） | ✓ | ✓ | ✓ | ✓ |
| **Mach-O**（macOS / iOS） | ✓ | ✓ | ✓ | ✓ |

表中每一格皆已實作，只是整合深度不同；詳見[架構涵蓋矩陣](architecture.md#support-and-test-depth)。Mach-O i386 使用單一架構（thin）的可重定位物件，因為現代 macOS 已無法連結歷史上的 i386 可執行檔。靜態函式庫（`.a` 或 `.lib`）一次載入一個物件成員，以 `--archive-member` 選擇。未加密的 PlayStation Vita 程式與函式庫（SELF 或 ELF）以 ARM32 程式碼載入，其匯入的系統函式使用公開的名稱。

其他目標各有專屬指南：

| 目標 | 範圍 | 指南 |
|------|------|------|
| **MIPS** ELF | 反組譯、CFG 還原，輸出 C 與 LLVM。通過准入檢查的函式可重新編譯為可重定位 ELF，`neverd patch --relink` 可重建固定位址可執行檔、PIE 與共享函式庫。PlayStation 2 的 R5900 檔案（EABI、n32 與 o32）可反編譯其整數核心、Emotion Engine 的乘法以及 128 位元載入與儲存。 | [MIPS](mips.md) |
| **RISC-V** ELF、UEFI PE、ESP 應用映像 | 實驗性。ELF 支援小端序 RV32（ILP32、ILP32D）與 RV64（LP64、LP64D），支援 M、A、C 擴充，以及部分 Zba、Zbb、Zbs、Zbkb、Zcb、Zicond、Zicntr、Zihpm 與 Zicsr 功能。 已連結的 RV32 與 RV64 EFI 映像使用整數 ABI，支援 M、A、C 與 Zicsr 擴充。 ESP32-C2、ESP32-C3、ESP32-C6 與 ESP32-H2 應用映像以 RV32IMC 或 RV32IMAC 在整數 ABI 下載入。 | [RISC-V 與 PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF、Wii U 模組 | 實驗性。PPC32 System V 與 PPC64 ELFv1 / ELFv2，大小端序皆支援：純量整數子集、PPC32 純量浮點、POWER10 前綴指令，以及部分 VMX。Wii U 程式與程式庫（RPX、RPL）以 PPC32 載入。 | [RISC-V 與 PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | 實驗性。SPARC32（V8、V8+）與 SPARC64（V9），大端序：整數子集，支援延遲槽、暫存器視窗、PLT 匯入以及 GCC 位置無關程式碼。 | [SPARC](../sparc.md) |
| **Xtensa** ELF、ESP 應用映像 | 實驗性。視窗 ABI 與 CALL0 ABI 下的小端序 ESP32 與 ESP8266 程式碼，以及 ESP32、ESP32-S2、ESP32-S3 應用映像：支援暫存器視窗、常值池、零額外負擔迴圈、單精度浮點、原子操作以及處理器本身的暫存器。 | [Xtensa](../xtensa.md) |
| **AVR** ELF | 實驗性。avr-gcc 與 Clang 連結的 avr2 至 avr6 核心 8 位元 AVR 微控制器執行檔：支援暫存器對的 16 位元運算、堆疊框架、旗標、跳過指令與程式記憶體。 | [AVR](../avr.md) |
| **Game Boy Advance** 卡匣 | 實驗性支援：偵測卡匣標頭、對映 ROM，並分析可達的 ARM/Thumb 程式碼。 | [卡匣分析](../game-boy-advance.md) |
| **Motorola 68000** ELF 與純二進位檔 | 實驗性整數指令提升與 C 輸出，適用於大端序目的檔、靜態執行檔與線性映射的 Mega Drive 卡匣。純二進位映像也可選用 68010 或 68020。 | [68000 分析](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | 實驗性支援本機儲存區中的靜態大端序 ELF32 映像。C 輸出涵蓋整數和浮點運算，存取裝置時需要外部輔助函式。 | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | 截至 Fusaka 的全部 150 個已指派操作碼 → LLVM `i256`、C23 `_BitInt(256)` 與 Solidity。 | [EVM](evm.md) |
| **Solana SBF** | v0–v4 ELF 程式 → LLVM、可攜式 C11 與安全的 Rust。 | [Solana SBF](sbf.md) |
| **Android / iOS** | 實驗性的 `neverd mobile`：APK、DEX 與 smali → Java；IPA、`.app` 與 Mach-O → C、Objective-C 與 Swift；JSON 報告。 | [概覽](mobile.md)、[Android](android.md)、[iOS](ios.md) |

RISC-V、PowerPC、SPARC、Xtensa 與 AVR 支援嚴格提升、CFG 還原，以及結構化 C 與 LLVM 輸出，但暫不支援原生重寫。

<!-- i18n-section: how-it-works -->

## 運作方式

```text
二進位檔 (PE / ELF / Mach-O)
  → 載入器 + DebugInfo
  → Capstone 解碼
  → LowIR     與架構無關的 NdOp · CFG
  → MedIR     型別 · ABI · 呼叫 · 記憶體 · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → 二進位檔

EVM（原始位元組碼 / hex / 編譯器產物）
  → 執行階段正規化 + 感知硬分岔的解碼
  → EVM LowIR → EVM 堆疊式 SSA MedIR → 還原後的 EVM HighIR
       ├─ lift        → 經過驗證的 LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) 或 Solidity 重建

Solana SBF ELF (v0-v4)
  → 感知版本的 legacy/strict 載入器 + 驗證器
  → SBF LowIR → 正規化後的 MedIR → 還原後的 SBF HighIR
       ├─ lift        → 經過驗證的 LLVM i64 執行階段 ABI
       └─ decompile   → 可攜式 C11 或安全的穩定版 Rust
```

| 階段 | 作用 |
|------|------|
| **LowIR** | 約 80 個 `NdOp` 操作碼 + CFG |
| **MedIR** | 型別、呼叫慣例、記憶體模型、SSA |
| **HighIR** | 結構化控制流程（`if` / `while` / `for`） |
| **LLVM** | 最佳化、輸出 C，或產生機器碼 |

<!-- i18n-section: quick-start -->

## 快速開始

```bash
# 建置（首次建置還會編譯 LLVM fork，詳見「建置」一節）
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# 提升、反編譯、patch
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM、Solana SBF、Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# 檢視
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## CLI 安裝與更新

在 Linux 或 macOS 上安裝或更新獨立 CLI：

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

在 Windows PowerShell 上安裝或更新獨立 CLI：

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Windows 的獨立 CLI 套件和完整桌面套件都將 `bin/` 放在 ZIP 根目錄。手動安裝時，請將整個 ZIP 解壓縮到 NeverD 專用的空資料夾中。更新時會替換整個資料夾。

預設通道是 nightly。可用 `NEVERD_CHANNEL=stable` 或 `NEVERD_VERSION=v3389.0.1` 固定通道或已發佈標籤。安裝後，`neverd update` 會下載適用於此安裝的 CLI 封存。

CLI 套件也包含 Harness 終端機工作區及其所需的執行階段程式庫。執行 `neverd-harness-tui` 或其簡短別名 `ndh-tui` 即可開啟。

從 nightly `v3389.0.1-nightly.20270101` 開始，macOS 獨立 CLI 已使用 Developer ID 簽署並經過 Apple 公證。`curl ... | sh` 安裝程式使用 `neverd-<version>-cli-macos-arm64.tar.xz`，也可以手動下載 `neverd-<version>-cli-macos-arm64.zip`。透過 `curl ... | sh` 安裝後即可直接使用。如果透過瀏覽器手動下載 ZIP，則無須再執行 `xattr`：macOS 會在首次執行時連線驗證公證。

所有平台的 CLI 套件均不內建簽章資料庫，需要時會依需求下載。

**使用 AI 助理：** 安裝成功後，請用 `AI skill:` 這一行顯示的路徑取代下方的預留位置：

> 請閱讀 `<path-to-SKILL.md>`，告訴我如何用 NeverD 查看二進位檔案的格式和架構。

若是手動解壓縮，請使用解壓縮目錄下的 `bin/skills/neverd-cli/SKILL.md`，並保留同一層的 `references/` 目錄。安裝指令碼不會自動註冊 Skill，也不會變更 AI 助理的設定。

在互動式終端機中，`neverd update` 成功替換可攜版後才會將相同路徑寫入標準錯誤。若由舊版 CLI 執行更新，且更新快取中仍有對應的 CLI 封存檔，首次以互動方式執行文字命令時會補充提示一次。JSON 輸出、輸入輸出重新導向、CI 和無人值守更新（`--yes` 或 `--apply`）都不會顯示提示，也不會用掉這次提醒。

<!-- i18n-section: building -->

## 建置

**環境需求：** CMake ≥ 3.20 · Ninja · 支援 C++20 的編譯器 · Git 子模組（包含 LLVM fork 與 Capstone）

首次建置時，NeverD 會一併編譯 LLVM 子模組，通常耗時 30–60 分鐘，後續建置為增量建置。`CMakePresets.json` 提供 `release`、`relwithdebinfo` 與 `debug` 三種預設組態。

| 產出 | 說明 |
|------|------|
| `build/bin/neverd` | 統一的 CLI |
| `build/bin/libneverd.*` | 引擎共享函式庫 |
| `build/bin/sdk/` | C SDK 的標準 include 根目錄；請保持 `neverd/sdk/` 階層不變，例如 `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | 附型別標註的 Python 外掛套件與範例 |
| `build/bin/signature/` | 隨附的簽章庫 |
| `build/bin/skills/neverd-cli/SKILL.md` | CLI 離線 Skill 與本機參考資料 |

執行測試：

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` 會執行全部測試；`check-neverd-semantic` 只執行以 Unicorn 為基礎的語意往返測試。[測試 NeverD](testing.md) 介紹了針對性的測試目標、CTest 標籤、測試夾具的前置需求，以及跨格式重寫矩陣。

| CMake 選項 | 預設值 | 說明 |
|------------|--------|------|
| `NEVERD_BUILD_SHARED` | `ON` | 建置 `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | 內嵌 CPython 3.10+ 的外掛支援 |
| `NEVERD_BUILD_PLUGINS` | `OFF` | 建置範例外掛 |
| `BUILD_TESTING` | `OFF` | 建置單元測試 |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | 依賴 Unicorn 的語意測試（需 `BUILD_TESTING=ON`） |

如果自行編譯的 macOS 版本因隔離屬性而被 Gatekeeper 阻止執行，請在啟動前對該版本執行 `xattr -dr com.apple.quarantine <path>`。

<!-- i18n-section: desktop-workbench -->

## 桌面工作台

選用的[桌面工作台](gui.md)沿用經典互動式反組譯器的版面與快速鍵，提供反組譯、圖形、虛擬碼、IR、十六進位與清單檢視，佈景主題採用 Visual Studio Code 風格，支援 11 種介面語言與 `.nddb` 專案資料庫。分析在獨立且不依賴 Qt 的 worker 行程中執行，因此只建置 CLI 時不會引入 Qt 相依性。[驗收紀錄](gui-qualification.md)列出了已支援的工作流程，以及發布前仍須完成的平台驗證。

![NeverD 桌面工作台（深色佈景主題）：函式清單、AArch64 反組譯、虛擬碼與輸出視窗](../assets/neverd-workbench.jpg)

**桌面版安裝。** 可從 [GitHub Releases](https://github.com/NeverSight/NeverD/releases) 下載桌面版套件。從 nightly `v3389.0.1-nightly.20270101` 開始，macOS 提供兩種桌面版套件：

- **已簽署並公證（建議）：** `neverd-<version>-macos-arm64.pkg` 使用 Developer ID 簽署並經過 Apple 公證，可直接安裝，不會出現 Gatekeeper 警告，也無須執行 `xattr`。此套件不包含體積較大的簽章資料庫。首次套用簽章時，桌面工作台會提示從 GitHub 下載簽章資料庫並儲存至 `~/Library/Application Support/NeverD/signature`，這需要網際網路連線。如果將 `NEVERD_SIGNATURE_DIR` 設定為包含現有簽章資料庫的目錄，NeverD 也可以從該目錄讀取。
- **未簽署：** `neverd-<version>-macos-arm64.tar.xz` 未簽署，但內建簽章資料庫，可離線使用。首次啟動前，請執行 `xattr -dr com.apple.quarantine <path>`。

Linux 和 Windows 的完整桌面版套件仍然內建簽章資料庫。

**Windows 安裝。** 請依電腦選擇 `<arch>` 為 `x64` 或 `arm64`。兩種桌面版套件都內建簽章資料庫。

- **安裝程式（建議）：** 執行 `neverd-<version>-windows-<arch>-setup.exe`。預設會要求系統管理員權限，並為所有使用者安裝到 `%ProgramFiles%\NeverD`；也可以選擇只為目前使用者安裝到 `%LOCALAPPDATA%\Programs\NeverD`。安裝程式會為 NeverD 和 NeverD Harness 建立「開始」功能表捷徑，並預設建立桌面捷徑及將命令列工具加入 PATH。內建的更新程式會使用新版安裝套件自動升級已安裝的版本。您也可以手動執行新版安裝程式，在原位置升級。若要解除安裝，請開啟 Windows 設定 → 應用程式；AppData 中的使用者資料會保留。
- **可攜式 ZIP：** 將整個 `neverd-<version>-windows-<arch>.zip` 解壓縮到空資料夾，然後執行 `bin\neverd-gui.exe` 或 `bin\neverd-harness-gui.exe`。ZIP 版不會建立捷徑。
- **PowerShell CLI：** 使用 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` 只安裝獨立的命令列工具，其中包括終端機工作區。

Windows 套件目前尚未簽署。第一次執行從瀏覽器下載的安裝程式時，Windows SmartScreen 可能會顯示未知的發行者警告。選擇一次 **其他資訊 → 仍要執行** 即可。之後開啟已安裝的應用程式不會再次出現此警告。使用 PowerShell 命令安裝 CLI 不會觸發 SmartScreen。

<!-- i18n-section: cli -->

## CLI

`neverd --version` 顯示 NeverD 的版本和建置時使用的 LLVM 版本。

使用[物件檢查器](object-inspector.md)，透過 `neverd objdump` 檢視磁碟欄位，或透過 `neverd objedit` 預覽修改並匯出副本。

```text
neverd <command> [options] <binary>
```

`neverd --help` 會列出所有命令，`neverd <command> --help` 則列出該命令的選項。
`neverd --check-update` 會報告目前的發行識別以及是否有較新版本。`neverd update` 會下載並驗證適用於此安裝的發行檔。

<!-- i18n-section: pipeline -->

### 管線命令

| 命令 | 輸出 | 說明 |
|------|------|------|
| `lift` | `.ll` | 提升為 LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | 以 `--language` 選擇輸出 C、EVM 的 Solidity 或 SBF 的 Rust |
| `decompile --check-all` | 計數 | 預設對每個已載入的函式產生 C；每個函式本體檢查後即丟棄 |
| `decompile --llvm` | `.c` | 經由 LLVM IR 與最佳化器 |
| `decompile --stack-layout` | `.c` | C 文字預設顯示精簡的區域變數；使用此選項可展開完整的堆疊配置，亦適用於 `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | 依[相對於函式入口處堆疊指標（SP）的位移量](../gui-stack-frame.md)為獨立區域變數命名，例如 SP − 12 處的變數名為 `local_C` |
| `decompile --devirtualize` | `.c` + 選用 JSON | 實驗性的 x64 直譯器還原；需要 `--func`；詳見[約定與範例](interpreter-recovery.md) |
| `fast-decompile` | `.c` | 供閱讀的快速虛擬碼；無法重新編譯 |
| `decompile --inline-asm` | text / JSON | 在函式簽章內列出唯讀原生指令；x86 可用 `--asm-syntax=auto|intel|att`；`--language=c` 強制 C 包裝 |
| `wasm` | `.c` / JSON | [WebAssembly 二進位模組](../wasm.md) |
| `cil` | `.c` / JSON | [受控 .NET 組件](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [外部解碼設定與有界觀察](../bytecode-profiles.md) |
| `web` | JSON | [離線分析 JavaScript、來源對應、封存檔及套件](web-analysis.md) |
| `java` | Java / JVM IR / 位元組碼 / JSON | [Class 檔與多版本 JAR](jvm-recovery.md) |
| `python` | `.py` / JSON / 原生元件 | [CPython 與 PyInstaller 產物還原](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Lua、LuaJIT 與 Luau 原始碼還原](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | 實驗性：[Android](android.md)、[iOS](ios.md) |
| `patch` | 二進位檔 | 重寫機器碼 |
| `patch-bytes` | 二進位檔 | 預覽、套用、還原或匯出就地位元組修補 |
| `ne` | 清單 / C | [16 位元 NE 模組](../ne.md) |
| `unpack` | 二進位檔 | [加殼可執行檔的脫殼](unpack.md) |

若某條指令無法提升，`decompile --func`（預設輸出 C）以及工作台的 C 和 LLVM 轉 C 頁面會保留部分檢視。檢視逐條指令顯示虛擬碼，並以行內組合語言和位址標示遭拒的位置。若無法確定指令長度，僅停止目前的路徑，不影響其他已知基本區塊。這份程式碼無法當作 C 重新編譯。`--check-all`、整個單元的輸出和原生提升仍會回報原先的拒絕原因。

```bash
# 以程式自身的語言輸出虛擬碼（C++、Rust、Go 或 C）
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# 針對單一原生函式的選用轉換（一般 HighC 不會啟用它們）
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# 函式簽章內的唯讀原生指令
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# 直譯器還原
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

原始碼補丁可透過[已驗證的原始碼／物件設定檔](source-patching.md)使用 Clang、NeverC 一般模式或 GCC。原生物件保留產生者產出的機器碼；編譯器與執行階段的相容性，以及例外傳播，皆依設定檔逐一檢查。

若 32 位元 ARM 二進位檔未提供某個函式的 ARM/Thumb 模式，請在反編譯前宣告其進入點模式。其他進入點重複該選項即可，必要時使用 `:arm`：

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

與已驗證的二進位中繼資料衝突的宣告會使載入失敗；有效的宣告只影響它自己的進入點。C API 以 `neverd_session_set_arm_function_mode()` 提供相同的載入前設定。

<!-- i18n-section: analysis -->

### 分析命令

| 命令 | 用途 |
|------|------|
| `info` / `dashboard` / `headers` | 中繼資料與概覽 |
| `funcs` | 已探索的函式 |
| `identify` | 列出 NeverD 能載入該檔案的方式，與載入對話框相同 |
| `disasm` | 以 `--func` 依名稱或位址反組譯函式；加上 `--instruction` 與十六進位位址可檢視其還原出的 LowIR |
| `objdump` / `objedit` | [物件檢查器](object-inspector.md) |
| `isa` | [以 11 種介面語言解釋機器指令](../instruction-reference.md) |
| `ir` | [以 11 種介面語言解釋 LowIR 與 MedIR 操作](../ir-reference.md) |
| `sym-explore` | 有界的原生 LowIR 路徑探索（`--func`；輸出 JSON） |
| `concolic` | 經重播驗證的 LowIR 條件分支種子 |
| `simplify` | [簡化位元向量運算式](solver.md) |
| `optimize-ir` | 以交易方式最佳化文字 LLVM IR |
| `scan --gguf` | [檢查本機模型、比較張量，並驗證另行重建的 GGUF](model-scan.md) |
| `scan` | [檢查物件生命週期、初始化、邊界與格式字串（JSON）](memory-safety-scan.md) |
| `hex` | 在指定位址輸出十六進位傾印 |
| `cfg` / `callgraph` | CFG / 呼叫圖（JSON；可選 DOT 或 SVG） |
| `paths` | 經路標尋找函式之間的呼叫路徑 |
| `calltree` | 依指定深度列出函式的呼叫端與被呼叫端 |
| `xrefs` | 交叉參照 |
| `switches` | 全程式分析得到的 switch 跳躍表 |
| `types` | 區域型別、配置與原始碼呈現 |
| `items` | 定義或列出資料項 |
| `operands` | 依指定進位顯示運算元，或列出這些格式 |
| `function-edits` | 建立、刪除或列出函式編輯 |
| `analysis-sections` | [列出、加入或移除分析映像節區](analysis-sections.md) |
| `strings` / `search` | 字串 / 位元組或文字搜尋 |
| `imports` / `exports` / `symbols` / `relocs` | 各類資料表 |
| `segments` / `sections` / `entrypoints` | 配置 |
| `diff` | 比較兩個二進位檔（`-a` / `-b`） |
| `lineage` | [在保留的二進位比對之間追蹤函式](../binary-diff-lineage.md) |
| `bench` | 基準測試工具（以 JSON 輸出耗時資料） |
| `sigmaker` / `sigmaker --verify` | 從靜態函式庫產生 `.pat` 檔 |
| `emulate` | [客體行程模擬](process-emulation.md) |
| `emulate-driver` | [Windows 驅動程式模擬](driver-emulation.md) |
| `execution` | [用 JSON 列控制一次持久工作負載](runtime-modules.md) |
| `cpu-capabilities` | [查詢 CPU 設定、能力與後端](cpu-execution.md) |
| `x87-capabilities` | [回報限定範圍的 x87 語意能力](../x87-semantics.md) |
| `translate-object` | [把有界的 x86-64 子集編譯為經稽核的 AArch64 物件](architecture-details.md) |
| `debug` | [遠端除錯](../remote-debugging.md) |
| `sigs` | 簽章模式（`--auto`） |
| `modules` | 檢查或驗證顯式執行階段模組資源 |
| `rename` / `annotate` / `bookmarks` | 工作階段標註 |
| `export` | 匯出結果 |
| `arch` | [使用 Python 處理器外掛查看反組譯、控制流程圖或虛擬碼（Tiny8 與 Zenella 範例）](architecture-plugins.md) |
| `plugins` | 列出或執行外掛 |
| `setup-git` / `merge-project` | 為 NeverD 專案設定 git 共用與三方合併 |

多數分析命令都支援 `--json`。`sigs --auto` 會選用與格式、架構及位元數相符的內建簽章集（見[簽章選擇](signature-selection.md)）。`sigs --fetch` 將簽章庫下載到程式或 `.app` 旁的 `signature/`。只有以憑證簽署的 macOS 發行版才寫入使用者的 Application Support。在終端機中，`sigs --fetch` 會顯示下載大小並要求確認。傳入 `--yes` 即可直接下載；標準輸入不是終端機時，必須指定此選項。解析後的大型程式庫會快取在使用者快取目錄下；`NEVERD_SIGNATURE_CACHE` 可指定其他目錄，設為 `off` 則停用快取。

<!-- i18n-section: sdk-and-plugins -->

## SDK 與外掛

整合方使用 `libneverd` 的**純 C API**：

| 標頭檔 | 作用 |
|--------|------|
| `NeverDCAPI.h` | 工作階段、提升、反編譯、patch、IR / CFG、標註 |
| `NeverDPlugin.h` | 動態程式庫外掛 ABI |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

對於 EVM，`neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` 可明確選擇 Solidity；舊版 `neverd_decompile_all` 仍輸出 C。請參閱 [EVM C API 範例](evm.md#c-api)。

原生共享函式庫與 Python `.py` 檔共用同一套外掛生命週期，並會自動從 `<neverd-dir>/plugins`、`~/.neverd/plugins` 與 `$NEVERD_PLUGIN_PATH` 偵測。以 `-DNEVERD_BUILD_PLUGINS=ON` 建置原生範例；[原生外掛指南](plugins.md)涵蓋描述元、回呼、建置步驟與 ABI 規則。Python 支援預設啟用，可透過 `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF` 關閉；[Python 外掛指南](python-plugins.md)涵蓋其具型別的 SDK 與套件流程。

在 [Harness 工具中心](harness-tools.md) 統一設定本機 stdio MCP 伺服器和行程外掛，分別為 Harness 和外部用戶端授權。每個用戶端只需新增一個 MCP 閘道項目。

<!-- i18n-section: contributing -->

## 參與貢獻

所有開發工作都合併至 **`dev`** 分支。[CONTRIBUTING.md](CONTRIBUTING.md) 說明環境建置、Release 與 Debug 建置的差異、程式碼風格、針對性測試，以及 pull request 的要求。[架構](architecture.md)、[架構細節](architecture-details.md)、[實作原則](../development-principles.md)、[測試](testing.md)與[測試細節](testing-details.md)指南會把常見變更對應到負責它們的程式碼與測試套件。

<!-- i18n-section: license -->

## 授權條款

NeverD 依據[僅限 GNU AGPL 第 3 版](../../LICENSE)授權。再散布受本授權條款約束的程式碼或其改作時（包括借助 AI/LLM 的重用與基於 LLVM 的程式碼轉換），請保留其著作權、授權條款與免責聲明，以及 [NOTICE](../../NOTICE) 中的專案署名與來源。[署名與引用](ATTRIBUTION.md)說明了具體要求、適用範圍與範例；為便於追溯，請引用原始碼檔案以及確切的版本或 commit。[CITATION.cff](../../CITATION.cff) 提供軟體引用中繼資料，但引用並不能取代對授權條款的遵守。

LLVM 元件保留其 Apache-2.0 WITH LLVM-exception 授權；Capstone 與其他[第三方原始碼](../../third_party/README.md)也保留各自的授權。

**語言**：[English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← 文件索引](README.md)

# 預編譯 LLVM 套件

> 本頁是[英文指南](../prebuilt-llvm.md)的精簡版，保留 CMake 選項、發行資產、驗證與快取、修訂規則和發布指令。

NeverD 預設從原始碼建置其 LLVM fork（`third_party/llvm-project`），首次設定通常需要 30–60 分鐘。預編譯套件可以略過這一步。[專案概覽](project.md)中有簡要說明。

## 使用預編譯套件

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

CMake 會依執行它的主機選擇發行資產：

| 主機 | 發行資產 |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

手動觸發的 `CI` 工作流程預設從原始碼建置 LLVM 子模組；將 `use_prebuilt_llvm` 設為 `true`，即可改為驗證已發布的套件。

## 驗證與快取

- 每個封存檔在解壓縮前都要驗證：先比對 `cmake/NeverDLLVMPrebuilt.cmake` 中固定的摘要；固定值未涵蓋的標籤，則比對其發布的 `.sha256` 檔案。驗證通過後解壓縮到 `~/.cache/neverd-llvm/<tag>/<arch>/`，或 `NEVERD_LLVM_PREBUILT_CACHE_DIR` 指定的路徑。
- 對於固定的預設版本，套件內的 `BUILDINFO.txt` 還必須寫明確切的 LLVM 子模組提交。過期或重新發布的封存檔會在解壓縮前失敗。
- 發行建置在 macOS 和 Linux 上使用 ccache，Windows clang-cl 建置則使用以 GitHub Actions 快取為後端的 sccache。編譯器快取只加速重新建置，絕不會作為發行資產發布。

## 套件修訂

- 預設版本是 `neverd-llvm-v23.0.0-r25`。它的 Git 標籤、發行目標、原始碼提交和三個封存檔摘要共同構成一個不可變、帶修訂號的原始碼固定項；每個修訂都有自己的快取目錄。
- 快取了舊版基礎標籤，或 `neverd-llvm-v23.0.0-r1` 至 `neverd-llvm-v23.0.0-r24` 其中任何一個的建置目錄，會自動遷移到 `r25`，除非它們還明確設定了 `NEVERD_LLVM_PREBUILT_SHA256`。

## 發布新修訂

如果 LLVM fork 有變動而 LLVM 仍回報 `23.0.0`，請發布下一個修訂（`neverd-llvm-v23.0.0-r26`，然後是 `-r27`），不要覆寫既有發行版，也不要自創 LLVM 版本 `23.0.1`：

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

工作流程成功後，請一併更新 `cmake/NeverDLLVMPrebuilt.cmake` 中的預設標籤、固定提交與全部三個摘要。`overwrite_existing_assets` 僅用於舊版復原，正常流程中保持關閉。

## 稽核

手動執行 `Prebuilt LLVM Audit` 工作流程來檢查某個修訂。它會執行 `scripts/audit_prebuilt_llvm_release.py`，將原始碼固定項與線上的 GitHub 發行版以及每個已發布的校驗和附屬檔案逐一比對。

**語言**：[English](../process-plugin-sdk.md) | [简体中文](../zh-CN/process-plugin-sdk.md) | [繁體中文](process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](../ko/process-plugin-sdk.md) | [Français](../fr/process-plugin-sdk.md) | [Deutsch](../de/process-plugin-sdk.md) | [Español](../es/process-plugin-sdk.md) | [Italiano](../it/process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← 文件索引](README.md)

# 外部行程外掛 SDK

> 本頁是[英文指南](../process-plugin-sdk.md)的精簡版，保留提供程式生命週期、通訊協定限制、結果與產物規則、內建範例和驗證指令。

外部提供程式是獨立執行的程式。Python 輔助程式 `pluginsdk/gui/neverd_gui_plugin.py` 需要 Python 3.8+，只依賴標準函式庫。資訊清單名稱 `neverd.gui-plugin.v1` 為相容性而保留。行程通訊協定不依賴 Qt 或內嵌 Python，因此任何語言（包括另行建置的 C++ 執行檔）都可以實作同樣的訊框格式。

## 提供程式生命週期

- 宿主不經過 shell，直接啟動資訊清單中的執行檔與引數清單。訊框由 4 位元組的大端序長度加 UTF-8 JSON 組成，JSON 巢狀最多 64 層。
- 提供程式先傳送 `hello`，宿主隨後傳送一次擷取的 `start` 呼叫。進度、記錄、查詢及其回覆都帶有確切的工作識別。之後提供程式傳送一個 `result` 並結束。這套互動由 `run(handler)` 負責。標準輸出只留給通訊協定訊框使用。
- 結束與取消會終止提供程式的整個行程樹：Windows 工作物件或 POSIX 行程群組。若 POSIX 子孫行程自建工作階段或行程群組，就不在該行程樹內；若它在提供程式結束一秒後仍占用提供程式的管線，工作即告失敗。
- `Task` 提供內容、已驗證的參數、輸出目錄、進度、記錄、已宣告的查詢、服務與事件訂閱。查詢失敗會保留結構化的狀態與錯誤碼。必要的查詢應傳播失敗；選用部分可以明確回報涵蓋範圍的限制。

## 結果與產物

結果包含文字、表格或圖形檢視以及產物描述元。產物在工作輸出目錄內解析，使用相對路徑，並綁定檔案的 SHA-256 摘要。越出根目錄或同層目錄、符號連結越界以及保留的回條路徑都會被拒絕，Python 3.8 下同樣如此。分析區段候選項仍是明確的宿主寫入操作，沿用現有 SDK 約定；提供程式自身絕不修改輸入。

## 獨立範例

- Workbench Explorer（`pluginsdk/gui/examples/workbench-explorer`）產生函式報告、指令表、CFG 檢視與可匯出的產物。它另有的開發者資訊清單示範了參數、背景進度、失敗處理與加入映像的候選項。
- Host Observer（`pluginsdk/common/examples/host-observer`）探索並呼叫宿主服務，觀察專案內容事件。
- Tool Roundtrip（`pluginsdk/common/examples/tool-roundtrip`）提供動作宣告與具決定性的呼叫端，供 Tools 使用方使用；該使用方由獨立的 Tools 層與 CLI 層提供。

每個準備指令碼都會複製完整的提供程式套件並記錄確切的 Python 執行檔，因此範例可以脫離原始碼樹執行，不需要 `PYTHONPATH` 或內嵌的 SDK 安裝。Workbench 報告查詢需要已載入的專案，由工作處理序與 GUI/CLI 轉接器提供；提供程式不連結分析引擎。

## 驗證

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK` 在 NPH 測試建置中註冊同一套測試。請用每個要驗收的受支援直譯器執行它。該套件涵蓋分片的訊框、工作識別、錯誤、服務與事件、產物限制，以及範例報告的建構，全程不載入分析引擎。

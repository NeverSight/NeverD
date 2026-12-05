**語言**：[English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← 文件索引](README.md)

# 可還原的 JavaScript 原始值重寫

> 本頁是[英文指南](../web-source-rewrite-profile.md)的精簡版；寫出器的失敗語意與更細的驗證細節留在英文指南中。

`javascript-primitive-rewrite-v1` 對一份不可變的已擷取原始碼套用一個明確選定的處理步驟。受理決定全部由 C++ 原始碼前端、繫結分析、原始值求值器與副作用分析作出；不會執行任何輸入，也不使用外部 JavaScript 執行環境或工具。

此設定驗證局部的原始值替換。它無法證明整個程式等價，不保留 `Function.prototype.toString()` 或其他對原始碼的觀察，不還原原始名稱，也不保證轉換後的檔案可以執行。已擷取的原件維持不變，結構化原始碼檢視與可讀原始碼還原是另外的操作。

## 處理步驟與前提條件

| 選定的處理步驟 | 可接受的結果 | 候選語法 |
| --- | --- | --- |
| `string_recovery` | 精確的原始值字串 | 一元、二元或不帶標籤的範本運算式 |
| `constant_folding` | 其他受支援的原始值 | 一元、二元或不帶標籤的範本運算式 |

原件必須能依明確選定的 `script`、`module` 或 `commonjs` 目標解析，並保留完整且有界的詞素清單。可能存在直接 `eval` 或 `with` 物件環境時，整個處理步驟都會被拒絕。未知值、物件強制轉型、呼叫、getter、可能的例外、副作用與包含的宣告，都不能授權替換。帶標籤的範本被排除，候選範圍內的註解會使該處替換被拒絕，其餘位元組維持原樣。

最外層的合格運算式優先選取，其子孫記為 `covered`；被拒絕的運算式仍可能包含獨立合格的子運算式，其他處理步驟的值類型記為 `not_selected`。替換結果是帶括號的封閉運算式，UTF-16 碼元依原樣跳脫；負零維持可區分，NaN 與無限大寫成不依賴全域查找的算術運算式。

完整的候選結果會被重新解析。在選定子樹之外，節點種類、嚴格模式旗標、屬性與子欄位必須與原件一致，每處替換在 SameValue 下必須求值為同一個原始值。這也能發現自動插入分號帶來的變化：`foo()\n1+2;` 不能僅因兩段文字都能解析，就變成 `foo()\n(3);`。任何不一致都會拒絕整個結果，並且在保留候選之前，精確的逆向套用必須還原出原件的 SHA-256。

上限：原件、候選與逆向結果各 1 MiB，4096 筆候選記錄，8000000 個規劃、套用與驗證步驟，每個工作階段快取兩份結果。預算耗盡時不會發布任何候選位元組，也不會發布不完整的修補清單。

## 中繼資料與本機匯出

`source_rewrite_analyze` 接受原始碼 ID 與明確指定的處理步驟。`source_rewrite_records` 每頁最多回傳 512 筆已接受、已拒絕、已涵蓋或未選定的記錄，附有識別、固定的原因、範圍、整份原始碼的雜湊與驗證限定。替換位元組與逐個修補的雜湊維持私有，憑據只是本機求值的證據，不是認證產生方的簽章。

`source_rewrite_export` 是獨立的本機 C API 操作。它需要分析階段給出的精確 `export_receipt`；該憑據綁定原始碼 ID、解析目標、處理步驟、各識別、整份原始碼的雜湊與工作階段修訂版本，並且這個操作不在 MCP 與共用的工作處理序傳輸中提供。寫出器會建立一個私有的新目錄，其中有三個固定檔案：

- `original.js`：由復原操作重建並經雜湊驗證的精確原始位元組。
- `candidate.js`：經過驗證的衍生候選。
- `receipt.json`：中繼資料、驗證限定以及逆向所需的位元組範圍。

寫入是獨占、不跟隨連結且有界的，並透過讀回校驗雜湊；失敗的交易只會刪除它自己建立的檔案。Windows 寫出器已在 Windows Server 2025 x64 上完成驗證；請參閱 [Windows 產品約定](../web-windows-product.md)。

CLI 會先印出分析中繼資料及其憑據：

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

Bun 路徑使用 NeverD 的擷取器與不可變的已解碼模組位元組；既有的 source map 指令仍作為保留位元組的證據保存，也不會為候選產生對應表。

## 相關設定

[詞法重新命名設定](../web-scope-rename-profile.md)在完整保留這兩個處理步驟及其憑據的同時加入 `scope_renaming`，[布林分支設定](../web-boolean-branches-profile.md)則選取已證明的布林運算元。陳述式轉換與更廣泛的控制流程去混淆不在這些設定的範圍內；[Epic 驗收稽核](../web-epic-acceptance.md)記錄了目前的準則涵蓋情況。

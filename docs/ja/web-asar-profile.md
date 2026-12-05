**言語**: [English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← ドキュメント索引](README.md)

# ASAR 抽出プロファイル

> このページは[英語版ガイド](../web-asar-profile.md)の要約です。正確なパスの扱いは英語版ガイドにあります。

`asar-pickle-json-v1` は、明示的に選んだ元の成果物だけを読む、オフライン・プロセス内の C++ リーダーです。形式の参照先は [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8) です。このレイアウトと互換であっても、生成元のリリース、Electron であること、発行元の真正性が確認されたことにはなりません。

## 受け入れと整合性

リーダーは、解析の前に 2 つの Pickle ヘッダー、境界、アライメント、ゼロパディング、JSON の範囲を検証します。格納済みのオフセットは `8 + headerSize` を基準とする正規の符号なし 10 進数で、ファイル範囲はオーバーフローなしで検査され、空でない格納済み範囲は重なれず、未知の構造メタデータと重複した JSON キーは拒否されます。メンバーのペイロードを読む前にすべてを検証し、失敗した場合は抽出結果を公開しません。

ディレクトリ、ファイル、リンクはそれぞれ別のレコードです。リンク先は非公開のまま保持され、たどられることはありません。入力の権限はメタデータにすぎません。メンバーのパスには `icu-77.1-nfc-casefold-portable-v1`（厳密な UTF-8、移植可能なパス要素、NFC／完全大文字小文字畳み込み／NFC の比較キー、Windows のデバイス名規則）を使います。比較キーが証拠の名前を変えることはなく、元の名前はマニフェストのデータのままで、出力パスにはなりません。

SHA-256 の整合性宣言は任意です。対応するアルゴリズムでは、ファイル全体のダイジェストと宣言された各ブロックがすべて一致する必要があり、不正な宣言があると抽出は拒否されます。`verified_bytes` はアーカイブ内の主張と一致したことを示すだけで、認証ではありません。

| メンバーの状態 | 可用性 | 整合性の状態 |
|---|---|---|
| バイト列を読める、宣言なし | `available` | `missing` |
| 対応する宣言と一致 | `available` | `verified_bytes` |
| 対応する宣言と不一致 | `integrity_mismatch` | `mismatch` |
| 未知のアルゴリズムが指定され、他は読める | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| 展開済みルートが未選択 | `unpacked_not_selected` | 宣言は未検証のまま |
| 存在しない／型の不一致／サイズの不一致 | `missing_member` / `member_type_mismatch` / `size_mismatch` | 宣言は未検証のまま |
| 論理リンク | `link_not_followed` | 使えるペイロードなし |
| ディレクトリ | `metadata_only` | 使えるペイロードなし |

利用できないメンバーは、ソース、マップ、ネイティブの各操作にバイト列を渡しません。成功したメタデータ結果には、その制約が `extraction_status:partial` として表示されます。`complete` は宣言されたメンバーだけを対象とし、整合性宣言のないファイルを含むことがあります。

## 展開済みディレクトリの対応づけと利用側

アーカイブと任意の展開済みディレクトリは、同じ不変スナップショット内の不透明な出現 ID です。バックエンドは `app.asar.unpacked` を探索せず、ホストのパスも開き直しません。取得済みのエントリは正確な相対名で選ばれ、別のディレクトリを選べば別の抽出識別になります。

格納済みメンバーは元の取得バッファの不変なスライスで、展開済みメンバーは選択された取得済みファイルを参照します。どちらも実行ファイルとして書き出されることはありません。ソース、マップ、ネイティブの呼び出しは利用可能な `member_id` を受け取り、ソースのアンカーは、格納済みメンバーならアーカイブ内のバイト範囲、展開済みメンバーなら取得済みファイル内の範囲を報告します。生の ASAR マップメンバーは、明示的に関連づけるまで `unbound` のままです。サンプルやネイティブアドオンが実行されることはありません。

## インターフェースと上限

C ABI には `neverd_web_asar_extract_json` と `neverd_web_asar_records_json` が加わり、ワーカー操作は `web_asar_extract` と `web_asar_records` です。通常の出力には、メンバー名、リンク先、ソーステキストは含まれません。

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

これらの例のインデックスは説明用です。`inspect` のページに出る 0 始まりの位置と、ASAR ページの `member_index` を使ってください。`-` は展開済みディレクトリとの対応づけがないことを表します。CLI を別々に実行する間は入力を変えないでください。`asar-native-analyze` は、既存の静的ネイティブパイプラインも追加で要求します。

| リソース | 上限 |
|---|---:|
| ヘッダー / JSON の深さ / JSON のノード数 / 1 つの文字列 | 8 MiB / 64 / 200000 / 4 KiB |
| 宣言されるメンバー数 / ディレクトリの入れ子 | 10000 / 24 |
| 1 つのパス / 非公開パスの累計（宣言と選択された展開済みインデックス） | 4 KiB / 8 MiB |
| 1 つのファイル / 宣言されたファイルバイト数の累計 | 256 MiB / 512 MiB |
| 整合性ブロックのサイズ / ファイルあたりのブロック数 | 8 MiB / 10000 |
| キャッシュされる抽出結果 / レコードページのエントリ数 | 4 / 512 |

これらの上限は、取得、ソース、マップ、ネイティブの各予算に加わるもので、それらの予算を引き上げることはありません。

`NEVERD_ENABLE_WEB_ASAR=ON` にはネイティブの ICU4C 77.1（`ICU_ROOT` で用意済みのインストールを指せます）と、実行時の Unicode 16.0 が必要です。これらがない場合、ASAR は利用不可と報告され、補助プログラムへのフォールバックはありません。[Windows 製品](../web-windows-product.md)は、検証済みの ICU ランタイムとライセンス表記を同梱します。

検証範囲とホスト／リリースの境界は[サポートマトリクス](../web-support-matrix.md)で管理されています。[デスクトップアダプターマトリクス](../web-desktop-adapter-matrix.md)には、Electron、NW.js/VSIX、Tauri/Wails、CEF/WebView の利用側へのリンクがあります。ASAR 抽出が提供するのは、検査と後続の解析のための不変なメンバーであり、アプリケーションのツリー全体をディスクに書き出すことはありません。

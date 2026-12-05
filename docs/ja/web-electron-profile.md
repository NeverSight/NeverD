**言語**: [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← ドキュメント索引](README.md)

# Electron マニフェストとソースの証拠

> このページは[英語版ガイド](../web-electron-profile.md)の要約です。パス式の規則と完全な予算表は英語版ガイドにあります。

ここで扱うのは、明示的に選んだ取得済みの成果物と解析済みのソース単位を対象とする、プロセス内の C++ 証拠の利用側です。[ASAR リーダー](web-asar-profile.md)を補うもので、Electron ディストリビューションの認証、ランタイムバージョンの推定、アプリケーションコードの実行、アプリケーション全体のグラフの確定は行いません。

## マニフェストの入口候補

`electron-40-package-entry-candidates-v1` は、元ファイルまたは利用可能な ASAR メンバーから上限付きの JSON を読みます。`main` がない、null、false、0、空文字列の場合は、文書化された `index.js` のフォールバックが選ばれ、空でない文字列は宣言として扱われ、それ以外の型の値は非対応のままです。`.mjs`、`.cjs`、`type` フィールドが与えるのはソース種別の候補であり、検証済みのランタイムモードではありません。

マニフェストのハッシュは、取得済みの出現箇所と一致していなければなりません。入口パスは、同じ取得済み名前空間でマニフェストのディレクトリ配下にある、利用可能で厳密に一致するメンバーとだけ比較されます。ASAR メンバーには抽出結果の仮想名前空間が使われ、関連づけた展開済みファイルも含まれます。拡張子、index、パッケージの探索、ホストへのフォールバック、リモート取得は行わず、親ディレクトリ要素を含むパスや、絶対パス、デバイスパス、安全でないパスが別の読み取りを許可することはありません。名前、バージョン、製品名のフィールドは有無だけが記録されます。宣言された Electron 依存はメタデータにすぎず、特定のランタイムがインストールされている証拠にはなりません。選択結果は `framework_evidence: caller_selected_profile` を報告します。

## ソースから見える境界

`electron-static-boundaries-v1` は、共有の構文、バインディング、モジュール、有限なプリミティブ値の各オーナーの上に成り立っており、`javascript-module-origin-candidates-v2` は、ESM の import とリテラルの require 候補から、書き換えられていない初期化子、分割代入、静的なメンバーアクセスをたどる構文上の出所を提供します。別名があっても、初期化、到達可能性、オブジェクトの内容、getter の挙動、ランタイムの関数値が確定することはありません。シャドーされた require、再代入された束縛、直接 eval の可能性、別名の循環、計算されたメンバー、手続き間の伝播は、出所を作り出さず、ソース上の名前だけでは Electron API とは判断できません。

この利用側は、`electron`、`electron/main`、`electron/renderer` を明示するモジュール構文（名前を変えた import や require の分割代入を含む）に一致し、次の 4 つの固定カテゴリを扱います。

- `BrowserWindow` の生成、一意に宣言された preload オプション、生成済みウィンドウでの `loadFile` / `loadURL` 呼び出し。
- 生成済みウィンドウでの `webContents.send` / `postMessage` の候補。
- `ipcMain` の handle/listen/削除と、`ipcRenderer` の invoke/send/listen/削除の候補。
- `contextBridge.exposeInMainWorld` と `exposeInIsolatedWorld` の候補。

各境界には、元のノードと範囲、モジュールリクエストのインデックス、解析 ID、生成・値・API のノードが保持されるため、モジュールページ、ナビゲーション、ソース保存のアンカー、レビュー済みのソースビューと結び付けられます。チャネル、URL、パス、公開された API キーは通常の出力に含まれず、動的な値は動的であることが明示されます。すべての要約は `analysis_status: partial` と `runtime_targets_verified: false` を報告します。境界数が 0 でも、このプロファイルで一致がなかったという意味であって IPC がないという意味ではなく、権限、セキュリティの既定値、悪用可能性、実行時のメッセージフローについての判断は行いません。

## インターフェースと予算

C API には `neverd_web_electron_manifest_analyze_json`、`neverd_web_electron_source_analyze_json`、`neverd_web_electron_source_records_json` が加わり、ワーカー操作は `neverd_` と `_json` を除いた同じ名前です。未知のフィールドは拒否され、結果には正確な Web リビジョンと共有の `metadata-only-v1` ポリシーが使われます。JavaScript パーサーがなくてもマニフェスト解析は利用でき、ソース操作は `capability_unavailable` を返します。

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

インデックスは説明用です。実際の取得済み成果物、メンバー、Bun モジュールの位置を選んでください。`-` は ASAR の展開済みリソースを関連づけないことを表します。一時的な JavaScript ファイルの作成、外部実行ファイルの実行、対象の起動は行われません。予算（たとえば、マニフェスト 1 MiB、解析ステップ 2000000、境界レコード 10000、1 ページ 1～512 件）は 1 回の解析ごとの上限であり、プロセス全体のメモリや時間を保証するものではありません。

## ソースの明示的な選択とチャネルの関連づけ

`electron-scoped-channel-candidates-v1` は、解析済みのマニフェストと、明示的に選んだ 1～16 組のソース／証拠を受け取ります。各ソースは、同じ出現箇所の名前空間でマニフェストのディレクトリ配下にある、取得済みの厳密なメンバーでなければなりません。展開済みファイルとその ASAR 内の出現箇所は、バイト列が同じでも別の識別のままで、アナライザーがソースを探索したりインポートしたりすることはありません。非公開の定数チャネルは UTF-16 の厳密な一致で比較され、その識別は選択範囲全体と最初の出現順序から決まります。

結果は IPC の候補をグループ化し、互換性のあるペア（renderer invoke と main handle、renderer send と main listen、webContents send と renderer listen）を数えますが、すべてのペアを作ることはありません。動的な引数、存在しない引数、文字列でない引数は未解決のエンドポイントのままで、ContextBridge のキーは IPC チャネル名ではありません。オプションは `{"schema_version":1,"source_ids":[...]}` とマニフェストの成果物 ID で、`neverd_web_electron_ipc_analyze_json` と `neverd_web_electron_ipc_records_json`、またはワーカーの `web_electron_ipc_analyze` / `web_electron_ipc_records` に渡します。

結果はすべて部分的なままです。`scope_evidence` は `caller_selected_manifest_and_sources`、`selection_complete` は false、`runtime_routing_verified` / `process_roles_verified` も false です。文字列が等しくても、その呼び出しが実行されること、API が改変されていないこと、両端が互換性のあるプロセスにあること、有効なハンドラーにメッセージが届くことは証明されません。

## 取得済みの preload とレンダラーの入口候補

`electron-captured-entry-candidates-v1` は、同じ受け入れオーナーを再利用します。キャッシュ済みのマニフェストとソースの証拠は必要ですが、IPC 解析は不要で、取得済み名前空間内の利用可能で厳密に一致するメンバーとだけ比較します。ベース名の検索、拡張子のフォールバック、ファイルシステムの参照、HTML の自動解析、インポートの閉包は行いません。

`javascript-captured-portable-path-candidates-v1` は、非公開のパス式を扱います。起点は、書き換えられていない CommonJS の `__dirname`/`__filename`、`app.getAppPath()`、`import.meta.url` です。単純な別名、文字列連結、テンプレート、ネイティブの `path`/`node:path` の join、resolve、normalize、dirname の呼び出し、`url`/`node:url` の fileURLToPath と URL コンストラクターは、仮想的な取得済みルート名前空間で有限の規則に従います。外部の絶対リテラル、不明な作業ディレクトリ、ルートからの逸脱、安全でないパス要素、動的な参照、直接 eval、手続き間の結果は拒否され、クエリ、フラグメント、絶対 URL の参照はこのプロファイルの対象外です。

エントリは境界、パスの起点、操作へのリンクを持ち、固定の拒否理由または厳密なメンバーの状態を伴いますが、パスや URL が出力に現れることはありません。操作は `neverd_web_electron_entries_analyze_json`、`neverd_web_electron_entry_records_json`、`web_electron_entries_analyze`、`web_electron_entry_records` です。要約は部分的なままで、`runtime_entries_verified`、`runtime_path_bases_verified`、`selection_complete` は false、`html_analysis: not_analyzed` です。

## 境界と関連アダプター

別の [HTML プロファイル](web-html-profile.md)が、明示的に選んだ HTML とスクリプトの候補を検査し、入口の関連づけでは HTML やインポートの完全な閉包は作りません。実行時のチャネルルーティング、一般的なラッパーとデータフロー、ディストリビューションの認証、ランタイムバージョンの検証は、検証範囲外のままです。NW.js/VSIX、Tauri/Wails、CEF/WebView には、それぞれ独自の[デスクトップアダプタープロファイル](../web-desktop-adapter-matrix.md)があります。実行による検証は[台帳](../web-analysis-implementation.md)に、課題全体の受け入れは[受け入れ監査](../web-epic-acceptance.md)に記録されています。

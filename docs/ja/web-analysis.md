**言語**: [English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← ドキュメント索引](README.md)

# オフライン Web 解析

> このページは[英語版ガイド](../web-analysis.md)の要約です。完全なコマンド一覧、呼び出し手順、プロファイルごとの規則、上限の表は英語版ガイドにあります。

`neverd web` コマンドと独立した C API は、受け入れ済みのファイルを実行せずに検査します。不変の成果物の一覧化、JavaScript の構文とレキシカルバインディングの照会、上限付きのプリミティブ値、保守的な副作用メタデータ、書き換えのレシート、モジュールの証拠、バンドルの分割、レビュー済みのソースビュー、ソースマップのデコードを提供します。[Bun](web-bun-profile.md)、[ASAR](web-asar-profile.md)、[HTML](web-html-profile.md) の各プロファイルは、ソース、アセット、マップ、キャッシュを同じ解析 API に渡します。JavaScript、パッケージ、デスクトップ、プロトコルにわたる幅広い作業は進行中です。[実装台帳](../web-analysis-implementation.md)と[サポートマトリクス](../web-support-matrix.md)を参照してください。

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

英語版ガイドには、パッケージ、アーカイブ、デスクトップ、Bun、ASAR、HTML、ネイティブ向けを含むすべてのコマンド形式が載っています。成功したコマンドは改行区切りの JSON を出力し、構文が拒否されたソースに対するコマンドは診断サマリーを出力して 0 以外の終了ステータスを返します。通常の出力には ID、ハッシュ、サイズ、構文の種類、位置が含まれ、パス、識別子、リテラル値、マップの URL、埋め込まれたソーステキストは `metadata-only-v1` のもとで省かれます。明示的な `view` コマンドが出力するのは構造的な表示用の射影で、名前、値、コメントの代わりにラベルが入り、実行可能な変換後の JavaScript が出力されることはありません。別コマンドの `bun-export` は、生のソースと名前を新しいローカルディレクトリに明示的に開示します（[ローカル Bun エクスポート](web-bun-profile.md)を参照）。

`rewrite` と `bun-rewrite` は、明示的に選んだ 1 つのプリミティブ書き換えまたはレキシカルなリネームのパスを解析し、メタデータだけを出力します。`rewrite-export` と `bun-rewrite-export` には、その正確なプレビューのレシートと新しいローカルディレクトリが必要で、生の候補がワーカーや MCP 経由で公開されることはありません。局所的な置換の検査では、プログラム全体やソースリフレクションの同等性は示されません。[プリミティブ書き換えプロファイル](web-source-rewrite-profile.md)、[レキシカルリネームプロファイル](../web-scope-rename-profile.md)、[ブール分岐プロファイル](../web-boolean-branches-profile.md)を参照してください。

解析とアダプターのコードはすべて C++ で、JavaScript の構文解析には固定版の Hermes パーサー/AST のサブセットが組み込まれています。JavaScript VM、対象の評価、パッケージのインストール、プラグインの読み込み、サブプロセスの解析器、ネットワークやファイルの自動解決はありません。入力のバイト列はデータであり、`eval`、`require`、インポート、ソースマップの参照、実行可能な設定ファイルも含まれます。

そのほかのプロファイルにはそれぞれ独自の上限があり、[ストリーム](../web-stream-profile.md)、[インターフェース](../web-interface-profile.md)、[パッケージ](../web-package-profile.md)、[アドバイザリ](../web-package-advisory-profile.md)、[評価とレビュー](../web-package-assessment-profile.md)、[証明のメタデータ](../web-package-attestation-profile.md)、[アーカイブと完全性](../web-package-archive-profile.md)、[ZIP32](../web-zip-profile.md)、[デスクトップマニフェスト](../web-desktop-manifest-profile.md)、[インストールトレース](../web-package-install-profile.md)、[動作の比較](../web-package-behavior-diff-profile.md)、[クライアント構文の機能](../web-client-feature-profile.md)、[設定ファイル](../web-configuration-file-profile.md)、[Web MCP アダプター](../web-mcp-profile.md)を扱います。いずれもパッケージのインストールや、アプリケーション、拡張機能、ランタイム、ネイティブヘルパーの起動は行わず、無害性、公開元、安全性についての判定も出しません。

## SDK のライフサイクル

[`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h) を明示的にインクルードしてください。不透明な `neverd_web_session_t` はネイティブのバイナリセッションとは独立しており、返された文字列は `neverd_free_string()` で解放します。この領域の Python バインディングは提供を主張していません。C++ ワーカーは同じ操作を `web_` 接頭辞付きで公開し、Web とネイティブのプロジェクト状態を分けて保持します（[ワーカープロトコル](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)を参照）。

1. セッションを作成し、`neverd_web_capabilities_json()` を確認します。
2. 明示的に選んだファイルまたはディレクトリをプレビューします。空でないオプションには `schema_version: 1` が必要です。
3. プレビューのトークンをコミットします。リーダーは入力を取得し直し、公開の前にスナップショットの ID を比較します。
4. 10 進数文字列そのままのリビジョンで成果物ページを照会し、成果物 ID と明示的なソース種別を `source_analyze` に、マップの成果物 ID を `source_map_analyze` に渡します。
5. 解析済みのソースに対して `source_bindings_analyze`、`source_semantics_analyze`、`source_modules_analyze`、`source_bundles_analyze` のいずれかを実行し、そのレコードを 1〜512 件のページで取得します。
6. ソースを表示するには、ポリシーをプレビューし、その範囲メタデータを確認し、トークンをコミットして、上限付きのテキストチャンクを読み取ります。
7. 所有しているレスポンスをすべて解放し、未完了の呼び出しが終わってからセッションを破棄します。

セッションの呼び出しは同期的で直列化されており、能動的なキャンセル操作はありません。パーサーのアロケーションフックはアリーナを制限し、協調的な期限を確認しますが、プロセス全体の RSS の上限はありません。キャッシュはすべて公開済みのリビジョンの範囲に限られ、インポートの成功時に消去されます。

## レビュー済みのソースビュー

`javascript-source-view-v1` は、既定では固定の構文と ASCII の空白だけを残し、識別子、リテラル、コメント、ハッシュバンを置き換えます。`binding_N` のラベルは表示用の別名であり、意味を保つリネームではありません。構造、個数、位置、ハッシュは見えたままなので、匿名性の保証にはなりません。`source_view_preview`、`source_view_records`、`source_view_commit`、`source_view_chunk` の各操作はワーカーの操作でもあり、プレビューはメタデータとトークンだけを返し、コミットの試行はそのたびに保留中の候補を消費し、正しいトークンだけがそれを公開します。

元のリージョンをローカルで開示するには、`locally_reviewed: true` と `reviewed_ranges`（完全なレキシカルまたはレイアウトのリージョンから成る、重ならない最大 64 個の範囲）を含む schema-1 のポリシーを渡します。プレビューでは何も開示されず、その後のコミットが必要です。SDK はローカルでのレビューを**呼び出し側の表明**として扱い、人による承認や、そのテキストをモデルやネットワークサービスに送る権限の証明とは見なしません。返されるテキストには `untrusted_target_source` が付き、不活性なデータのままでなければならず、CLI は既定の構造的なポリシーしか使いません。

## ソースナビゲーションとストレージアンカー

`source_navigation_analyze` は上限付きの `javascript-source-navigation-v1` インデックスを構築し、`source_navigation_records` は `functions`、`calls`、`references`、`features`、`desktop_bridges`、`config_merges`、`config_files` をページ単位で返します。各行は AST の ID と元の UTF-8 バイト範囲を保持します。包含関係が表すのはソースの構文であり、実行時の有効化ではなく、レコードには `runtime_target: not_proven` と `runtime_call_graph: not_analyzed` が明示されます。

`source_anchor` が返すのはメタデータだけで、0 始まりの行と UTF-16 の列、元のストレージ、コミット済みビューへの任意の射影が含まれます。端点は UTF-8 のスカラー値と CRLF の境界上になければならず、ソースマップとの関連づけや生成元の真正性が推定されることもありません。

| ストレージのマッピング | 意味 |
|---|---|
| `byte_identity` | 受け入れ済みの元のソース、利用可能な ASAR メンバー、UTF-8 として検証された Bun クライアントメンバーにある正確なバイト列 |
| `unicode_boundary_conversion` | Bun のソース抽出と同じ Latin-1/UTF-16LE デコーダーによる正確な元の範囲 |
| `containing_compressed_frame` | Bun ソースマップの完全な Zstd フレーム。文字単位の圧縮オフセットはない |
| `encoded_member_not_located` | デコード済みの JSON `sourcesContent` メンバー。生のエンコード済みオフセットは null |

コマンド `bun-navigate`、`bun-view`、`bun-anchor` は、0 始まりのモジュールインデックスとソース種別を明示して、同じプロセス内パイプラインで動作し、一時ファイルや外部の抽出ツールを使いません。

## Electron の証拠

Electron のマニフェストとソースの照会（`electron-manifest`、`electron-source`、`asar-electron`、`bun-electron`）は、それぞれ独立した、メタデータだけを扱う利用側です。ソース上の名前は API の認証にならず、実行時のルーティング、プロセスの役割、アプリケーション全体のカバレッジは未検証のままです。コマンド、上限、拒否されるケースは [Electron プロファイル](web-electron-profile.md)を参照してください。

## 明示的なネイティブへの引き渡し

`native_open` は、元のファイルの出現箇所、抽出した Bun のアセットリージョン、利用可能な ASAR メンバーのいずれかを選びます。Bun のランタイムは元のコンテナー全体として選ぶ必要があり、ネイティブの接頭部、JSC キャッシュ、エンコード済みのソース、マップのリージョンは独立したネイティブイメージではありません。選ばれたバイト列は不変の spool から上限付きのネイティブ入力バッファー（上限 256 MiB）にコピーされ、完全な SHA-256 が取得済みの出現箇所と照合されます。ホストのパスは開き直されません。ユニバーサル Mach-O は、スライスを明示的に選べるようになるまで拒否されます。

C ABI は、新たに所有される `neverd_session_t` を返し、`neverd_session_destroy` で破棄します。`native_metadata` は名前や生の文字列を含めずに由来と件数を報告し、`native_analyze` は既存の静的ネイティブパイプラインを明示的に実行します。その `pipeline_status` はアプリケーション全体のカバレッジとは別です。スナップショットに裏付けられたネイティブセッションにはファイルパスがないため、パスに依存する注釈の永続化とバイナリのパッチ適用は明示的に失敗します。`native`、`bun-native`、`asar-native` の各コマンドは読み込みと報告だけを行い、`-analyze` 付きの変種が静的解析を要求します。ネイティブ SDK の照会は元のシンボルや文字列を公開しうるため、呼び出し側が自身の開示ポリシーを適用しなければなりません。

## 元のバイト列のストレージ

POSIX のインポートは、スナップショットごとに 1 つの非公開の一時 spool にストリーミングされ、モード `0600` で排他的に作成され、対象のバイト列をコピーする前にリンクが解除されます。一時パスやディスクリプターは公開されず、元のバイト列のスライスはストレージを生かし続けるため、後からの編集、置き換え、削除で証拠が変わることはありません。既定と最大の上限は、スナップショットごとに 512 MiB、元のメンバーごとに 256 MiB で、セッションが保持できる元のバイト列は最大 1 GiB です。スナップショットは一時的なもので、エクスポートでも永続的な証拠アーカイブでもありません。Windows はローカルの固定 NTFS 向けに `windows-ntfs-handle-v1` リーダーを実装しており、[Windows 製品レーン](../web-windows-product.md)で追跡されています。

## レキシカルバインディングと副作用

バインディングのプロファイルは、スクリプト、モジュール、CommonJS、関数、ブロック、ループ、catch、switch、クラスの各スコープを通して宣言の ID を解決します。`lexical_binding` は識別子の出現箇所を宣言ファミリーに結び付けるだけで、実行時の値、初期化、到達可能性は証明せず、`external` は名前が与えられたソースにないことだけを意味します。`with` の参照解決と、直接 eval による宣言の可能性は、動的な分類になります。未知のノードの意味や予算の超過があると部分的なグラフは公開されず、バインディングの状態 `ok` はソースを書き換える許可を意味しません。

`javascript-primitive-values-v1` は、リテラルとプリミティブ演算のうちホワイトリストで限定された範囲を評価します。識別子、プロパティ、呼び出し、オブジェクトは評価されず、得られた値は非公開のままです。`would_throw` が表すのはそのノードの評価であり、実行がそこに到達する証明ではありません。`javascript-conservative-effects-v1` は、即時評価で起こりうる副作用を、遅延される関数本体とは別に報告し、呼び出しグラフではなく、常に `authorizes_source_rewrites: false` を明示します。これらの解析では、CLI は完了または部分的な結果なら 0 を、解析が利用できない、未対応、または使い果たされた場合は 1 を返します。

## モジュール、バンドル、ソースマップ

`javascript-module-evidence-v1` は、静的な ESM のインポート、エクスポート、再エクスポート、動的 import 式、構文上の `require(...)` / `require.resolve(...)` の候補を元のバイト範囲とともに記録し、どのリクエストも実行や到達可能性を示しません。`admitted-relative-file-v1` は、リテラルな静的 ESM の `./` または `../` の指定子だけを、ディレクトリのスナップショットに取得済みの、大文字小文字を区別する正確な名前と比較します。一致は `exact_admitted_file_candidate` で、`runtime_target_verified: false` が付き、ローダーの設定やリンクの成功は示しません。HTML のインラインソースでは、`html-inline-module-file-candidates-v2` がドキュメントと base のコンテキストを適用します（[HTML の仕様](web-html-profile.md)を参照）。

`webpack5-basic-loader-v1` は、テーブル、キャッシュ、ローダーの接頭部を持つ無名で同期的な最上位の IIFE を認識し、構文木として照合します。インターセプト、`.call` によるディスパッチ、分割チャンク、一般的なミニファイヤーによる書き換えは、このプロファイルの対象外です。ファクトリーのレコードは、変更されていない解析済み単位の分割で、元のバイト範囲と SHA-256 ダイジェストを持ち、ファイル名や実行可能なモジュールを創作することはありません。どのバンドルの結果も、ソースの書き換えを許可したり、生成元を認証したりしません。

ソースマップのデコーダーは、[ECMA-426](https://tc39.es/ecma426/) のうち受け入れ済みのサブセットに従います。バージョン 3 の基本マップと、上限付きのインライン index セクションです。外部のセクション URL は拒否され、`sourceRoot`、`file`、`sources`、名前が I/O を許可することはありません。マップをデコードして示せるのは受け入れ済みの形式だけで、`source_map_lookup` は明示した生成済みソースの ID とバイト位置を受け取り、その関連づけは `provenance_verified: false` の `caller_assertion` のままです。

## ビルドと検証

`NEVERD_ENABLE_WEB_ANALYSIS` はバックエンドを制御し、そのサブオプション `NEVERD_ENABLE_WEB_JAVASCRIPT` は組み込みパーサーを制御します。無効のときは C API が利用不可のスタブを保持します。`NEVERD_ENABLE_WEB_ASAR` はさらに、用意済みの ICU4C 77.1 のインストールと Unicode 16.0 のデータを必要とし、外部ツールへのフォールバックはありません。

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

SDK のテストは、使えない `PATH` で C++ CLI を起動し、決して実行されてはならない対象コードを動かし、機密のカナリア値が通常の出力に入らないことを確認します。あらゆるホスト、コンテナー、構文機能、リソース上限を検証するものではありません。上限は[サポートマトリクス](../web-support-matrix.md)を参照してください。

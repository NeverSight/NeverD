**言語**: [English](../web-bun-profile.md) | [简体中文](../zh-CN/web-bun-profile.md) | [繁體中文](../zh-TW/web-bun-profile.md) | [日本語](web-bun-profile.md) | [한국어](../ko/web-bun-profile.md) | [Français](../fr/web-bun-profile.md) | [Deutsch](../de/web-bun-profile.md) | [Español](../es/web-bun-profile.md) | [Italiano](../it/web-bun-profile.md) | [Русский](../ru/web-bun-profile.md) | [العربية](../ar/web-bun-profile.md)

[← ドキュメント索引](README.md)

# Bun 単体実行ファイルの抽出プロファイル

> このページは[英語版ガイド](../web-bun-profile.md)の要約です。固定されたレイアウトのソースファイル、フィールド単位の受け入れ規則、検証用のハッシュは英語版ガイドにあります。

C++ のオフライン読み取り機能は、これらの Bun 1.4.2 コンテナー仕様に対応します。`neverd web bun FILE` を実行するか、受け入れ済みの元の成果物に対して `neverd_web_bun_extract_json` を呼び出します。ページ取得には `neverd_web_bun_records_json` を使い、種別は `modules` または `regions` で、ワーカーは `web_bun_extract` と `web_bun_records` を提供します。`bun-71d0d439-prelinked-linux-x64-elf-v1` は、公式の Claude Code 2.1.296 Linux x64 成果物に見られる、プレリンク済みグラフとランタイムオプションの拡張も受け入れます。選択はファイル名ではなく、検証済みのグラフフラグで決まります。

| ターゲット | コンテナー | 基準レイアウトプロファイル |
|---|---|---|
| Linux x64 | ELF64 リトルエンディアン | `bun-1.4.2-linux-x64-elf-v1` |
| Linux ARM64 | ELF64 リトルエンディアン | `bun-1.4.2-linux-arm64-elf-v1` |
| macOS x64 | 単一アーキテクチャ Mach-O 64 リトルエンディアン | `bun-1.4.2-macos-x64-macho-v1` |
| macOS ARM64 | 単一アーキテクチャ Mach-O 64 リトルエンディアン | `bun-1.4.2-macos-arm64-macho-v1` |
| Windows x64 | PE32+ | `bun-1.4.2-windows-x64-pe-v1` |
| Windows ARM64 | PE32+ | `bun-1.4.2-windows-arm64-pe-v1` |

6 ターゲットすべてで、一覧化、JS とアセットの抽出、元のマップとキャッシュの保存に対応します。マップのデコードには別のネイティブ Zstd 機能が必要で、バイトコードのデコードには対応しません。同じグラフリーダーは `bun-71d0d439-prelinked-<target>-v1` プロファイルでプレリンクとランタイムの拡張も認識し、[取得済みの Claude npm プラットフォームパッケージ 8 件](../web-claude-code-cross-platform-qualification.md)が 6 ターゲットでこれを検証しています。ユニバーサル Mach-O、32 ビットとビッグエンディアンのコンテナー、ARM64e、FreeBSD/Android 固有の仕様、ストリップされた ELF セクションテーブルは検証対象外です。

これは選択したレイアウトプロファイルであり、生成元やそのバージョンの認証ではないため、応答は常に `producer_version_verified:false` を報告します。NeverD は Bun の起動、実行ファイルの実行、JSC キャッシュの読み込み、仮想パスの解決、ユーザーのインストール環境の調査、欠けている成果物のダウンロードを行いません。レイアウトは固定された Bun のリビジョン [`744846f844374847c902b5e7fd59b4342a51ef99`](https://github.com/oven-sh/bun/tree/744846f844374847c902b5e7fd59b4342a51ef99)（`bun-v1.4.2` タグのコミット）に従い、拡張部分は [`71d0d439973bb327e57ff90032bfb72ba30c34ef`](https://github.com/oven-sh/bun/blob/71d0d439973bb327e57ff90032bfb72ba30c34ef/src/standalone_graph/StandaloneModuleGraph.rs) に従います。これらのデータ形式を NeverD が C++ で実装したもので、Bun のコード、ランタイム、JavaScriptCore はリンクされず、上流のライセンス表示は [LICENSES/bun](../../LICENSES/bun/LICENSE.md) に保存されています。

## 受け入れと証拠

各コンテナーリーダーはヘッダーとテーブルの範囲を限定し、グラフレコードを読む前にすべての範囲を検査します。ELF64 リトルエンディアンの x86-64 または AArch64 イメージには、書き込み可能で実行不可の PT_LOAD 内に一意の `.bun` PROGBITS セクションが必要です。Mach-O イメージには、読み書き可能で実行不可のセグメント内に `__BUN,__bun` セクションが 1 つ必要で、PE イメージには、グラフ全体がファイルに裏付けられた、読み取り専用の初期化済みデータの `.bun` セクションが 1 つ必要です。アナライザーはネイティブライブラリを読み込まず、コード署名も検証せず、別名になっているセクション、未対応のマシン種別、曖昧なマッピングは、グラフの内容が公開される前に失敗します。

セクションは 8 バイトのグラフ長で始まり、32 バイトのオフセットレコードと固定の 16 バイトのトレーラーで終わり、モジュールレコードは 1 件あたり 52 バイトです。このプロファイルは、ライターが設定する連続ソース、ソースハッシュ、組み込みテーブル、起動カウントの各フラグを要求し、未知のフラグがあると失敗します。ペイロードはメタデータや他のペイロードと重なってはならず、ハッシュは検証の後にだけ始まります。フラグ 11 は不透明なプレリンクのデータブロックを、フラグ 12 は不透明な 8 バイトのランタイムオプションレコードを追加し、どちらもホストを設定することはありません。フラグ 13 のリンク済みバイトコードのレイアウトは別の未対応の仕様で、`bun_unsupported_graph_flags` で失敗します。ローカル証拠マニフェストは `startup_count`、`flags`、`side_id`、`prelinked_module_files`、`runtime_options_bytes`、`compile_exec_argv_file` を公開します。

上限は、元ファイル 1 件あたり 256 MiB、モジュールと組み込みで 4096 件、セッションごとのキャッシュ済み抽出結果 4 件で、キャンセルやプロセス全体のメモリの保証はありません。モジュールページは、生の内容、名前、ソースマップ、キャッシュ、モジュール情報、キャッシュ由来の範囲にリンクし、リージョンページにはコンテナーのオフセット、サイズ、SHA-256、出現箇所の識別子が含まれます。名前、ソース、コンパイル引数、キャッシュのバイト列が通常の JSON 出力に現れることはありません。仮想的な `/$bunfs/` と Windows の `B:/~BUN/` のキーは不透明な証拠にすぎず、ホストのパスにはなりません。保存された `..` セグメントがあっても、ファイルシステムの参照やエクスポートは起こりません。

## ローカル証拠のエクスポート

`neverd web bun-export FILE NEW_DIRECTORY` は `neverd_web_bun_export_json(session, revision, extraction_id, output_directory)` を使い、すでに取得した元ファイルと検証済みの抽出結果を利用します。これは名前や埋め込まれた機密情報を含む、明示的なローカルでの生データの開示であり、ネットワークへのアップロード権限は与えません。ワーカーにエクスポート操作はありません。`neverd web archive-bun-export ROOT FORMAT ARTIFACT_INDEX MEMBER_INDEX NEW_DIRECTORY` は、明示的に受け入れた `tar`、`tgz`、`zip` のアーカイブから利用可能なメンバーを 1 つ選び、`original.bin` として保存し、そのアーカイブとメンバーの識別子を `original_origin` に残します。

ライターは非公開のディレクトリを作成し、生成した連番のファイル名で、排他的かつリンクをたどらない書き込みを行い、既存の宛先（シンボリックリンクを含む）は拒否されます。`original.bin` は元ファイル全体を、`rNNNNN.bin` は正確な各リージョンを、`mNNNNN.js` は厳密にデコードした UTF-8 のソースを保持します。出力はすべて読み直されて SHA-256 が検査され、`manifest.json` は検証の後にだけ公開されるため、失敗したエクスポートでは一部だけのディレクトリや `manifest.pending` が残ることがあります。未対応の射影は、空のファイルで代用せず、元のバイト列を保持して失敗コードを報告します。

`mNNNNN.readable.js` はパーサーが認識するトークン境界に空白を挿入するだけで、元のバイト列、コメント、ライセンスをすべて順序どおりに保ちます。NeverD は公開前にこれを再解析しますが、ステータス `verified_same_parser_tree` は実行時の等価性の証明ではありません。解析の失敗、予算の超過、不一致があると読みやすいファイルは作られず、診断コードだけがマニフェストに残ります。インデックスに JavaScript は含まれず、`default-src 'none'` を宣言します。エクスポートは対象コードの実行、パッケージのインストール、フォーマッターの呼び出しを行わず、削除された名前、コメント、型、元の TypeScript モジュール、ネイティブや JSC のマシンコードを復元することもありません。実際の成果物での実行と、実測した復元の限界は [Claude Code の検証](../web-claude-code-qualification.md)を参照してください。

## ソースとネイティブの利用側

JavaScript モジュールには、独立した `source_artifact_id` もあります。ソース API は Latin-1 または UTF-16LE を厳密な UTF-8 にデコードするか、保存された UTF-8 のクライアントコードを検証し、単独の UTF-16 サロゲートは投影を拒否して元のバイト列はそのまま残ります。ソースのハッシュはデコード後のバイト列に対するもので、リンクされた生のリージョンは元のハッシュとコンテナーのオフセットを保持し、`source_anchor` は UTF-8 の選択範囲を正確な元の範囲へ変換し直します。`bun-navigate`、`bun-view`、`bun-anchor` の各コマンドは、モジュールのインデックスとソース種別を明示して動作し、外部の抽出ツールや一時ファイルは不要です。

モジュール情報、JSC キャッシュ、共有テーブルは不透明なハッシュ付きの範囲のままで、JSC キャッシュの ABI や V8 バイトコードの解釈には対応しません。元のコンテナーとネイティブのアセットメンバーは、[ネイティブへの引き渡し](web-analysis.md)によって独立したネイティブセッションに入れますが、エンコードされたソース、マップ、キャッシュを単独のネイティブイメージとして選ぶことはできません。SEA/pkg/nexe のアダプターには、それぞれ独自の[バージョン付き仕様](../web-native-javascript-matrix.md)があります。

## シリアライズされたソースマップ

`bun-1.4.2-serialized-source-map-v1` は、明示的な要求があったときに、抽出したモジュールの非公開マップをデコードします。その `source_map_region_id` を `source_map_analyze` に渡すか、`neverd web bun-map FILE MODULE_INDEX`（0 始まり）を実行してください。抽出そのものにはマップのデコードは不要なので、壊れたマップも元の証拠として残り、デコードの要求だけが失敗します。NeverD は別名、隙間、重なり、不正な UTF-8、末尾の余分なバイトを拒否し、すべてのウィンドウ、レーン、順序フィールドを検証し、入力バイト列をネイティブ構造体にキャストすることもありません。

Zstd の展開は、同じプロセス内で LLVM Support のネイティブライブラリを使い、LLVM に Zstd がない場合は、正確に Zstandard 1.5.7 の静的 SDK（`zstd::libzstd_static`）を任意で選択できます。その [BSD 表示](../../LICENSES/zstd/README.md)はバイナリと一緒に配布されます。何もダウンロードされず、コマンドラインツールも実行されません。各フレームは累計の出力予算に照らして事前検査され、失敗は空のソースで代用せず固定の診断になり、機能は `available_on_request` または `zstd_unavailable` と報告されます。デコーダーがない場合は `bun_source_map_zstd_unavailable` を返します。この欠如をテストするには `-DCMAKE_DISABLE_FIND_PACKAGE_zstd=ON` を指定し、インストール済みの SDK を選ぶには `zstd_DIR` にその CMake パッケージのディレクトリを設定します。上限は、保存されたマップ 8 MiB、ソース 10000 件、アンカー 100000 件、デコード後のソース 1 件あたり 4 MiB で合計 8 MiB です。

生成元はシンボル名と 1 フィールドだけの未マップのセグメントを捨て、`sourceRoot`、`file`、無視リストはシリアライズしないため、応答はこれらの欠落を報告します。`mapping_coverage` は `retained_mapped_anchors_only` で、`name_present` と `ignored_claim` は null であり、これらの属性が存在しないという主張ではありません。直前のアンカーは間にあるテキストの状態を決めないため、検索は `mapping_scope: anchor_only_intervening_boundaries_unknown` を報告します。モジュールのデコード済みソースとの関連づけは、`provenance_verified:false` を伴う `container_assertion` であり、別のソースを検索に渡す場合は `caller_assertion` です。

## 検証

自作のコーパスの記録と再生成に必要な入力は [`unittests/web/fixtures/bun`](../../unittests/web/fixtures/bun/README.md) にあります。固定された公式コンパイラーで作った実際の Linux x64 基準の実行ファイル 5 件は、実行せずに読み取られ、[クロスコンテナーのコーパス](../../unittests/web/fixtures/bun/cross/README.md)はコンパイラー出力の完全なイメージを 20 件追加します。既定の C++ テストは、合成であることを明示したコンテナーのラッパーと悪意ある変異を使います。完全なコンテナーのテストには別途用意したコーパスが必要で、通常のローカル実行では入力がなければスキップされ、[必須のプロデューサー検証](../web-producer-corpus-qualification.md)では入力の欠落が失敗になります。

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceMapTests NeverDWebSDKTests
NEVERD_BUN_142_CORPUS=/path/to/pinned-corpus NEVERD_BUN_142_CROSS_CORPUS=/path/to/cross-images build-release/bin/NeverDWebArtifactTests --gtest_filter='WebBun.*'
build-release/bin/NeverDWebSDKTests --gtest_filter='WebSDK.Bun*'
build-release/bin/NeverDWebSourceMapTests --gtest_filter='WebBunSourceMap.*'
ctest --test-dir build-release/tools/neverd-worker -R NeverDWorkerWeb --output-on-failure
```

コーパス用のコンパイラーとレコーダーは、解析、ビルド、テストの前提条件になりません。CLI とワーカーのテストは、使えない外部ツールの PATH を使います。完全なコーパスは macOS arm64 の Release リーダーで検証済みで、[Windows Server 2025 x64 製品](../web-windows-product.md)では、ネイティブの所有権と選択した Bun の利用側が別途検証されています。2026-10-12 のネイティブ静的 SDK の検証では、任意の Zstandard 1.5.7 SDK が完全な Bun 1.4.2 イメージ 12 件をデコードし、`neverd web bun-map <image> 0` は `PATH=/neverd-no-external-tools` のもとで全件に成功しました。レポートのハッシュは英語版ガイドにあります。

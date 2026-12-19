**言語**: [English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← ドキュメント索引](README.md)

# GUI プロセスプラグイン

> このページは[英語版ガイド](../gui-plugins.md)の要約です。プラグインマネージャー、マニフェスト、プロセスプロトコル、タスクのライフサイクル、結果ビュー、各種の制限を収録しています。ネイティブ GUI モジュール、コンテキストメニューの設定、生成コードのインポート、サンプルの解説は英語版を参照してください。

GUI プロセスプラグインは、コードを NeverD にリンクすることなく、ワークベンチに外部コマンドを追加します。プロバイダーは、後述のプロトコルを実装していればどの言語でも書けます。ワークベンチは [NPH](plugin-host.md) を介してプロバイダーを実行します。`neverd-plugin-host` CLI も同じホストを使い、エンジンの C++ オブジェクトや Qt ウィジェットがプロバイダーとの境界を越えることはありません。これは[ネイティブ／Python エンジンプラグイン](plugins.md)とは別のものです。

## プラグインマネージャーとタスク

**プラグイン → プラグインマネージャー…** を選び、**プラグインをインポート…** でマニフェストを指定します。マネージャーには、インストール済みのプラグインとそのバージョン、保存された有効設定、有効化の状態が並びます。行を選ぶと、安定した ID、マニフェストのパス、診断を確認できます。**無効化** は実行中とキュー内の作業をキャンセルしてインストールは残し、**有効化** は新しいコンポーネントの世代を結び付け、**有効化を再試行** は修復したマニフェストを読み直し、**アンインストール** はインストールを破棄します。一覧を読み込んでも、プロバイダーのプロセスは起動しません。登録は起動をまたいで記憶され、`--process-plugin`（または `--plugin`）で起動時にマニフェストを読み込めます。

**プラグインのタスクと結果** はタスクペインを開き直します。このペインは非表示で始まり、プラグインのコマンドを実行すると開きます。タスク履歴はプラグイン名と安定したプラグイン ID でグループ化され、**ログを表示** を選ぶと、選択したタスクの保持されたログが表示されます。

ネイティブ GUI プラグインは、独自の Qt Widgets をワークベンチ内にマウントすることもできます。その `plugin.json` をインポートして選び、**有効化** を選びます。有効化するとモジュールが読み込まれるため、信頼できるモジュールだけを有効にしてください。[GUI SDK ヘッダー](../../pluginsdk/gui/GuiPluginUi.h)が `neverd.gui-ui.v1` 契約を宣言しています。モジュールは、ワークベンチと同じ Qt、C++ ツールチェーン、アーキテクチャ、ビルド構成でビルドしてください。

## マニフェスト v1

ルートスキーマは `neverd.gui-plugin.v1` です。

| フィールド | 規約 |
| --- | --- |
| `id`, `name`, `version` | 一意の小文字の ID、表示名、プロバイダーのバージョン文字列 |
| `program` | 絶対パスの実行ファイル、マニフェストからの相対ファイル、またはインポート時に PATH から解決される実行ファイル名 |
| `arguments` | 明示的な文字列配列で、シェルコマンドではありません。作業ディレクトリはマニフェストのあるディレクトリです |
| `queries` | `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` から宣言する部分集合 |
| `icon` | 任意のプラグイングループのアイコン：`builtin:extensions`、またはマニフェストからの相対のローカルファイル |
| `actions` | `id,title,context` を持つ 1〜32 件のエントリ。任意で `context_menu,icon,parameters,timeout_ms` |

アクションの `context` は `none`、`project`、`address`、`function` のいずれかです。アクションは「プラグイン」メニューとコマンドパレットに表示され、`context_menu:true` を指定すると、逆アセンブルとコードのコンテキストメニューにも追加されます。アクション ID は `plugin.<plugin-id>:<action-id>` になります。パラメーターのフィールドは `id,title,type,default` を持ち、型は `string`（最大 4096 文字）、`boolean`、範囲付きの `integer`、`choice`（互いに異なる最大 32 個の文字列）です。

制限：マニフェストは 64 KiB、インストール済みプラグインは 16 個、引数とアクション定義は各 32 個、パラメーターのフィールドは 16 個、未完了のジョブは 8 件、メモリ内の履歴は 64 行です。

## キャプチャしたコンテキストとクエリ

`start.context` は、プロジェクトの識別子と、利用できる場合は現在のアドレス、関数、選択テキストを運びます。プロバイダーは、一意のリクエスト ID を付けて宣言済みの読み取り専用クエリを送り、ホストはキャプチャした正確なリビジョンでワーカーに中継します（[ワーカープロトコル](../../tools/neverd-worker/PROTOCOL.md)）。宣言されていない操作は失敗し、注釈、名前変更、パッチ、オープンのコマンドはなく、未処理のクエリは最大 16 件までです。セッションやプロジェクトが変わると、未完了のジョブは古い扱いになり、そのプロバイダーは停止されます。

## プロセスプロトコル v1

メッセージは、4 バイトの符号なしビッグエンディアンの長さに UTF-8 の JSON が続く形式で、1 フレームは最大 1 MiB です。標準出力にはプロトコルメッセージだけを流し、診断には `log` か stderr を使います。すべてのメッセージに `protocol:1` を含めます。

1. プロバイダーは 5 秒以内に `{type:"hello",protocol:1}` を送り、`start` を受け取るまで作業を始めません。
2. ホストは `task_id,action,context,parameters,output_dir` を含む `start` を送ります。
3. プロバイダーは `progress`、`log`、`query` を送れます。いずれも `task_id` を持ちます。
4. プロバイダーは `result` か `error` をちょうど 1 つ送って終了します。結果が公開されるのは、正常終了、完全なフレーム、現在のセッションの所有、成果物のチェックがそろった後だけです。

| メッセージ | `protocol,type,task_id` 以外のフィールド |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`。件数は非負の整数で、`done≤total` です。合計が不明なときは省略できます |
| `log` | `text`（最大 8192 文字） |
| `query` | `id,operation,payload` |
| ホストの `query_reply` | `id,reply`。reply はワーカーの応答エンベロープです |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

1 つのジョブが持てるのは、最大 10000 件のメッセージ、16 MiB のプロトコル出力、ログと stderr を合わせた 64 KiB までです。アクションの既定のタイムアウトは 60000 ms で、マニフェストで 100〜3600000 ms を選べます。

## タスクと結果

ジョブは直列に実行されます：`queued → starting → running → succeeded/failed`。このほかに、終了状態として `cancelled`、`timed_out`、`stale` があります。バージョン 1 のキャンセルはプロバイダーを終了させます。Windows ではジョブオブジェクト、Unix では別のプロセスグループを通じて行い、協調的なキャンセルメッセージはありません。結果のドックを閉じても作業はキャンセルされません。

結果には最大 16 個のビューを含められます：`text`（最大 262144 文字のプレーンテキスト）、`table`（最大 16 列と 512 行。Enter かダブルクリックで任意のアドレスへ移動）、`graph`（最大 128 ノードと 512 エッジ）。`artifacts` は最大 16 件の `{title,path,sha256}` レコードで、パスはジョブのディレクトリからの相対です。ファイルは 1 つにつき最大 64 MiB で、公開とエクスポートの前にそのバイト列が検査され、エクスポートは新しいファイルへコピーしてダイジェストを検証します。プロバイダーは `image_addition` を 1 つ提示でき、ユーザーは **イメージにコードをインポート** でインポートします。これは[解析セクション API](analysis-sections.md) 経由で適用されます。

## 開発と検証

プロバイダーのヘルパーと実行可能なソース：[GUI SDK](../../pluginsdk/gui/README.md) と [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md)。

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

オフスクリーンのテストでは、実際のデスクトップでのキーボード、スクリーンリーダー、プラットフォームのパッケージングの挙動は確認できません。これらは別に検証する必要があります。

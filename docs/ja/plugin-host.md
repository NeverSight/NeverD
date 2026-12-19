**言語**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← ドキュメント索引](README.md)

# NPH：NeverD プロセスプラグインホスト

> このページは[英語版ガイド](../plugin-host.md)の要約です。境界、ビルドとテストのコマンド、プロセス機能拡張、コマンドライン、現在の制限を収録しています。オーナーとリースの規則、サービスとイベントの完全な仕様、内部テストの一覧は英語版を参照してください。

NPH は、外部プロセスプラグインのための、Qt に依存しないオーナーとタスクのランタイムです。`include/neverd/plugin` の C++ インターフェイスはホスト内部のインターフェイスであり、安定したバイナリのプラグイン ABI ではありません。既存のネイティブプラグインと組み込み Python のエンジンプラグインは、これまでのローダーを使い続けます。

## 境界

| ターゲット | 役割 | 依存 |
| --- | --- | --- |
| `neverd_plugin_host` | オーナーツリー、段階的な有効化、正確な登録 ID、呼び出しリース、タスク、プロセスのパイプ、子プロセスの停止 | C++20、Threads、OS のプロセス API |
| `neverd_plugin_protocol` | マニフェストとパラメーターの検証、アクションのディスパッチ、フレーミング、成果物、レシート | NPH、nlohmann JSON、OS の暗号 API（Linux では OpenSSL Crypto） |

どちらのライブラリも、解析エンジン、Qt、LLVM を読み込みません。バイナリの意味論とプロジェクトの変更は、引き続き SDK とワーカーが担います。プロトコルの検証は、テキスト、表、グラフのビューと、成果物および解析セクションの候補を受け付けますが、候補を入力イメージにインストールすることはありません。

タスクは受付時に、プロジェクトのコンテキスト、パラメーター、設定を取り込みます。共有のリゾルバーは、プラグインの既定値、ユーザー設定、プロジェクトのプロファイル、呼び出し時の明示的な上書きをこの順に適用し、そのうえで有効な設定全体を検証します。プロセスプロバイダーは、長さを前置した UTF-8 の JSON フレームを上限付きでやり取りし、成果物の記述子は、相対パスと SHA-256 ダイジェストをタスクの出力ディレクトリに結び付けます。

## ビルドと検証

小さな単体ビルドを使えば、エンジンを読み込まずにオーナーとタスクをテストできます。

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

単体の CLI ビルドは、Qt を探さず、解析エンジンもビルドしません。

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## サービスとイベント

`Services` と `Events` は Qt に依存しないホストのレジストリで、`HostServices` は GUI、CLI、Tools の呼び出し側のために、プロジェクトのコンテキストと既存のクエリ操作を橋渡しします。サービスは、安定した ID、正の整数の正確なメジャーバージョン、整合性ポリシー（`none`、`project`、`revision`）を持ちます。複数のバージョンが共存でき、解決が別のメジャーバージョンにフォールバックすることはありません。組み込みのクエリ対応は `analysis.<query-name>@1`（たとえば `analysis.functions` や `analysis.disasm`）で、`project.context@1` は、入力が読み込まれていなくても使える、現在の状態の明示的な読み取りです。

イベントは ID と正確なメジャーバージョンを持ちます。組み込みのイベントソースはすべてバージョン 1 で、`project.context_changed`、`project.revision_changed`、`selection.changed`、`task.changed`、`plugin.installation_changed` です。通知には、永続化、再送、配信確認の取り決めはありません。

### プロセス機能拡張

既存の v1 マニフェストは、任意の `services` と `events` の宣言を受け付けます。

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

これらは完全なマニフェストへの拡張で、エントリには `id` と `version` だけが必要です。宣言が許可するのは呼び出しと購読であり、OS のサンドボックス権限ではありません。プロバイダーは、タスクまたはリクエストの ID、操作、オブジェクトのペイロードを持つ `type:host` フレームを送り、応答は `type:host_reply` を使います。1 つのタスクが保持できる有効なイベント購読は最大 32 件です。

| 操作 | ペイロード | 成功時の応答ペイロード |
| --- | --- | --- |
| `services.list` | `{}` | `services` の記述子と、宣言済みで見つからなかった `missing` のバージョン |
| `services.call` | `registration` 文字列、`payload` の値 | サービスの結果ペイロード |
| `events.list` | `{}` | `events` の記述子と、宣言済みで見つからなかった `missing` のバージョン |
| `events.subscribe` | `registration` 文字列 | `subscription` 文字列 |
| `events.unsubscribe` | `subscription` 文字列 | 購読 ID と `active:false`。冪等 |

Python の `Task` は、`services()`、`service(id, version=1, **payload)`、`events()`、`subscribe(id, version=1)`、`next_event()`、`unsubscribe(id)` を提供します。単体の [Host Observer サンプル](../../pluginsdk/common/examples/host-observer/README.md)は、探索、コンテキストの読み取り、イベントの配信、エクスポートしたレポートを示します。

## コマンドライン

Workbench Explorer のサンプルを準備し、そのアクションを一覧して実行します。

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

標準出力には JSON レコードが 1 件出力され、進捗、診断、レシートのパスは stderr に出力されます。終了コードは、成功が 0、プロバイダーのタスクの失敗またはタイムアウトが 1、設定や起動のエラーが 2、キャンセルが 130 です。`--output` には新しいディレクトリを指定します。省略すると、CLI は `neverd-plugin-results` の下に作成します。ワーカーと入力がない場合に実行できるのは、必要なコンテキストが `none` のアクションだけです。同じマニフェストは GUI でも使え、コマンドのスキーマ、パラメーター、完了の規則は同一です。

インストールカタログは、ヘッドレスで管理できます。

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

カタログの読み取りでプロバイダーは起動しません。有効化に失敗した場合は、診断とともにユーザーが求めた意図が保存され、削除してもプロバイダーのファイルは残ります。`neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` は、JSON Lines 形式の resolve、call、inspect、cancel、release の操作を受け付けます（[Tools](tools-layer.md)を参照）。プロジェクトへの書き込みには、`--allow-project-writes` と宣言済みのコマンドが必要です。

## 現在の制限

このシリーズで実装したのは、外部プロセスプラグインのホスティングと、モデルに依存しない Tools ライブラリです。ネイティブパッケージのネゴシエーション、LowIR、MedIR、HighIR のパス登録、永続的なプロジェクトプロバイダーは、別の作業として残っています。ワークベンチが管理するのはプロセスのマニフェストで（[GUI プロセスプラグイン](gui-plugins.md)を参照）、Tools カタログはまだ検出しません。

NeverD Harness と `neverd-harness gateway --stdio` は同じ Tools ライブラリを使用します。`neverd-harness-gui` の[ツールセンター](harness-tools.md)でプロセスプラグインまたは stdio MCP サーバーを追加し、Harness と外部クライアントのアクセスを個別に許可します。どちらもプロジェクトを自動スキャンしたり、ワークベンチのタスクペインからプラグインを取り込んだりしません。

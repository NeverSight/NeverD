**言語**: [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← ドキュメント索引](README.md)

# Tools 層：モデルに依存しないプラグイン呼び出し

> このページは[英語版ガイド](../tools-layer.md)の要約です。アーキテクチャ、登録と呼び出しのルール、操作の記録、ヘッドレスのプロトコル、検証コマンドを掲載しています。継続、キャンセル、シャットダウンの詳細な動作は英語版ガイドを参照してください。

`neverd_tools` は、NPH の上に置かれた C++20 のライブラリです。ツールの検出、利用側のステップの固定、正確なアクション登録の呼び出し、操作記録の保持、明示的な後続呼び出しのルーティングを行います。Qt、Harness、モデルクライアント、解析エンジンには依存せず、`neverd-plugin-host tools` と `neverd-harness` がレジストリを利用します。

[Harness ツールセンターと MCP ゲートウェイ](harness-tools.md) — ローカルの MCP サーバーとプロセスプラグインを一元管理し、Harness と外部クライアントに個別に許可を与える

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## 実装済みの機能

| 機能 | 現在の実装 |
| --- | --- |
| ツールの登録 | NPH のオーナーリソースと正確なアクショントークン。有効化時にすべての登録をまとめて公開 |
| 検出 | スキーマ、解決済みの既定値、必要なサービス、効果、ヘッドレスでの利用可否、利用できない理由 |
| 実行 | 同期または非同期のアクション、進捗、検査、協調的なキャンセル、検証済みのデータと成果物 |
| 固定された利用側ステップ | 正確なツールとアクションの世代、既定値、設定、プロジェクトのコンテキスト |
| 継続呼び出し | 明示的な先行アクションと、保持されている成功済みの親操作 |
| 重複排除 | 利用側のセッション、ステップ、呼び出し ID ごとに、稼働中の操作は 1 つ |
| 外部プロバイダー | 通常のマニフェストのアクションを参照する、任意の `tools.json` カタログ |
| プロジェクトアダプター | CLI はワーカー経由で読み取る。明示的に有効にしたリネームコマンドはリビジョンジャーナルを使う |

GUI のタスクペインはまだ Tools カタログを検出できず、C++ ヘッダーはホストのライブラリインターフェースであって、固定されたネイティブプラグイン ABI ではありません。

## 登録と実行

[plugin/Actions.h](../../include/neverd/plugin/Actions.h)、[plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h)、[tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h)、[tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) は、それぞれアクション宣言、プロバイダーのアダプター、ツールレジストリ、アトミックなカタログのインストールを担います。

`Actions::add(owner, definition, handler, error)` でハンドラーを、`ToolRegistry::add({toolId, actionToken, continuationOf}, error)` でツールを登録します。コンポーネントが有効化されるまで、利用側は定義を検出も呼び出しもできず、`failActivation` は当該コンポーネント自身の登録だけを取り消します。

`resolve(session, step, user, profile, error)` は、変更できない 1 つのツールセットを取り込みます。NPH のリゾルバーは、既定値 → ユーザー設定 → プロジェクトのパラメーター → 呼び出し時に明示したパラメーターの順に適用し、各層を検査します。プロセスの入力は既存の v1 の真偽値、整数、文字列、選択肢のフィールドで、サポートされない出力スキーマのキーワードがあると登録に失敗します。

`call(set, exactToolToken, callId, parameters, parentOperation, error)` は、NPH の呼び出しの前に、現在のポリシー、必要なサービス、オーナー、取り込んだコンテキストを検査します。ポリシーは利用側が提供する関数で、解決時と受付時にそれぞれ検査されます。ホストがプラグインのテキストからモデルの承認を推測することはありません。トークンにはホストの識別情報が含まれるため、同名の置き換えで古いセットの参照先を変えることはできません。すべての変更とコールバックは NPH の制御シーケンス上で実行され、他のスレッドはそのディスパッチャー経由で完了を投稿します。

## 操作とキャンセル

- キー `(consumer session, step ID, call ID)` は、プロバイダーのコードが動く前に記録されます。同じデータで繰り返すと既存の操作が返り、データが異なると `call_conflict` が返り、新しいキーは新しい操作を開始します。
- 操作 ID には新しいランタイム識別子が含まれ、すべてのヘッドレス要求がそれを繰り返す必要があります。記録が見つからない場合は `outcome_unknown` を返します。結果が不確かな書き込みは、自動では再試行されません。
- 継続には、同じ利用側セッションで成功した親操作が必要で、元のコンテキストが現在も一致している必要があります。そのため、r0 のレポートは r1 で編集された後も古いままです。
- キャンセルは要求です。プロバイダーが終了し、受理済みのコマンド応答が届くまで、`cancelling` は非終端のままです。キャンセルされたプロセスでも、リネームのレシートが成功している場合があり、ロールバックは行われません。
- プロセスのジョブごとに独自のコマンドカーソルがあり、リビジョンの競合と永続的なコミットについては、引き続きワーカーが権威を持ちます。
- `ProcessActions::shutdown(done)` は非同期なので、完了するまで NPH のホスト、ディスパッチャー、サービスアダプターを生かしておきます。

## 外部プラグインとヘッドレスの例

独立した [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) パッケージは、エントリの命令ウィンドウを検査し、レビュー済みの名前をワーカーの永続的なリネームコマンドで適用して、永続化された名前を新しいレポートで検証します。

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

サンプルの呼び出し側はプロジェクトへの書き込みを有効にするため、使い捨ての入力コピーを使ってください。プロジェクトの名前と履歴は変わりますが、元のマシンバイトは変わりません。別の呼び出し側に組み込むには、次のようにします。

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

標準出力の最初の行は、`runtime` と `context` を持つ `event:ready` です。標準入力へ JSON Lines を送ります。各行には `id`、その `runtime`、`op` を含めます。

| `op` | その他の要求フィールド | 結果 |
| --- | --- | --- |
| `resolve` | `session`、`step`、任意の `user` と `profile` | `set`、`tools[]`、`context` |
| `plugins` | なし | インストール済みの宣言、望ましい状態、診断 |
| `call` | `set`、`registration`、`call_id`、任意の `parameters` と `parent_operation` | `value` 内の操作スナップショット |
| `inspect` | `operation` | 保持されているスナップショット、または不明 |
| `cancel` | `operation` | キャンセルを要求済み |
| `release` | `set` | セットを無効化。操作は保持 |

通知は `event:operation` と `value` を使い、応答は要求の `id` を保持します。Ctrl+C または標準入力の EOF で新しい入力を止め、受理済みのコマンドを処理し切りながらプロバイダーをキャンセルします。出力ディレクトリは新規でなければならず、操作ディレクトリには検証済みの成果物とアトミックな `receipt.json` が入ります。プロバイダーは引き続きフレーム付きのプロトコル v1 を使い、結果の `data` や宣言済みの `command` メッセージを受け付けるのはプロセスアクションのアダプターだけで、応答には `command_reply` を使います。

## 検証

[NPH のスタンドアロン構成](plugin-host.md)を使います。

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` は、実際のエンジン、コピーした外部プラグイン、実際のリネームのレシート、再オープン後の読み戻しを使い、実際のワーカーがある場合に CTest が登録します。検証済みなのは Windows で、Linux と macOS のパスにはまだプラットフォームの認定が必要です。

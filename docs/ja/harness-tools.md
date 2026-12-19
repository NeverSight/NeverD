**言語**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← ドキュメント索引](README.md)

# Harness ツールセンターと MCP ゲートウェイ

> [英語版](../harness-tools.md)

プログラムは Harness に一度だけ登録します。外部 CLI ごとに必要なのはゲートウェイの MCP 設定 1 件だけです。**共有するのは設定であり、プロセスやリクエスト ID ではありません。** Qt ウィンドウを開いたままにする必要はありません。

## ツールの提供元を登録する

`neverd-harness-qt` で **ワークスペース設定 → 一般 → ツールセンター** を開くか、`--show-tool-center` を付けて起動します。ローカルの実行ファイルを選び、引数をシェルの引用符なしで 1 欄に 1 つずつ入力します。プロセスプラグインにはマニフェストと[ツールカタログ](tools-layer.md)を指定します。登録時にパッケージのインストールやプロジェクトの走査は行いません。

登録直後は有効ですが、どちらにも利用権限はありません。**NeverD Harness**（`agent`）、**外部クライアント**（`external`）の一方または両方を選ぶと、即座に保存されます。次の例では文書サーバーを双方に、計算プラグインを Harness だけに許可します。パスは実際のものに置き換えてください。

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

提供元と権限は Harness のデータディレクトリの `tools.json` に保存されます。プラグイン側のカタログとは別です。設定を分ける場合は、ウィンドウ、管理 CLI、ゲートウェイに同じ `--data-dir` を指定します。許可は提供元全体が対象で、同じディレクトリを使う外部クライアントには同じ権限が適用されます。

## 外部クライアントを接続する

ツールセンターで **外部クライアントを接続** を開きます。各行にはユーザー設定ファイルのパスと登録状態が表示されます。接続テストではありません。外部で設定を変更した場合は **更新** で再確認します。

対象クライアントの横の **接続** をクリックし、そのクライアントを再起動します。ユーザー設定に `neverd` を 1 件登録するだけで、CLI のインストール、ツールの起動、呼び出しの承認は行いません。例えば `codex exec` では引き続き承認が必要な場合があります。

- Codex CLI：`~/.codex/config.toml`（または `$CODEX_HOME/config.toml`）。確認には `codex mcp get neverd` を使います。
- Claude Code：`~/.claude.json`（または `$CLAUDE_CONFIG_DIR/.claude.json`）。プロジェクトの `.mcp.json` は変更しません。`claude mcp get neverd` で確認します。

他のクライアントの既定のユーザー設定ファイル：

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

接続、接続テスト、切断の対象は行に表示されたパスです。パスが変わった場合は、更新して確認してください。OpenCode の `opencode.json` と `opencode.jsonc` が両方ある場合は自動選択しません。`OPENCODE_CONFIG` で対象ファイルの絶対パスを指定してください。

Qt とクライアントには同じ環境変数を設定してください。ツールセンターは不正な設定ファイル（空の JSON やコメント付き JSON を含む）、シンボリックリンク先のファイルやディレクトリ、ハードリンクが複数あるファイルを変更しません。再登録しても無効なツールや承認規則はそのままです。`neverd` の接続先が異なる場合は、別名でゲートウェイを手動登録してください。

**切断** が表示されるのは、ツールセンターで登録し、変更していないゲートウェイだけです。削除前に Harness は設定を読み直し、`NEVERD_HARNESS_REGISTRATION` マーカー、コマンド、データディレクトリを照合します。もう一方のクライアント、他のサーバー、ツールの権限は変更しません。対象のクライアントを再起動してください。

手動または旧バージョンで登録したマーカーのない項目は、同じ接続先でも管理対象外です。カスタマイズ済み、無効、同名で接続先が異なる項目も保護されます。対象を確認して手動で削除する場合に限り、`codex mcp remove neverd` または `claude mcp remove --scope user neverd` を実行してください。

### バックアップ履歴と復元プレビュー

**接続**、**切断**、**復元** でファイルを変更する前に、Harness はファイル全体を保存します。ファイルがなければその事実を記録します。既定では登録先ごとに直近 10 件を Harness データディレクトリの `client-backups` に保持し、旧版の 1 件も読み込めます。バックアップに失敗すると編集を中止します。更新、プレビュー、接続テスト、変更のない操作では履歴は増えません。

クライアントの **バックアップ履歴** を開き、新しい順に並ぶ日時と操作から選びます。各版は操作の**直前**の状態です。追加（`+`）または削除（`-`）する `neverd` の内容を確認して **復元** を押し、クライアントを再起動します。プレビューには他の設定や環境変数を表示しません。後から追加したサーバーや変更した設定は残ります。復元を取り消すには「復元前」を選びます。

プレビュー後にファイルが変わった場合は更新して再確認してください。状態が一致する場合、保護された登録、手動で削除したファイル、無効なバックアップには書き込みません。最後の変更を取り消し、ファイルに他の変更がない場合に限り、元のバイト列を復元するか、ツールセンターが作成したファイルを削除します。

**バックアップ履歴** で **保持する件数** を 1–50 件に設定し、**保存** を押します。上限を下げて古い版が削除される場合は件数を確認してから確定します。**この版を削除…** は選択した 1 件だけを削除します。最後の 1 件も削除できます。**古いバックアップを整理…** は上限を変えずに最新の 1 件だけを残します。削除は取り消せません。対象はこの登録先のバックアップだけで、クライアント設定や他のクライアントには影響しません。一覧が変わった場合は再確認してください。

**バックアップは非公開にしてください。** 設定には認証情報が含まれる場合があります。Base64 は暗号化ではありません。アップロードしたり、現在の設定にそのまま上書きしたりしないでください。

### バックアップ一覧

**外部クライアントを接続 → バックアップ一覧** で、現在の登録先ごとの件数、最終バックアップ日時（現地時間）、上限、使用量を確認します。集計対象は索引とそこに記載されたファイルです。無関係なファイルや利用できない登録先は含みません。0 件でも保持設定に少量の領域を使う場合があります。

クライアントを選ぶか **すべて選択** を押します。**上限を設定…** では最初のバックアップ前でも 1–50 件を一括設定できます。**古いバックアップを整理…** は上限を変えず、各クライアントの最新の 1 件だけを残します。保持件数、削除件数、解放見込みを確認し、**変更を適用** を押します。キャンセルでは書き込みません。確定時に対象を再確認するため、履歴が変わったら更新して再度プレビューしてください。削除は取り消せません。クライアント設定は変わりません。

**複数のクライアントを復元する。** クライアントごとにバージョンを選びます（既定は最新）。**復元をプレビュー…** で `neverd` の追加・削除をまとめて確認できます。バックアップのないクライアントは対象外です。選び直すには **キャンセル** を押します。**復元** は各項目を再確認し、競合、すでに一致する項目、プレビュー後に設定ファイルやバックアップが変わった項目をスキップして、ほかの処理を続けます。書き込む前に **復元前** のバージョンを保存し、ほかの設定に加えた変更は残します。結果を確認し、復元したクライアントだけを再起動してください。

**一括復元を取り消す。** **復元履歴** で日時とクライアントを確認して対象を選び、**取り消しをプレビュー…** で `neverd` の逆方向の差分をまとめて確認します。**一括復元を取り消す** の対象は、復元に成功し、まだ取り消していない項目だけです。競合、バックアップの欠落、その後のゲートウェイ操作、プレビュー後のファイル変更があった項目は個別にスキップします。ほかのサーバーや後から変更した設定は残ります。競合を解消したら同じ一括復元を再度プレビューし、残りの項目を再試行できます。変更されたクライアントだけを再起動してください。

履歴には実際に変更があった直近 50 件を新しい順に表示します。記録するのは結果で、設定ファイルの内容は含みません。バックアップを削除すると取り消せないことがあります。この機能の導入前に復元した場合は各クライアントの **バックアップ履歴** を使います。

### 接続テスト

現在のゲートウェイと一致する行で **接続テスト** を選択します。Harness は新しいゲートウェイで MCP ハンドシェイクを実行し、`tools/list` から公開名と種類（MCP サーバーまたはプロセスプラグイン）を表示します。外部アクセスを許可した有効なソースだけが対象で、モデルへのプロンプトも `tools/call` も送信しません。

ツール名を確認したのがクライアント本体、MCP モジュール、ゲートウェイのいずれかを表示します。Harness は `PATH` からクライアントを探し、このゲートウェイだけを含む一時設定を使います。パッケージのインストールや認証情報のコピーは行いません。

- **Codex CLI、Claude Code、Grok Build、Cursor、GitHub Copilot CLI、Qwen Code** はツール名を直接返します。Copilot はオフラインセッションを使い、Qwen はローカルの `/about` コマンドの初期化イベントを読み取ります。
- **OpenCode** はツールの定義を一時的なローカルプロバイダーに渡し、名前だけを受け取ります。名前を取得できない場合は `mcp list` で接続を確認します。
- **OMP（Oh My Pi）** は公式の MCP モジュールを使用します。`bun` と `omp` が `PATH` にあり、`omp` がインストール済みの `@oh-my-pi/pi-coding-agent` パッケージを指す必要があります。モジュールのない単体版ではゲートウェイの結果のみを表示します。
- **Gemini CLI** は Node.js と CLI と同じ場所にインストールした `@google/gemini-cli-core` を使います。モジュールがない場合は `mcp list` で接続のみを確認します。
- **VS Code** は専用のプロファイルと拡張機能ディレクトリで一時ウィンドウを開きます。Harness は `neverd` だけを起動し、`vscode.lm.tools` が公開した名前を読み取ります。対応するデスクトップ版（`PATH` 上の `code` または macOS の標準の場所にあるアプリ）が必要です。ポータブル版でも一時プロファイルを使用します。
- **Kiro、Windsurf（Cascade）、Claude Desktop** では、普段のクライアントで `neverd` を更新するか、クライアントを再起動し、接続したまま再テストしてください。ツールセンターで登録した接続が現在も有効で、同じ `tools/list` を要求したかを確認します。VS Code で列挙できない場合も同様です。ログイン情報は読み取りもコピーもしません。確認できるのはゲートウェイが送った一覧で、クライアントでの絞り込みや承認の結果ではありません。一致しない場合はゲートウェイの結果のみを表示します。

**デスクトップクライアントでツール名を確認します。** 必要ならクライアントでサインインします。Kiro の MCP サーバーパネル、Windsurf の Cascade の MCP 設定、または Claude Desktop のコネクタメニューで `neverd` を展開し、ツールセンターの名前と有効状態を照合します。たとえば Harness に `lab__stamp` と `math__square` が表示されても、後者が無効なら `lab__stamp` だけを数えます。接続状態や件数しか表示されない場合、名前は未確認です。照合のために権限を変更しないでください。

一時テストでは**アプリの起動前に**クライアント設定をバックアップし、別のプロファイルを使用して実際の保存先を確認してください。macOS では `HOME` を変更するだけでは Claude Desktop を分離できません。サインイン前でも起動時に環境設定が書き換わることがあります。

クライアントの確認ができない場合や失敗した場合は、ゲートウェイの結果であることを明示します。接続に成功しても一覧が空なら、外部アクセス権を確認して再テストしてください。実際のセッションではプロジェクトのポリシーや承認が引き続き適用されます。

### 手動設定

**外部クライアントを接続 → 設定をコピー** を選択します。実際の CLI のパスとデータディレクトリを含む設定が生成されます。`mcpServers` 形式で既定のデータディレクトリを使う例です。

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

別の形式でも実行ファイルと引数配列は同じです。`serve --stdio` はデスクトップ専用の内部プロトコルです。[`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) が提供するのは MCP ツールのみで、会話、プロジェクト操作、モデルの認証情報、接続中のワークベンチセッションは公開しません。リソース、プロンプト、HTTP も中継しません。

## 呼び出しが提供元に届くまで

```text
neverd-harness-qt ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. ウィンドウは既存の接続で [`manageTools`](../../tools/neverd-harness-qt/ui/ToolCenter.qml) を呼び出します。CLI と共通の [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) と [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) が設定を検証し、アトミックに保存します。一覧の表示ではプログラムを起動せず、引数も表示しません。

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) は有効かつ許可された提供元を選び、利用側の [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp) に登録します。[`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) がモデルのステップ単位またはゲートウェイの接続単位で登録を固定します。`docs` サーバーの `search` は `docs__search` になります。長い名前や非対応文字を含む名前にはハッシュの接尾辞が付くので、一覧の名前を使います。

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) がプロセスを初期化し、`tools/list` の各ページを取得します。入力スキーマを保ったまま `tools/call` を転送し、提供元が引数を検証します。破壊的または読み取り専用ではないと明記されたツールは除外します。ND 専用の [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) は引き続きファイルの同一性確認とリソース読み取りを担います。

4. [プロセスプラグイン](plugin-host.md)では [`installProcessTools`](../../lib/tools/ProcessTools.cpp) が [`ProcessActions`](../../lib/plugin/ProcessActions.cpp) 経由でアクションを結び付けます。単独で動作するヘッドレスの `read` アクションで、`context: "none"` かつホストサービス不要のものに限ります。戻り値 9 は `{"data":9}` になります。キャンセルは NPH が処理し、切断時にはそのクライアントのプロセスだけが終了します。

## 権限とトラブルシューティング

**注釈だけを信用せず、信頼できる実行ファイルだけを許可してください。** プログラムはサンドボックス外で利用者の権限で動きます。注釈のない MCP ツールも使える場合があります。引数はローカルに保存されるため、秘密情報を含めないでください。結果はモデルへの入力や会話履歴に残ることがあります。

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **ツールが見つからない場合：** データディレクトリ、有効状態、権限を確認します。追加や許可の後は Harness で新しい実行を始めるか、再接続します。許可の取り消し、無効化、登録内容の変更は、古い一覧に名前が残っていても次の呼び出し時の再確認で反映されます。開始済みの処理は元に戻りません。

- **初期化に失敗した場合：** `doctor` はローカルファイルとカタログのヘッダーだけを確認し、実際の接続は試しません。該当する提供元を修正または無効化して再試行してください。`remove` は登録のみを削除し、ファイルを残します。

- **回帰テスト：** テストを有効にして CLI とテスト用プログラムをビルド後、プロトコル、提供元、ワークスペースのローカルテストを実行します。有料モデルは不要です。

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

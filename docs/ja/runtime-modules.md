**言語**: [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← ドキュメント索引](README.md)

# 明示的なバイナリモジュールとデバッグ情報

> このページは[英語版ガイド](../runtime-modules.md)を要約したものです。契約の全文、上限、すべての操作は英語版にあります。

`NeverDModules` は、呼び出し元が提供するバイナリファイルとデバッグファイルの、形式に依存しないカタログを管理します。システムファイルも独自にビルドしたモジュールも、同じインターフェースを使います。準備は即時または遅延で行われ、デバッグ ID は厳密に検証され、ゲストへのマッピングはトランザクションとして扱われ、リソースは検証済みの CPU 停止位置で修復できます。C SDK、Python バインディング、JSON Lines CLI は、`buffer` と `linux-kernel` に共通の永続的な実行コンテキストを使います。Windows ドライバーと Ring3 のアダプターは独立しています。

## 入力の宣言と準備

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

[設定スキーマ](../../resources/modules/schema/modules.schema.json)がこのファイルを規定します。明示的な絶対ベースディレクトリが相対パスを解決します。登録ではファイルにアクセスしないため、ファイルは後から提供でき、未知のフィールド、重複した ID、無効なポリシー、過剰な宣言は、ファイルを読む前に失敗します。

`prepareEager()` はすべての即時宣言を 1 回のカタログ更新として準備し、入力が 1 つでも失敗すると、そのバッチは何も公開されません。モジュールの `load` は既定値の `eager` を上書きし、`lookupSymbol(id, name)` は必要になった時点でそのモジュールを準備します。これらの操作はゲストのアドレス空間をマッピングせず、初期化も実行しません。`reviseUnprepared(id, image, optionalDebug)` は、入力が一度も観測を公開していない宣言を修正し、`attachDebug` は既存の観測にデバッグ情報を追加し、`moduleOptionsFromFile(path)` は上限付きの JSON ファイルを読み込んで、その `base_directory`（なければファイルの親ディレクトリ）で相対パスを解決します。

## C SDK とモジュール CLI

[`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h) をインクルードします。`neverd_module_set_t` はプロセス内の不透明な 64 ビット ID で（0 は無効で、再利用されません）、逆コンパイラのセッションも CPU エミュレーションも必要ありません。`neverd_module_set_create_v1` はサイズが正確なバージョン付き構造体を受け取り、`neverd_module_set_from_file` は名前付きの設定を読み込みます。残りの操作（`add_json`、`revise_unprepared_json`、`prepare`、`prepare_eager`、`attach_debug_json`、`inspect_json`、`lookup_symbol_json`、`destroy`）には、すべて `neverd_module_set_` の接頭辞が付きます。失敗時は 0 または NULL と、呼び出し元が所有する UTF-8 の診断（最大 64 KiB）を返し、JSON の結果も呼び出し元の所有で（最大 64 MiB）、どちらも `neverd_free_string` で解放します。同じカタログへの並行操作は busy を報告します。

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

CLI はこれらの関数を呼び出すだけです。`inspect` は入力を準備せずに宣言を報告し、`validate` は即時の入力を準備し、`lookup` は問い合わせたソースだけを準備します。終了コード 0 は成功または検出、1 は無効な設定または操作の失敗、2 は一致なしで成功したクエリを表し、JSON は stdout に、診断は stderr に出力されます。

## ファイルの同一性と寿命

準備では上限付きのソースバイトを読み込んで非公開の読み取り専用コピーを保持するため、解析、遅延したシンボル読み取り、将来の実行が 1 つのスナップショットを共有します。呼び出し元のファイルを置き換えても準備済みの観測は変わらず、コピーは最後の観測とともに削除されます。`ModuleImage` は元のバイト、不変の `BinaryImage`、SHA-256 の識別子、デバッグプロバイダーを提供し、ゲスト、プロセス、セッション、CPU、OS のオブジェクトは所有しません。一方 `ModuleInstance` は実行固有のバインディングを提供します。呼び出し元は操作を直列化する必要があり、ホストのライブラリは実行されず、ファイルもダウンロードされません。

## 明示的なデバッグファイル

`debug.kind` は `pdb`、`dwarf`、`map` のいずれかを選びます。宣言がなければモジュールはイメージのみで、ビルドパスや隣接ファイルは決して検索されません。宣言された付随ファイルが正であり、ほかの形式にフォールバックすることもありません。PDB は共有の PE/PDB ID ローダーを使い、分割 DWARF は付随ファイルへの信頼を保ち、MAP は認証済みの ABI やレイアウトの主張なしに名前だけを提供します。`attachDebug(id, input)` は同じバイナリのスナップショットを共有する新しい観測を公開し、アタッチに失敗しても何も変わりません。`lookupSymbol()` は元のイメージのアドレスとシンボルの種類を返し、暗黙に選んだゲストのアドレスは返さず、曖昧な名前は失敗します。シンボル名やデバッグ情報の存在が、ネイティブ実行を許可することはありません。

## 検査と上限

`inspect()` と `moduleSetJSON()` は遅延入力を実体化せず、パス、ロードポリシー、準備状態、サイズ、ハッシュ、形式、元のベース、CodeView の ID、プロバイダーの機能を報告します。`debug_loaded` はプロバイダーが読み込めたことを意味し、`debug_identity_verified` は現在、一致した PDB にのみ適用されます。既定値はモジュール 256 個、イメージごとに 256 MiB、デバッグファイルごとに 512 MiB、保持するソースバイト合計 1 GiB、クエリごとに 1000000 件のシンボル観測で、`limits` ではスキーマの上限までの有限値を設定でき、設定 JSON は 2 MiB に制限されます。

## 実行モジュールインスタンス

`NeverDEmulationModules` は `ModuleBindings`、`ModuleBinding`、`ModuleInstance` と共有のリソース要求経路を提供し、Windows には依存しません。バインディングは 1 つのリソース、インスタンス ID、ゲスト名、スコープ、アドレス空間、任意のベースと範囲を指定し、宣言してもファイルは読み込まれません。`materialize(batch, builder)` はすべての観測とマッピング計画を準備してから、RAM、インスタンスの状態、エクスポートをまとめて公開し、`adopt(batch, validator)` は環境がすでに所有するマッピングの上に観測を固定できるようにします。既定の OS ローダーはなく、再配置、インポート、特権、実行時データの知識は呼び出し元のビルダーが担います。`lookupSymbol(instance, name)` または `lookupExport` で得たエクスポートのアドレスはメタデータにすぎず、読み取りや実行の権限は与えません。

## リソース要求と公開

`requestModule`、`requestDependency`、`requestAddress` は、バインディングのオーナーごとに保留中の要求を 1 つ作成します。アクセスを覆う、宣言済みで未マッピングの範囲だけがモジュール ID を示し、未知のアドレスはファイル名を推測せずに `UnmappedCandidate` のままになり、完全にマッピング済みのメモリは、保護違反を含めて、欠落モジュールとして再分類されることはありません。`supply(token, batch, builder)` はファイル IO の前にオーナー、バージョン、シーケンスを検証し、提供に失敗すると要求と状態は保たれ、成功するとトークンを一度だけ消費し、マッピング済みのインスタンスが置き換えられることはありません。`resolveModuleRequest` は停止境界でリゾルバを一度だけ実行し、実行の開始、ファイルのダウンロード、ホストのディレクトリ検索は行いません。`ModulePublicationPreparer` と `ModuleMappingFinalizer` はアダプターがメタデータを準備しバッチ全体をリンクできるようにし、`ModuleExport::Forwarded` は環境が解決する外部ターゲットを示し、`AddressSpace::prepareMappings` は一時的な書き込み可能マッピングなしで最終的な権限を公開し、ソース、リンク、パッチの準備に失敗しても何も公開されません。

## 検証済みの CPU リソース停止

`BackendHooks::ResourcePause` は任意で純粋な受け入れポリシーであり、ファイル IO、モジュールの解決、CPU の実行を行ってはなりません。型付きの `ExecutionExitKind::ResourcePause` が後から届いて初めて最終的なバックエンド検証が公開され、`ResourcePause` は障害、アクセス、実際の `ResumePC`、再開の種類、必要な権限マスク全体を記録します。ソフトウェアの Unicorn x64 アダプターは命令フェッチ境界、スカラー整数の MOV/MOVZX/MOVSX/MOVSXD ロード、正確な `REP MOVSB` の反復を受け入れ、それ以外の形は従来の動作のままです。一時停止が保留中の間は CPU の変更とスナップショットが拒否され、`ExecutionSession::acknowledgeResourcePause()` は必須の継続 PC を保持し、次の実行はそれを使わなければなりません。`ExecutionEnvironment::prepareExecution` はアダプターのメタデータを完成させ、`ExecutionEnvironment::prepareCPUEntry` は CPU に入るたびに、コミット済み RAM の OS 側の投影を更新し、`SessionModelHooks` は `Stop`、`Emulate`、`Defer` による独立した OS 受け入れ境界を加えます。

ARM64 の Unicorn では、境界に揃った命令フェッチを再開できます。LDR または LDUR 系の整数ロードは、単一レジスターへの自然境界に揃った読み取りで、ベースレジスターの更新がない場合に再試行できます。

## 一時停止をまたぐ時間ポリシー

`ExecutionBudget::create()` は絶対期限のポリシーを維持し、`createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` は `enterWork()` のスコープを通じて累積の実作業時間を数えるため、停止している間隔は時間を消費しません。命令とイベントのクレジットは保持され、補充されることはありません。これは任意のホストコールバックに対する厳密な実時間の上限ではありません。

## 永続実行 C API

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) は、解析セッションとは独立した 15 個の実行エクスポートを提供します。サイズが正確な `neverd_execution_options_v1` は `struct_size`、有効な `module_set` ハンドル、必須の `configuration_json` を持ち、呼び出し元がそのハンドルを破棄しても、実行はソースの状態を保持します。設定には明示的な `environment` と、任意の `run` 制御および `bindings` があります。`buffer` 種別は OS ローダーなしで、呼び出し元が提供する命令バイトとデータバイトを受け付けます。[`linux-kernel`](../linux-kernel.md) ではカーネル関数やモジュールを実行できます。未知の種別はエラーになります。

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

リージョンは、空でなく、ページ境界に揃った、互いに重ならない RAM の範囲で、メモリ上限の内側にある必要があります。`permissions` には重複しない `r/w/x/u` の文字を指定し、`bytes_hex` は上限付きの先頭部分を初期化します。作成時は初期 RAM をマッピングしますが、何も実行しません。`stop_pc` に到達すると、選択されていれば `stopped` 段階になり、任意の有限呼び出し計画には `stack_base`、`stack_size`、`return_pc` が必要です。

| 操作 | 契約 |
|---|---|
| `create_v1`、`destroy` | 1 つのワークロードを保持または解放する。古い ID や種類の違う ID は失敗する |
| `run_json` | 次のイベントまで実行を進める。失敗したゲストは有効なレポートで、API の失敗は NULL を返す |
| `state_json`、`request_pause` | 実行中でも呼び出せる。一時停止は協調的 |
| `resume` | Paused から Ready へ。実行もクォータの補充も行わない |
| `inspect_json`、`instances_json` | 状態と公開済みインスタンスの停止時スナップショット |
| `declare_binding_json`、`supply_json` | インスタンスを 1 つ宣言するか、保持しているトークンを提供する |
| `invoke_json` | 明示的な ABI で上限付きの呼び出しをインストールする |
| `read_memory`、`write_memory` | 呼び出し元が所有する上限付きバッファ。終了した実行は書き込みを拒否する |
| `lookup_symbol_json` | マッピング済みインスタンスのゲストアドレスを返す。一致なしでも成功 |
| `command_json` | コマンドエンベロープを 1 つ検証し、同じプリミティブを通じてディスパッチする |

すべての操作名には `neverd_execution_` の接頭辞が付きます。入力は呼び出し中は借用され、エラーと JSON の結果は `neverd_free_string` で解放する、呼び出し元所有の文字列です。ほかの並行操作は（呼び出し中の destroy を含めて）busy を返しますが、`state_json` と `request_pause` は busy ガードを使いません。モジュール API でソースを追加しても、ゲストのインスタンスは変わらず、CPU も再開しません。バッファマッパーが受け付けるのは、インポート、再配置、リベース要求を含まない、リンクアドレス固定のイメージだけで、OS の再配置、インポート、モデルのポリシーは、別途登録されるアダプターが担当します。CPU エミュレーションを無効にしてもエクスポートはリンクでき、実行が無効であると報告します（[機能無効ビルドの手順](../testing.md#runtime-module-resources-and-persistent-buffers)を参照）。

## 対話型実行 CLI

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

CLI は、初期の停止スナップショットを含む `created` レコードを 1 つ出力し、その後 stdin の 1 行につき JSON コマンドを 1 つ読み取ります。`--modules` は任意です。各コマンドには空でない `id` と `op` が必要で、応答にはその ID、`schema_version: 1`、`ok: true`、`result` オブジェクトが含まれます。ID は応答の対応付けにだけ使われ、リソース要求のトークンの代わりにはなりません。操作が失敗すると `ok: false` と `error` 文字列を出力し、ワークロードは保持されます。CLI は元のバイト列を `neverd_execution_command_json` に転送するため、受け入れとディスパッチを担うのは SDK だけです。

| `op` | 追加フィールド |
|---|---|
| `state`、`pause`、`resume`、`run`、`inspect`、`instances`、`modules`、`quit` | なし |
| `declare` | `binding`：モジュールインスタンスのオブジェクト 1 つ |
| `supply` | `supply`：保持している `token` と `bindings` のバッチ |
| `invoke` | `invocation`：後述の有限呼び出しオブジェクト |
| `read` | `address`、`size` |
| `write` | `address`、`bytes_hex` |
| `lookup` | `instance_id`、`symbol` |
| `module_add`、`module_revise` | `module`：モジュール C API と同じソース入力 |
| `module_debug` | `module_id`、`debug`：明示的な付随ファイルの記述子 |

直前の応答を受け取ってから、依存するコマンドを送信します。

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

上記の設定では、生の Win64 関数が 2 つの引数を足して 42 を返します。`awaiting_resource` イベントが来たら、ソースを追加または修正し、そのイベントの正確なトークンと明示的なバインディングで `supply` を送り、続けてもう一度 `run` を送ります。

1 回の `run` はワーカーで実行されるため `state` と `pause` は使い続けられ、応答は順不同で届くことがあるので ID で突き合わせます。`quit` または EOF は協調的な一時停止を要求して両方のハンドルを解放し、暗黙の再開や再試行は行いません。終了コード 0 は転送セッションの成功を意味するので、ゲストの結果は `result.state` から読み取ります。起動時または IO のエラーは終了コード 1 で、回復可能なコマンドエラーがあると、セッション終了時の終了コードは 2 になります。

## 共有の実行 JSON プロトコル

C++ の [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) コーデックは `NeverDEmulationWorkload` にあり、永続 C API と CLI に共通のプロトコル境界で、`executionRunOptionsFromJSON` は制御オプションだけをデコードします。

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

時間ポリシーは `active_work` または `absolute_deadline` で、デコードしても予算は作成もリセットもされません。`executionSupplyFromJSON` が受け付けるのは `token` と `bindings` だけで、トークンは `owner`、`version`、`sequence` からなります。`guestInvocationFromJSON` には明示的なエントリとスカラー ABI（`win64`、`linux_kernel_i386`、`linux_kernel_i386_cdecl`（全引数をスタックで渡す）、`sysv_amd64`、`aapcs64`）が必要です。空の `instance_id` は絶対ゲストアドレスを選び、空でなければ `entry` は RVA になり、バッファポインタは `buffer` と任意の `offset` を使います。入力はすべて最大 2 MiB で、未知または重複したフィールド、小数、uint64 のオーバーフローは明示的に失敗し、符号なしフィールドは JSON 整数または 10 進/`0x` 文字列を受け付けます。エンコーダーは `schema_version: 1` を返し、すべての uint64 値を 16 進文字列で書き出します。

i386 カーネルでは、ゲストアドレスと引数の各スロットは 32 ビットです。64 ビット整数を渡すには `{"u64":"0x1234567800000001"}` を指定します。呼び出しオブジェクトで `"return_u64":true` を指定すると、戻り値の 2 ワードを結合します。2 ワードをまとめてスタックに置くために飛ばしたレジスタも、上限の 64 ワードに含まれます。

## 永続ワークロードと環境

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) は、CPU を 1 つ、`ExecutionSession`、予算、モジュールインスタンス表、[`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h) を保持します。環境は正規の OS オブジェクトとフェーズの状態を所有し、CPU を実行するのは実行オブジェクトだけなので、環境はフックの置き換え、別の CPU ループの実行、リソース停止の確認応答をしてはなりません。実行オブジェクトは作成時に段階の一覧と呼び出し元の `PauseStages` を検証し、`StageBoundary` は選択されたときだけ一時停止します。同期的なライフサイクルは次のとおりです。

- `create` は環境を一度だけ初期化し、`Ready` を返します。
- `run` は `Ready` を必要とし、`Paused`、`AwaitingResource`、`Completed`、`Failed` のいずれかのイベントを返します。
- `resume` は `Paused` を `Ready` に変えます。
- `supply(token, bindings)` または成功した `resolve` は、ゲスト命令を実行せずに `AwaitingResource` を `Ready` に変えます。
- `Completed` と `Failed` は、再開、提供、ゲストメモリの変更を拒否します。

ファイル準備の失敗は保留中のアクションと要求を保つので、入力を直しても完了済みの作業は繰り返されません。修復に成功すると停止を確認応答して `ResumePC` から続行し、無効な入力やトークンは再試行のため要求を保ち、回復不能な失敗や予算の枯渇は実行を終了させます。`state` と `requestPause` はスレッドセーフで、それ以外の呼び出しはすべて呼び出し元による直列化が必要です。

## 選択した段階での有限ゲスト呼び出し

`ExecutionRun::invoke(GuestInvocationRequest)` は、選択した段階で一時停止している間に呼び出しを開始し、命令を実行せずに `Ready` を返します。その後は `run`、リソースの提供、ユーザーによる一時停止、`resume` が呼び出しを進めます。要求では、明示的な `IntegerCallingConvention`、ゲストの絶対 `Entry` または `InstanceID` と RVA、スカラー引数、上限付きバッファ、有限の上限を指定し、ファイルアドレスや ABI は推測されません。環境の `planInvocation` は、非公開でマッピング済みの RAM スタックと実行可能なリターン境界を提供し、`beginInvocation` は入れ子のフレームに入り、予約済みのリターンで `finishInvocation` が所有権を復元します。その後、実行オブジェクトは理由 `InvocationComplete` の `Paused` を返し、スカラーの戻り値、バッファ、アカウンティングを保持する `GuestInvocationResult` を添えます。インストール後の失敗、アンバランスなリターン、上限の枯渇、ゲストの終端障害は、古い CPU スナップショットに戻すのではなく、ワークロードを終了させます。

## 検証

`NEVERD_ENABLE_CPU_EMULATION=ON` と `NEVERD_ENABLE_DRIVER_EMULATION=OFF` でビルドすると、独立した CPU 境界を検証できます。`NeverDModuleTests` と `NeverDModuleCAPITests` はファイルリソースと純粋な C 境界を、`NeverDExecutionRunTests`、`NeverDExecutionRunJSONTests`、`NeverDExecutionCAPITests` は再開、有限呼び出し、厳密な JSON の受け入れを、`NeverDExecutionCAPIDisabledTests` と `NeverDExecutionSDKDisabledTests` は無効化ビルドを対象にします。これらの検査は、OS 環境や Ring3 ランタイムを保証するものではありません。

**言語**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← ドキュメント索引](README.md) · [Python SDK](python-plugins.md)

# アーキテクチャプラグインの作り方

ファイル形式、レジスタ、命令の長さ、逆アセンブル表記、LowIR の意味をプラグインで
定義できます。NeverD 本体に新しい CPU を追加する必要はありません。一度登録すれば、
通常のワークベンチでファイルを開き、逆アセンブルを確認し、スペースキーで制御フローグラフ、
F5 で疑似コードを表示できます。

CLI の `neverd arch` は `--plugin` で明示した Python ファイルだけを読み込みます。
プラグインディレクトリの検索やネイティブ実行形式としての読み込みは行いません。
`--list` でも現在のユーザー権限でコードをインポートします。**内容を確認し、
信頼できるプラグインだけを使用してください。**

<!-- i18n-section: examples -->
## 2 つのサンプルを試す

[Release ビルド](../../CONTRIBUTING.md#choose-a-build-profile)で
`NEVERD_BUILD_SHARED=ON` と `NEVERD_ENABLE_PYTHON_PLUGINS=ON` を指定し、
CPython 3.10 以降の開発用ファイルを用意します。ワークベンチには
`NEVERD_BUILD_GUI=ON` も必要です。CLI のみなら `neverd-gui` と `neverd-worker` は省略できます。
出力名が未使用であることを確認し、リポジトリのルートで実行します。インストール済みなら
ビルドを省略し、`nd` と `sdk` を同じ配布物の実行ファイルと Python SDK に合わせます。

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) は `acc` に 41 を入れ、1 を足して戻ります。
[もう一方のサンプル](../../pluginsdk/python/fixtures/architecture_demo.py)は
**パーサー用の合成データであり、CPU の更新ファイルではありません**。
`uc_1fc0` で `rdx = rax - 42` を計算し、結果がゼロかどうかを `uc_zf` に記録します。
ゼロなら `rcx = rax ^ 0x55`、それ以外なら `rcx = rax + 1` です。
演算結果は下位 64 ビットに収まります。戻り値は状態 ABI の完了ステータスで、`rcx` ではありません。

線形の一覧には未使用スロットを含めて 320 件が表示されます。マップされた 2304 バイトのうち
到達可能なのは 72 バイトで、基本ブロックは 3 個、命令はシーケンスワード 2 個を含めて 10 個です。

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## ワークベンチで開く

1. 同じビルドの NeverD で **プラグイン → プラグインマネージャー… → プロセッサーを登録…**
   を選択します。`sdk/python/examples/zenella.py` を選び、パスを確認してから信頼を承認します。
   GUI プロセス用のマニフェストではありません。生成したサンプルがあれば、CLI のレポートも
   別のビューアーも不要です。
2. **ファイル → 開く** で `zen2-demo.bin` を指定します。ヘッダーから
   **Zenella — amd_zen2_ucode** が選択されます。オフセットとエントリは既定値のままにします。
   「関数」で `uc_1fc0` を開き、`0x380` に `mov.q rcx, rax` があることを確認します。
3. 逆アセンブル上で **スペースキー** を押します。`0x390` を含むブロックから
   `0x398` と `0x3a4` に分岐します。**F5** で現在の関数を表示し、片方の経路で 1 を加算し、
   もう一方で `0x55` との XOR を取ることを確認します。グラフも疑似コードも、逆アセンブル文字列
   ではなく検証済みの演算に基づきます。XOR の行にカーソルを置いて **Tab** を押すと
   `0x3a4` の命令に戻ります。
4. `examples/tiny_arch.py` も登録します。`tiny8.bin` を開く際は **Tiny8 — tiny8** を
   手動で選択します。`0x0` は有効な PC です。F5 で `state->acc` が `0x2A` になります。

登録されるのは**ローカルのパス**です。有効なスクリプトはファイルの判別時点から解析プロセスで
実行される場合があり、サンドボックスではありません。無効化や登録解除をしてもファイルは残ります。
変更後は入力を開き直します。プロジェクトの `load.json` にはプラグイン名、ISA ID、ファイル
オフセット、任意の論理エントリのみが保存され、Python のパスは保存されません。別のマシンでは
信頼できるコピーを先に登録してください。オフセットはコンテナの位置、エントリは論理 PC です。
第 2 パッケージなら `0x3a4` をそのまま指定し、オフセットを加えません。

一覧、到達可能な CFG、LowIR、ソースの各ビューを使えます。ネイティブ ABI の仮定、
高速逆コンパイル、アセンブリパッチは適用しません。逆アセンブルのみの ISA では CFG と
疑似コードを生成できません。途中でデコードに失敗した場合、そこまでの一覧と理由を表示し、
欠けた意味は推測しません。移植するのはファイルのマッピング、デコーダー、命令の意味です。
両例とも Binary Ninja のモジュールを使わず、NeverD SDK と Python 標準ライブラリだけを使います。

<!-- i18n-section: authoring -->
## 独自のプロセッサーを書く

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) をリポジトリ直下に `mine.py` としてコピーし、
プラグイン名を `Tiny8` から `TinySub`、ISA ID を `tiny8` から `tiny_sub` に変更します。
減算を追加するには `decode` の `if opcode not in` に続くタプルに `0x21` を加え、
`n = data[1]` の直後に次の 2 行を挿入します。先頭の空白 4 個を残してください。

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

これは `41 - 1` です。`mine.py` を登録し、`tiny-sub.bin` を **TinySub — tiny_sub** で
開きます。CLI と F5 の両方で `state->acc` が `0x28` になるはずです。
あとは形式と命令セットに合わせて `load` と `decode` を書き換えます。
再ビルドも Binary Ninja のインストールも必要ありません。

1. `ArchitecturePlugin` を継承し、`@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`
   を付けます。`architectures` は ID が重複しない `Architecture` のタプルです。複数の ISA を
   1 ファイルに定義できます。逆アセンブルだけならレジスタは省略できます。
   内容で確実に判別できる場合だけ `probe(data)` を実装し、登録済み ID または `None` を返します。
   判別処理がなくても手動で選択できます。
2. `Register(name, offset, size)` はバイトオフセットの昇順で、重ならないように定義します。
   名前は一意でキーワードでない C の識別子、幅は 1、2、4、8 バイトのいずれかです。
   最後のフィールドの末尾が状態領域の終端です。`reg.view(2, 1)` はバイト 1 と 2 だけを操作します。
   上位をクリアする ISA では明示的な拡張を出力します。
3. `load(data, architecture)` は選択したオフセット以降のバイト列と任意の ISA ID を受け取ります。
   コンテナを検査し、曖昧な選択を拒否して
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)` を返します。
   `base` は `code[0]` の論理 PC で、ラベルも論理 PC に対応します。`data` のそのままの部分列なら
   相対位置を `file_offset=...` で指定します。SDK は内容を照合し、入力全体なら 0 と判断します。
   変換済みのコードでは省略します。メタデータは JSON 互換にします。
   `regions=(FileRegion(name, offset, size, kind), ...)` は `data` からの相対位置で
   重複のない範囲を順に記述します。`info` ではコンテナオフセットを加えた絶対位置を表示します。
4. `decode(window, pc)` は現在の範囲内で最大 4096 バイトを受け取り、
   `Instruction(size, text, (op(...), ...))` を返します。呼び出しはアドレス順とは限りません。
   隣接命令には直前の呼び出しではなく PC とマップ済みのバイト列を使います。
   命令のバイト順は ISA に従い、状態領域は常にリトルエンディアンです。
5. `const(value, size)` は符号なしのビット列、`temp(byte_offset, size)` は命令内の一時値です。
   `COND_BR` の直接分岐先は 8 バイト、条件は 1 バイトです。`RETURN` で経路を終了します。
   [演算の規約](../bytecode-profiles.md#semantic-contract)を参照してください。
   長さだけが判明していれば `Instruction(size, text, unsupported=reason)` を返し、
   長さも不明なら `ValueError` を送出します。NOP で代用しません。
6. 既定ではエントリからマップ末尾までを 1 関数とします。複数なら終端を含まない重複のない範囲を
   `functions=(FunctionRange(entry, end, name), ...)` で、外部直接呼び出しの名前を
   `bindings={pc: name}` で指定します。1 つのエントリを選ぶと他の宣言済み関数は名前付きの呼び出し先になります。

SDK は[外部バイトコードプロファイル](../bytecode-profiles.md)とデコーダーを共有します。
NeverD は幅、一時値のデータフロー、分岐先、命令の重なり、呼び出しの束縛を検証します。
到達可能な LowIR ブロックを構築してからレジスタを状態 ABI に変換します。結果はプラグインの
定義に基づくもので、ハードウェアとの一致を保証しません。

<!-- i18n-section: interfaces -->
## ビューとインターフェイス

| 指定 | 内容 |
| --- | --- |
| `--list` | ID、バイト順、逆アセンブルと意味変換の対応状況。入力不要 |
| `--view info` | ファイル領域、マッピング、フィールド、ラベル、関数範囲、メタデータ |
| `--view disasm` | 線形の一覧。既知の長さで未対応なら理由も表示 |
| `--view check` | 到達範囲の検証と集計。実行はしない |
| `--view lowir` | 検証済みの到達可能命令とスカラー演算 |
| `--view cfg` | ABI 変換前の基本ブロックの半開区間と後続の論理 PC |
| `--view xrefs` | 命令 PC ごとの直接分岐と呼び出し。暗黙のフォールスルーは除外 |
| `--view pseudocode`（既定） | レジスタ名を含む閲覧用の HighC。コンパイル用ではない |
| `--view report --json` | 1 回の探索で疑似コード、CFG、直接参照、到達可能な逆アセンブルを取得 |
| `--view highc` / `--view llvmc` | 呼び出し側がバイト領域を用意する C。`--optimize` は `llvmc` のみ |

`--arch ID` で ISA、`--offset N` でコンテナ位置、`--entry PC` で論理エントリを指定します
（10 進または `0x`）。`--entry 0x3a4` は第 2 パッケージのみを選びます。`--json` は構造化出力、
`-o PATH` は新規作成専用です。到達可能な未対応演算があれば復元全体が失敗し、部分的なソースは
出力しません。入力上限は 64 MiB。命令も生成した C も実行しません。C の `LOAD` と `STORE` は
ゲストメモリではなく呼び出し側が提供する**ホストアドレス**を使います。
[状態の意味](../bytecode-profiles.md#semantic-contract)も参照してください。

Python の `plugin.analyze(data, view="report", ...)` は辞書を返します。`list`、`probe`、
`info`、`disasm` は SDK だけで動作します。復元には組み込みホストを使うか、
`neverd_plugin.ffi` の `HostAPI` で `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))` を渡します。
[C API](../../include/neverd/sdk/NeverDCAPIPlugin.h) では `neverd_plugins_load_file` と
`neverd_plugins_init` の後で `neverd_plugins_architecture_json_v1` を呼びます。
`{"schemaVersion":1,"view":"report"}` に必要なら `architecture`、`entry`、`offset`、`optimize` を加えます。
ヌルなら `neverd_last_error` を、それ以外なら JSON の `ok` と `text` または `error` を確認し、
文字列を `neverd_free_string` で解放してプラグインを終了します。

ワークベンチと同じ**ファイルセッション**では、そのセッションでプラグインを読み込んで初期化し、
`{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` を
`neverd_session_set_load_options` に渡して `neverd_session_load` を呼びます。
`neverd_function_disasm_json`、`neverd_cfg_json`、`neverd_decompile` には論理 PC を指定します。
すべての照会が終わるまでプラグインを終了しないでください。

<!-- i18n-section: zenella -->
## Zenella の対応範囲と制限

アダプター [zenella.py](../../pluginsdk/python/examples/zenella.py) は同梱の [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) デコーダー（GPL-3.0-only）を使います。Python SDK では [neverd_zenella](../../pluginsdk/python/neverd_zenella/NOTICE) を `examples` と同じ階層に置きます。登録するのはアダプターだけです。Binary Ninja は不要です。

生成したファイルは **ファイル → 開く** で読み込みます。埋め込みデータではヘッダーのファイルオフセットを指定します。**プラグイン → Zenella** で現在のセッションの読み取り専用レポートを開けます。表はデータとしてマップされ、ファイルを切り替えるとレポートは消えます。

- `amd_zen1_ucode`、`amd_zen2_ucode`：関数一覧で 64 個のパッケージのいずれかを選びます。Space と F5 は前のパッケージへの分岐もたどります。`listing` は ZenUtils のディレクティブと論理マッチレジスター 44 個を表示します。392 バイトの状態にはレジスター 32 個、セグメントベース 16 個とフラグ 2 組があります。条件付き MOVXY、可変シフトと回転は LowIR に変換します。効果が不明な命令、SCL/SCR や外部 ROM への分岐では復元を停止します。
- `amd_prezen_ucode`：K8/K10 の格納済みトライアド（`0x40`）とデコード済みのミラー（`0x15000`）を比較します。Space で分岐とハンドラーを表示します。データ操作の意味が不明なため F5 は使えません。
- `amd_zen5_ucode`：`layout` と `structure` で CPUID、マッチとマスクの表、推定オペランド、NOP 列、終了処理を確認します。`flow` と `flow-detail` は実験的な実行順レポートで、CFG や疑似コードではありません。暗号化された本体は解釈しません。

「プロセッサのオプション」を空にすると既定の配置になります（0x8015 は 31+31 ワードで本体は 0x420、0x8010 は等分位置を探索）。別の仮説を試すには以下の設定で開き直します。CLI ではアーキテクチャ ID とコロンの後に同じ文字列を指定します。合成サンプルで更新をインストールしたり実行したりすることはありません。

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

独自プラグインでは、共通領域の入口は `roots`、格納データは `data_base`、名前付きテキストは `reports` で指定します。`graph_only=True` のとき `transfers` の省略は次へ進み、`()` は停止、ペアは分岐先と次の命令を表します。`configuration` のヒントで `load_configured` が有効になります。

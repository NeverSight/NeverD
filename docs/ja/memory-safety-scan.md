**言語**: [English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← ドキュメント索引](README.md)

# ネイティブのメモリ安全性スキャン

> このページは[英語版ガイド](../memory-safety-scan.md)の要約版です。コマンド、レポートのフィールド、終了コード、対応する ELF ターゲット、上限を掲載しています。Audit の詳細なカウンターと証明規則は英語版を参照してください。

自分が所有する、または評価を許可されたバイナリに対して静的スキャンを実行します。既定では、オブジェクトの寿命、初期化、境界、書式文字列を検査します。

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

macOS のビルドをコピーするときは、`neverd` と対応する `libneverd.dylib` を同じ場所に置きます。CLI は自分のディレクトリから SDK を探すので、コピーした 2 つのファイルはそのまま実行できます。

デスクトップのワークベンチでバイナリを開き、**オプション → 解析 → メモリ安全性スキャン** を選びます。解析器を選んで **スキャン** を押すと、解析器ごとのステータス行にカバレッジが表示されます。検出結果を選ぶと、そのスコープ、証拠、ソースを確認できます。同じ入力と設定なら、CLI とワークベンチは同じレポートを出力します。

## データポインター

`neverd scan binary --data-ptr` は、`neverd.data-ptr-scan` v1 の JSON レポートを標準出力または `-o file` に書き出します。ISA、ABI、ポインター幅、バイトオーダーはネイティブローダーが選びます。PE/COFF と ELF は `.data` を、Mach-O は `__data` を使います。

- `code_references` は、`.data` への読み取り、書き込み、アドレス参照が復元できた個別の命令を数えます。同じオブジェクトを読んで書く命令は 1 回と数えます。`incomplete_functions` は、デコードが不完全、またはリフトされていない命令を含む、訪問済みの関数を数え、それらで復元された参照も集計に含まれます。
- `data_pointers` は、`.data` 内で、フル幅でファイルに裏付けられ、リロケーションの解決先が読み取り可能な非実行データセクション内にあるスロットを数えます。別々のスロットが同じオブジェクトを指すことがあり、格納バイトが同一でも、リロケーションを削除するとこの数は減ることがあります。

コード参照には、発見済みの関数内で復元できるアドレスが必要です。可変なポインターテーブル経由のロード（MIPS や PowerPC の PIC コードにおける GOT ベースのアクセスなど）では最終アドレスが不明になることがあり、ストリップされたイメージでは関数境界が失われることもあります。件数と併せて `functions_scanned` を確認してください。MIPS、RISC-V、PowerPC では、リンク済みの ELF イメージをスキャンしてください。

成功すると 0 を返します。データセクションがない、スキャンがキャンセルされた、メモリ安全性のオプションが非互換、のいずれかでは 1 を返します。SDK からは `neverd_session_data_ptr_scan_json` または Python の `Session.scan_data_pointers()` を使えます。

## レポートの読み方

最上位の `schema` は `neverd.memory-safety-scan`、`schema_version` は `1` です。レポートには、イメージの形式とアーキテクチャ、全体の判定、2 つの解析器のサマリー、グループ化された検出結果の一覧が記録されます。[JSON Schema](../memory-safety-scan-v1.schema.json) を参照してください。

`findings[].observations` の各観測は、`analyzer` を示し、シンボルの出自、到達可能性、証拠を含む完全な `finding` を持ちます。グループは、`property`、ロード済みイメージ上の `location`、解析した `scope` で識別されます。同じ命令上でも、プロパティやスコープが異なれば別のグループになります。

| 解析器の状態 | 意味 |
| --- | --- |
| `completed` | 解析器が一覧化を終えました。個々のプロパティは `UNKNOWN` のままのことがあります。 |
| `disabled` | 呼び出し元がもう一方の解析器を選びました。 |
| `canceled` | キャンセルのチェックポイントで解析器が停止しました。 |
| `unsupported` | 入力または復元したリフト結果では、要求された解析を支えられませんでした。サマリーに理由が入ります。 |
| `budget_exhausted` | リフトまたは解析の上限により、カバレッジが途中で打ち切られました。 |
| `failed` | リクエストまたは解析器が失敗しました。サマリーに診断が入ります。 |

`coverage_complete` は、**選択した** 解析器すべてが予算内で一覧化を終えたことを意味します。`ok` は、少なくとも 1 つの解析器がパスを終えたか、停止前に観測を出したことを意味します。確定した `UNSAFE` の検出が 1 つでもあれば、ほかの解析器が停止していても終了コードは **2** です。そのような検出がなく、結論の出ない観測があるか、選択した解析器が未完了なら、判定は `UNKNOWN`、終了コードは **1** です。それ以外は、選択した静的検査の範囲で `SAFE` となり、終了コードは **0** です。引数、ファイルの読み込み、出力のエラーも **1** を返します。

Audit がメモリパスに達すると、`analyzers.audit.direct_read_initialization` は訪問した直接読み取りを数え、各読み取りはちょうど 1 行に入ります。`outside_or_unresolved` がゼロでない場合、Audit は直前のストアによる読み取り全体の初期化も、ローカルスタックスロットであることも証明できていません。たとえば呼び出し元のストレージや未解決のアドレスです。これは `SAFE` や `coverage_complete: true` と同時に現れることがあり、そのバイトの初期化は未確定のままです。実行時にインデックスが決まる読み取りについては、`analyzers.audit.indexed_read_output` が、そのバイトが読み取り前に書き込まれていたか、関数の出力に届くかを報告します。

## MIPS、PowerPC、RISC-V の ELF

同じ `neverd scan` コマンドが、ELF からアーキテクチャ、バイトオーダー、ABI を読み取ります。CLI、デスクトップのワーカー、SDK でこの選択を共有します。

| ELF ターゲット | リンク済みスタック読み取りの対照サンプル |
| --- | --- |
| MIPS32r2 o32 と MIPS64r2 n64、ビッグエンディアンとリトルエンディアン | `UNSAFE`: 未初期化の読み取りとその関数を特定します。 |
| MIPS64r2 n32、ビッグエンディアンとリトルエンディアン | `UNSAFE`: 64 ビットのスタックレジスタに対する 32 ビット符号付きワードの条件も確認します。 |
| MIPS III o32、ビッグエンディアンとリトルエンディアン | 実行時の MMU 変換を要するアクセスは `UNKNOWN` となり、理由は `unresolved-memory-translation` です。 |
| PowerPC32 と PowerPC64 ELFv1/ELFv2、ビッグエンディアンとリトルエンディアン | `UNSAFE`: 未初期化の読み取りとその関数を特定します。 |
| RISC-V ILP32、LP64、ILP32D、LP64D、リトルエンディアン | `UNSAFE`: 未初期化の読み取りとその関数を特定します。 |

リンク済みの対照サンプルを再構築するには、Clang/LLD 22 と GNU PowerPC64 binutils 2.40 を使って `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld` を実行します。ELFv1 の関数ディスクリプターは GNU ld が提供します。

## ヒープの所有権とデバッグ用の付属ファイル

`malloc` の呼び出しは、`void` 関数であってもポインターを ABI の戻りレジスタに残すことがあります。対応する宣言があれば、スキャンはこのリークと、所有権を呼び出し元に渡す関数とを区別できます。x64 と ARM64 の PE では、PDB の識別情報、そのプロシージャのコード寄与、CodeView の戻り値の型を確認します。外部の Mach-O dSYM では、イメージと付属ファイルでアーキテクチャとビルド UUID が一致している必要があり、マップだけでは名前しか得られません。戻り値の規約を解決できない場合、このパターンについては `UNKNOWN` を報告します。

## 上限と証拠

1 回のスキャンで使うのは、ロード済みイメージ 1 つ、ネイティブのリフト 1 回、プロシージャ間の事実 1 組と、カタログに一致した呼び出し箇所です。各解析器は、通常のパス、ステップ、ループ、呼び出し深度、不動点、ソルバーの予算をそのまま適用し、スキャンはシンボル、カタログ、予算のオプションを受け付けます。CLI の Ctrl-C やワークベンチの **スキャンをキャンセル** は、協調的な停止を要求します。現在のパスは次のチェックポイントの前に終わることがあり、完了済みの作業で得た証拠はレポートに残ります。デスクトップのワーカーは、応答が 8 MiB の転送上限を超えるとエラーを報告します。それより大きなレポートは `neverd scan program -o scan.json` で書き出してください。

スキャンには、ターゲットの実行も Lean のインストールも不要です。バージョン 1 のレポートが示すのは静的な観測だけで、証明書は発行しないため、未解決の証明義務は `UNKNOWN` の判定のままです。[共有された証拠と M3 パイロット（#1675）](https://github.com/NeverSight/NeverD/issues/1675)を参照してください。

## SDK

C では `neverd_session_scan_json(session, NULL)` を呼ぶと既定値で実行できます。解析器を 1 つだけ選ぶには、`neverd_scan_options` をゼロ初期化し、`struct_size` を設定して、`analyzers` に `NEVERD_SCAN_AUDIT` または `NEVERD_SCAN_HUNT` を指定します。カタログや予算を上書きするには、借用した `neverd_safety_options` を `analysis` に渡します。省略可能な `cancel` コールバックとその `context` は、戻るまで借用のままです。JSON は `neverd_free_string` で解放します。Python では `Session.scan(analyzer="both")` が、部分的な結果を含め、同じレポートをマッピングとして返します。[解析の上限と証拠フィールド](memory-safety.md)を参照してください。

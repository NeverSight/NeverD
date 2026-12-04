**言語**: [English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](model-scan.md) | [한국어](../ko/model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](../es/model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← ドキュメント索引](README.md)

# モデルのオフラインセキュリティスキャン

> このページは[英語版ガイド](../model-scan.md)の要約版です。コマンド、レポートのフィールド、終了コード、主な上限、検証済みの GGUF 再構築を掲載しています。形式ごとの詳細と実測結果は英語版を参照してください。

`neverd scan --gguf` は、ローカルの GGUF ファイルまたはローカルのモデルパッケージを調べます。通常ファイルは読み取り専用で開き、証拠を `neverd.model-scan.v1` JSON で報告します。通常の `neverd scan` はネイティブのメモリ安全性解析を選ぶため、モデルの検査には明示的にこのスイッチを付ける必要があります。

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

バイト列に GGUF ヘッダーがあれば、ファイル名は何でも構いません。パッケージのディレクトリを指定すると、そのモデルメンバーと認識された付属ファイルが対象になります。モデルのサブディレクトリだけを含むディレクトリでは、直下の各パッケージが並べ替え順に対象になります。番号付きの GGUF 分割ファイルは 1 つにまとめられ、分割の宣言と照合されます。Safetensors のシャードを指定するとそのファイルと付属ファイルを読むので、シャードの対応関係全体を検証するにはインデックスまたはディレクトリを指定してください。`-o` の出力先は新規ファイルでなければならず、省略すると標準出力に書き出します。

ワークベンチでは **オプション → 解析 → モデルのセキュリティスキャン** を開き、ファイルまたはフォルダーを選んで **スキャン** を押します。証拠の行を選ぶと、その JSON が表示されます。任意のベースライン欄、ページング、キャンセル、レポートのエクスポートは、CLI と同じワーカー操作と C API を使います。詳細設定の JSON 欄には `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'` と同じオプションを指定でき、CLI で明示したスイッチが埋め込みオプションより優先されます。

## レポートの読み方

パッケージ内の相対パスは、どのホストでも UTF-8 と `/` 区切りです。外部の ONNX ファイルに格納されたテンソルは、`members` の項目と同じパスを使います。

| フィールドまたはビュー | 証拠 |
| --- | --- |
| `artifacts` | ソースの識別情報、形式、ファイルサイズ、形式固有のディレクトリ情報。GGUF ではバイトオーダー、バージョン、アライメント、Safetensors ではヘッダーのハッシュを含みます。 |
| `metadata`、`templates` | ファイル上の位置と値のダイジェストを伴う型付き GGUF メタデータ、およびテンプレートのソース、バリアント、長さ、デコード後テキストのハッシュ。テンプレート本文と任意の文字列値は伏せられます。 |
| `tensors` | パッケージ内の相対的な成果物パス、正確なテンソル名、宣言された次元、要素数、ストレージ型、絶対バイトオフセット、ストレージ長。長さが null の場合、その範囲は未検証です。 |
| `declared_architectures`、`named_layer_tensor_counts` | 生成元の宣言と、番号付きテンソル名の構成要素から推定したグループ化。 |
| `graphs` | 明示的な ONNX のグラフと関数のスコープ、演算子、入出力の値名、ポート、イニシャライザーの位置。 |
| `findings`、`coverage_gaps` | ルール、カテゴリ、ソース、証拠、信頼度、レビュー用の文脈。カバレッジの欠落の理由には、不正なメンバー、未対応のストレージ、範囲外へ出るパス、予算の枯渇があります。 |
| `file_bytes`、`bytes_read`、`tensor_payload_bytes_read` | 開いたパッケージメンバーのサイズの合計、リーダーに返したバイト数、重みから読んだバイト数。 |
| `comparison` | 明示的に選んだローカルのベースラインに対する件数とテンソルごとの結果、比較済みとスキップしたバイト数、互換性または予算上の制約。 |

終了コード **0** は、要求された検査がレビュー対象の検出なしで完了したことを示します。**2** は完了したがレビュー対象の検出があったこと、**1** はカバレッジ不足、キャンセル、非互換または不完全なベースライン比較、入力またはコマンドのエラーを表します。ステータス、検出結果、カバレッジはあわせて確認してください。静的なレポートは、モデルの挙動や学習で仕込まれたバックドアについて何も予測しません。

`--model-text` を使うと端末向けの一覧が得られます。`{"search":"attention"}` でテンソルと演算子を検索し、`graph_scope` でグラフを選び、`graph_offset`（グラフの一覧）と `offset`（一致したノードとテンソル）でページを移動します。エクスポートはバックエンドがシリアライズした JSON を書き出し、64 ビットのオフセットを保持します。

## 検査と上限

- **GGUF** は、リトルエンディアンの v2 と、リトルまたはビッグエンディアンの v3 を扱います。型付きメタデータ、入れ子の配列、名前の一意性、アライメント、テンソルの次元、ストレージ長、重なりや切り詰められた範囲を検証し、パディングと末尾データは別々の位置で報告します。参照されないバイトの既定の予算はリクエストあたり 4 MiB で、`--gap-bytes` で調整できます。
- **任意の量子化検査** は、`--scale-bytes` を上限に、検証済みの範囲から Q4_0 と Q8_0 の完全なブロックを読み、スケールがゼロなのに量子化コードが変化している箇所を記録します。既定の予算はゼロです。
- **付属テンプレート** には `chat_template.jinja`、`chat_template.json`、`tokenizer_config.json` が含まれます。これは範囲を限った構文レビューで、スキャナーがレンダラーやモデルのランタイムを呼び出すことはありません。
- **Safetensors** は、ヘッダーの範囲、重複キー、形状、dtype のサイズ、連続したカバレッジ、シャードの対応関係を検証し、独自ローダーやリモートコードを要求する設定を報告します。参照とファイル名はデータとして扱います。
- **ONNX** は protobuf のグラフ、ノード、ポート、イニシャライザー、関数のフィールドを読み、長さ区切りの重みは読み飛ばします。`--onnx-external-data` を指定すると、リーダーは各ローカルファイル、オフセット、長さ、パック形状を検証してから範囲を利用可能にします。一覧化だけでは外部の重みを 1 バイトも読みません。
- **ベースライン比較** は、既定ではテンソル名の完全一致で対応付け、両方のスナップショットに紐づく 1 対 1 のアナリスト指定マッピングも受け付けます。浮動小数点のテンソルは有限値のペア数と有限な絶対差の最大値を報告し、量子化テンソルはシリアライズ済みバイトで比較します。両側の各バイトは既定の 64 MiB の重み予算に 1 回だけ計上され、予算に収まらないテンソルは丸ごとスキップされます。
- **リソースの計測** には、リクエストあたり 64 MiB のメタデータ予算、16 MiB の JSON ヘッダー上限、1 MiB のテンプレート上限、深さ 64 の上限、4 MiB のシリアライズ済みレポート上限があります。既定のページサイズは 32、最大は 512 で、`--model-offset` と `--model-limit` がテンソル、GGUF メタデータ、ONNX ノードの各ビューをページングします。

名前を変更したテンソルを確認するには、次のオプションに現在の `snapshot_id` の値を 2 つ入れます。

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

ZIP チェックポイントは検証され、許可された pickle メンバーだけが、サイズ、処理量、展開率、CRC の検査のもとでデコードされます。pickle の命令、グローバル参照、外部バッファー参照には、オペコードとバイトの位置が付きます。依存関係のビューにはローダー参照、リモート参照、宣言された要件が記録され、検証結果のない署名は `present-unverified` と表示されます。

## 検証済みの GGUF 再構築

単体の GGUF ファイルを選んで **GGUF を再構築…** ボタンを押すか、`--gguf` と一緒に `--rebuild-gguf=NEWFILE` を渡します。必須の JSON フィールド `template_policy` は `keep`、`remove`、`replace` のいずれかです。削除と置換は、既定で埋め込み済みの `tokenizer.chat_template` フィールドを対象とし、`template_key` で名前付きバリアントを選べます。置換では、呼び出し側が渡した UTF-8 の `template_text` がそのまま使われます。

再構築では、理解できる各テンソルをストリームで読み出し、検査済みでアラインされた範囲に書き込み、検証済みの未参照ストレージは破棄して、パディングをゼロで埋めます。その後の 2 回目の解析で、メタデータ、テンソル名、次元、型、オフセット、すべてのペイロードのダイジェストを検査します。公開には、ハードリンクをサポートするファイルシステム上の新しいパスが必要で、入力と出力はそれぞれ 64 GiB が上限です。分割された入力、未対応のストレージ、変更、キャンセル、検証の失敗、監査レコードの過大化があると、公開されません。

C のエントリポイントは `neverd_model_scan_json_v1` と `neverd_model_rebuild_gguf_json_v1` で、どちらも呼び出し側が所有する UTF-8 のレポートを返し、`neverd_free_string` で解放します。ワーカー操作は `model_scan` と `model_rebuild_gguf` です。

各形式の仕様は、[GGUF 仕様](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md)、[GGML のストレージ定義](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py)、[Safetensors 仕様](https://github.com/safetensors/safetensors)、[ONNX のワイヤースキーマ](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3)で管理されています。

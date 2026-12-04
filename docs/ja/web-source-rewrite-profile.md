**言語**: [English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← ドキュメント索引](README.md)

# 元に戻せる JavaScript プリミティブ書き換え

> このページは[英語版ガイド](../web-source-rewrite-profile.md)の要約です。書き出し処理の失敗時の挙動や、検証の細かな点は英語版ガイドにあります。

`javascript-primitive-rewrite-v1` は、明示的に選んだ 1 つのパスを、取得済みの不変なソースに適用します。受け入れの判断はすべて C++ のソースフロントエンド、バインディング解析、プリミティブ評価器、副作用解析が行い、入力は実行されず、外部の JavaScript ランタイムやツールも使いません。

このプロファイルが検証するのは、局所的なプリミティブの置換です。プログラム全体の等価性は示さず、`Function.prototype.toString()` などのソース観測も保ちません。元の名前の復元や、変換後ファイルの実行可否の保証も行いません。取得した元ファイルは変更されず、構造的なソースビューと読みやすさのための復元は別の操作です。

## パスと前提条件

| 選択するパス | 対象となる結果 | 候補の構文 |
| --- | --- | --- |
| `string_recovery` | 厳密なプリミティブ文字列 | 単項式、二項式、タグなしテンプレート式 |
| `constant_folding` | その他の対応するプリミティブ | 単項式、二項式、タグなしテンプレート式 |

元のソースは、明示的に選んだ `script`、`module`、`commonjs` のいずれかのゴールで構文解析でき、完全で上限付きの字句一覧を保持している必要があります。直接 `eval` の可能性や `with` オブジェクト環境があると、パス全体が拒否されます。不明な値、オブジェクトの型変換、呼び出し、getter、例外の可能性、副作用、内部の宣言は、置換の根拠になりません。タグ付きテンプレートは対象外で、候補範囲内のコメントはその置換を拒否させ、それ以外のバイトはそのまま残ります。

最も外側の適格な式が先に選ばれ、その子孫は `covered` として記録されます。拒否された式の内側に、独立して適格な子式が残ることもあります。別のパスの値の種類は `not_selected` です。置換結果は括弧で囲んだ閉じた式で、UTF-16 コード単位は正確にエスケープされます。負のゼロは区別され、NaN と無限大はグローバル参照を使わない算術式で表されます。

候補全体は再度構文解析されます。選択された部分木の外側では、ノードの種類、strict フラグ、属性、子フィールドが元と一致しなければならず、各置換は SameValue のもとで同じプリミティブに評価されなければなりません。これにより自動セミコロン挿入の変化も検出されます。`foo()\n1+2;` は、両方のテキストが構文解析できるというだけでは `foo()\n(3);` にできません。不一致が 1 つでもあれば結果全体が拒否され、候補を保持する前に、厳密な逆適用で元の SHA-256 が再現できなければなりません。

上限は、元・候補・逆変換のそれぞれ 1 MiB、候補レコード 4096 件、計画・適用・検証の合計 8000000 ステップ、セッションごとのキャッシュ 2 件です。予算を超えた場合、候補のバイト列も不完全なパッチ一覧も公開されません。

## メタデータとローカル出力

`source_rewrite_analyze` はソース ID と明示的なパスを受け取ります。`source_rewrite_records` は、受理・拒否・被覆・未選択のレコードを 1 ページあたり最大 512 件返し、識別情報、固定の理由、範囲、ソース全体のハッシュ、検証の限定条件を含みます。置換バイト列とパッチごとのハッシュは非公開で、検証記録はローカルでの評価の証拠であり、生成元を認証する署名ではありません。

`source_rewrite_export` は独立したローカル C API 操作です。解析で得た正確な `export_receipt` が必要で、これはソース ID、解析ゴール、パス、各識別情報、ソース全体のハッシュ、セッションのリビジョンに結び付いており、この操作は MCP と共有ワーカートランスポートには含まれません。書き出しでは、新しい非公開ディレクトリに 3 つの固定ファイルを作ります。

- `original.js`：元のバイト列そのもので、取り消し処理が再構築してハッシュを検証したもの。
- `candidate.js`：検証済みの派生候補。
- `receipt.json`：メタデータ、検証の限定条件、逆変換のためのバイト範囲。

書き込みは排他的で、シンボリックリンクを辿らず、サイズに上限があり、ハッシュを読み戻して確認します。失敗したトランザクションは、自分が作成したファイルだけを削除します。Windows の書き出し処理は Windows Server 2025 x64 で検証されています。[Windows 製品の規約](../web-windows-product.md)を参照してください。

CLI は、まず解析メタデータとその検証記録を表示します。

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

Bun 経路は NeverD の抽出器と、変更不能なデコード済みモジュールのバイト列を使います。既存の source map ディレクティブはバイト単位で保たれた証拠のままで、候補用のマップは生成されません。

## 関連プロファイル

[レキシカル名前変更プロファイル](../web-scope-rename-profile.md)は、この 2 つのパスとその検証記録をそのまま保ちつつ `scope_renaming` を加えます。[真偽値分岐プロファイル](../web-boolean-branches-profile.md)は、証明済みの真偽値オペランドを選びます。文の変換や、より広い制御フローの難読化解除はこれらのプロファイルの対象外です。[エピック受け入れ監査](../web-epic-acceptance.md)に、現時点の基準の網羅状況が記録されています。

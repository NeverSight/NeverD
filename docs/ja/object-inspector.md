**言語**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← ドキュメント索引](README.md)

# オブジェクトインスペクター

> このガイドでは日常の検査と制御された編集を扱います。プロファイル別の対応表、参照仕様、測定結果の詳細は[英語ガイド](../object-inspector.md)を参照してください。

オブジェクトインスペクターは、プログラム解析を始める前にローカル成果物のディスク構造を読み取ります。CLI、バージョン 1 の C API、Qt ワークベンチは、クエリ、フィールド ID、座標、診断、検証ルールを共有します。 (`neverd_object_inspector_json_v1`)

## Unreal Engine の版の証拠

**オブジェクトインスペクター → ヘッダー** でアセットまたは `Build.version` を開きます。Windows モジュールでは **バージョン情報** を選びます。同じ行は CLI とオブジェクトインスペクター C API でも得られます。

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` は[指紋データベース](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json)内の正確な SHA-256 ファイル一致を示します。UE1 と UE2 の対照は `out_of_scope` と印されます。ファイルの一致はそのディレクトリの他ファイルを識別しません。
- `summary.unreal_serialization` はリトルエンディアンのパッケージ版接頭辞について候補系列を列挙します。複数リリースで共有される値、またはソース表が争う値は曖昧なままです。タグだけでは UDK の同一性を確立できません。この読み取り器はアセットの残りを検証しません。
- `summary.unreal_build` は、オブジェクトキーで始まるコンパクトな JSON を含むマニフェスト宣言を記録します。変更リストがゼロなら null になります。PE バージョンページの `summary.unreal_module` は、単一のバージョンリソースにある固定ファイル版とリリース枝を比較します。不一致は衝突です。数値の製品文字列だけでは Unreal を識別できません。

- 装飾名が Unreal シンボル表に載った MSVC のクラス/名前接頭辞で始まるとき、PE のインポート行は `evidence.unreal_symbol` を、エクスポート行は `evidence.unreal_symbols` を持てます。`import_prefix` の一致は、そのモジュールがインポート表経由でそのシンボルを参照することだけを証明します。`export_prefix` の一致は、そのモジュールがその名前を公開することだけを証明します。どちらもストリップ済みバイナリ内の実装位置、ABI、機械語パターンは決めません。

検査器へ表を埋め込むため、CMake を構成する前に固定した `signatures` サブモジュールを初期化します。欠けていたサブモジュールを初期化したあとは再構成します。表がない場合、パッケージとマニフェストの報告は `unreal_database: false` を示し、系列を推論せず格納済みフィールドを残します。これらの読み取り専用結果は ABI を選ばず、関数名も適用しません。

## 成果物を検査する

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

概要には選択した入力で利用できるテーブルが表示されます。`--section` または `--segment` で構造を絞り込み、`--range=KIND:START:SIZE` で格納範囲や参照先を検索し、`--bytes=START:SIZE` で指定した物理バイト範囲を読み取れます。JSON の座標は精度を保つため十六進文字列で表します。

**表示 → レビューツール → オブジェクトインスペクター** を選択します。レイアウトを復元すると、ワークベンチで開いているメインプログラムまたはスクリプトが表示されます。ファイルを切り替えると内容が更新され、プロジェクトを閉じると表示が消えます。プロジェクトを開いている間は、インスペクターだけを別のファイルやフォルダーに切り替えることはできません。非表示のタブを再び開くと、元のテーブルと絞り込み条件が保たれています。レイアウトを復元しても最近使ったファイルが自動的に開くことはありません。

プロジェクトを開いていないときは、単独のオブジェクトファイルまたはフォルダーをタブにドロップします。**コマンドパレット**から **オブジェクトファイルを検査…** または **成果物フォルダーを検査…** を実行することもできます。タブ内にはファイルやフォルダーを選択するボタンはありません。

テーブルを絞り込み、フィールドの検索語を入力して Enter キーを押すか、列見出しを選んで並べ替えます。大文字と小文字を区別せずに比較した名前、または並べ替えに使う数値が等しい行は、主キーが降順でもフィールド ID の辞書順で昇順に並びます。**フィールドの16進表示**はフィールドを格納するバイト、**参照先の16進表示**は参照されるファイルデータを開きます。**逆アセンブル**はワークベンチで開いた入力内の命令位置が一意に決まる場合に利用できます。

通常のフォルダーでは現在の階層だけを表示します。名前で絞り込み、ダブルクリックまたは Enter キーで項目を開きます。**フォルダーに戻る** を選ぶと絞り込み結果に戻ります。アプリケーションバンドル（`.app`）は従来どおり 1 つの成果物として開きます。

**編集可能なフィールドを検索** は現在のページと表示中の各テーブルの先頭ページを調べます。見つからなくても後続のページにある場合があります。

編集する行を右クリックして **値を編集** を選ぶと、その場で編集できます。ダブルクリックするか、行を選んで F2 または Enter を押しても同じです。固定長テキストは印字可能な ASCII 文字を元と同じ文字数だけ入力します。**16 進数で編集** では 2 桁を 1 バイトとし、元のバイト数を保ちます。Enter で確定、Esc で入力をキャンセルします。確定した変更は取り消したり、やり直したりできます。右クリックメニューから **元の値に戻す** を選ぶこともできます。

PE のデータディレクトリの各項目は、4 バイトのアドレス（通常は RVA、証明書テーブルはファイルオフセット）と 4 バイトのサイズで構成されます。たとえば、`00 50 00 00 b0 01 00 00` は RVA が `0x5000`、サイズが `0x1b0`（432 バイト）であることを示します。アドレスまたはサイズをダブルクリックすると、その値だけを編集できます。項目全体を変更するには、編集可能な行を右クリックして **8 バイト全体を編集** を選びます。コピーを開くまで、参照先の範囲は元のファイルのものです。

フィールドの詳細では `−` が元のバイト列、`+` が変更後のバイト列を示します。どちらも記号を含めずに値だけを選択できます。**名前を付けて保存…** で検証済みのコピーを新しいファイルに保存します。元のファイルは上書きされません。タブを非表示にしていても、未保存の変更があれば終了時に確認が表示されます。

構造ツリーは、表示名、英語名、テーブル ID のいずれでも絞り込めます。Mach-O では「動的ライブラリ」、`Dynamic Libraries`、`dylibs` で同じテーブルが見つかります。

フィールドの絞り込みを実行すると、前の結果と詳細が消えます。処理中に条件を変更して再実行した場合は、最後の結果だけが表示されます。詳細ペインには最初に一致したフィールドの情報が表示され、一致するものがなければ空欄のままです。

| 位置 | 意味 |
| --- | --- |
| ファイル | 入力または名前で指定された独立格納メンバーの物理バイト |
| スライス、メンバー | コンテナー内で選択した項目に相対的なオフセット |
| デコード済み | デコード済みメンバーまたはソース表現内のオフセット |
| RVA、VA、VM | PE 相対アドレス、仮想アドレスまたはプロファイル固有の仮想アドレス |
| PC | 選択したバイトコード領域の命令座標 |

ELF のゼロ埋め領域には仮想位置のみがあります。PE 証明書ディレクトリ項目のエンコードと証明書本体にはそれぞれファイル範囲があります。圧縮メンバーは圧縮データの物理格納範囲とデコード後のフィールドオフセットを区別します。Mach-O の異なるスライス内の同じオフセットは、異なるファイル位置に対応します。

## CLI での編集プランと書き出し

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

バージョン 1 のプランは原本の SHA-256 とプロファイルに加え、該当するスライス、EVM コントラクト、ハードフォークに結び付きます。同一幅のフィールド操作は安定した `field` と十六進の `old_bytes`、`new_bytes` を持ちます。`mapped_bytes` 操作は `va` を指定し、既存のバイトオーバーレイのマッピング、再配置チェックを通過する必要があります。

CLI とワーカーは引き続き編集プランのプロトコルを使用します。ワークベンチではフィールドを直接編集します。変更をステージする必要はなく、プランの読み込み、書き出し、プレビューを行うメニューもありません。一時出力を再読込して検証し、原本を保持します。`changes` には再計算が必要な非ゼロの PE チェックサムを含む正確な差分が記録されます。空のバイト保持プランはパディングや末尾データも含めてコピーします。

編集可能な未署名の PE では、オプションヘッダーの `MajorImageVersion` と `MinorImageVersion` に 0～65535 の整数を指定できます。対応するバージョンリソースでは、固定情報の `FileVersion` と `ProductVersion` を `a.b.c.d` 形式で編集できます。各要素の範囲は同じです。同名の文字列は変わりません。

`copy_edit` のある項目は幅を変えずに編集できます。数値は 10 進数または 0x で始まる 16 進数で入力し、ファイルのバイト順で保存します。証明書テーブルがある PE では、コピーの署名が無効になる可能性があるため、保存ごとに確認が必要です。元のファイルと証明書のデータは変わりません。対応するファイルでは **元のファイルと比較** を選べます。

ネイティブ構造の編集対象は、検証済みの未署名 PE と Mach-O のメタデータ、リンカーで除去可能な COFF メタデータセクション、未割り当て ELF ノートです。SBF v0 ノートの書き出しでは旧来の VM イメージ、エントリ、関数、再配置を照合します。EVM コンパイラー JSON のローカル注釈は範囲を限定し、生成時と実行時のバイトコードおよびコミットメントの状態を維持します。

単体 GGUF では `gguf_reconstruction` を明示して `keep`、`remove`、`replace` を選べます。監査結果は変更前後のオフセット、パディング、未参照範囲を示し、書き出し時にはテンソルのメタデータとペイロードのダイジェストを検証します。通常のテンソル一覧はメタデータを読み取ります。JavaScript は既存のオフライン書き換え検証を再利用し、新規ディレクトリへ書き出します。

## 対応範囲と制限

`neverd objdump --capabilities` は、入力の種類、コンテナー、プロファイル、アーキテクチャ、ファイル種別ごとに、検査、抽出、プレビュー、書き込みの対応を表示します。構造編集の範囲は各プロファイルに従います。分割 GGUF、SBF v1–v4 の構造編集は読み取り専用です。

raw 入力には明示的なマップが必要です。アーカイブでは一意な内蔵メンバーを選択し、thin アーカイブの外部参照は一覧で確認できます。APK の DEX や `.app`・対応 IPA の Mach-O を選択して検査できます。パッケージ化 Web は正確な生成元プロファイルと新規書き出しディレクトリを使用します。アンワインドとデバッグ表、dyld キャッシュからの単体書き出し、ファームウェアの外側コンテナー、ネイティブセクション再配置には個別の対応項目があります。

[リリース対応表](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## 検証

Release の検証では実際の Qt ワーカーを使用し、座標、トランザクション書き出し、ローダーの回帰を確認します。macOS ARM64 では 125 件が成功し、18 のプランを Qt と CLI で双方向に再生し、独立リーダーでも照合しました。Windows、Linux、Intel macOS のネイティブ検証は今後の対象です。

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## 応答時間を測定する

固定コーパスは、各 24,000 シンボルの PE、ELF、Mach-O で構成されます。オフスクリーン Qt と実ワーカーで最初のテーブル、定常時の絞り込みレイテンシ、ピーク RSS を測定します。以下のコマンドで再現できます。入力のハッシュと測定履歴は英語の基準データを参照してください。 [応答時間の基準データ](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```

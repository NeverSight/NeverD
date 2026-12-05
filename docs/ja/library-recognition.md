**言語**: [English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← ドキュメント索引](README.md)

# ライブラリ認識とソースビュー

> このページは[英語版ガイド](../library-recognition.md)の要約です。フィクスチャごとの詳細と折りたたみの細かい例外は、英語版ガイドにあります。

ライブラリ特徴パックは、既存の関数や命令に証拠を付け、HighC と LLVMC で読みやすい識別と、元に戻せるソースの折りたたみを提供します。認識によって関数本体が置き換わることも、インライン操作に呼び出し先が加わることも、呼び出しの引数が変わることも、バイナリの書き換えが許可されることもありません。

## サポートするプロファイル

固定された `signatures/features` ツリーには 59 件のルールがあります。カバレッジ表（`signatures/features/COVERAGE.md`）、マニフェスト、アーカイブ済みのコンパイラー出力に、ソースの出所、ハッシュ、ツールセット、構成が記録されています。

| プロファイル | 操作（ルール数） |
| --- | --- |
| libc++ `cc7be199`、Clang 22.1.6、arm64 Mach-O、C++17、O2 | `basic_string<char/wchar_t>` と `vector<uint32_t/uint64_t>` の size、empty、data、capacity（16 件） |
| MSVC STL 14.44.35207、x64 PE/COFF、`/MT`、C++17、O2 | 同じ文字列と vector のアクセサー（16 件） |
| MSVC プロファイル上の ATL/MFC 文字列、`StrTraitATL<ChTraitsCRT>` | 構築、コピー、代入、GetBuffer、ReleaseBuffer（関数全体のバイトルール 10 件）／length、empty、data（式ルール 6 件） |
| MSVC プロファイル上の ATL COM、`CComPtr<IUnknown>` | 構築、コピー、代入、解放、破棄（6 件） |
| musl 1.2.5、Clang 22.1.6、x64 ELF | memcpy、memmove、memset、memcmp、strlen（関数全体のバイトルール 5 件） |

どのルールにも独立した証拠が必要です。STL と ATL/MFC 文字列ではメンバーシンボルまたは認証済みのレシーバー型に加えてレイアウトとデータフロー、COM ではレシーバーの識別に加えて仮想関数スロット、ガード、ストア、AddRef/Release の順序、libc では完全に検証されたバイトパターンが求められます。CString と libc のルールが主張するのは、関数全体のカバレッジだけです。

C++ のコンストラクター、デストラクター、代入の一般的な名前だけでは、どのライブラリかは決まりません。ソースのリビジョンが示すのはルールの出所であり、対象のビルドに使われたバージョンではありません。別のレイアウト、アロケーターやトレイツ、`vector<bool>`、デバッグ構成や強化構成、他のアーキテクチャ、LTO、独立したレシーバー識別のないシンボル除去済みの類似コードは、未分類のままです。

## 読み込みと確認

特徴ファイルを 1 つ指定するか、シグネチャツリーから自動選択します。

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` は `schema_version:1` と C ソースページの配列を返します。`--func` と既定の C 言語（`--llvm` は任意）が必要で、`--no-opt` や仮想化解除とは併用できません。上限はページごとに 2 MiB、関数ごとに 32 MiB、CLI の JSON 結果は 64 MiB で、超えるとエラーになります。

ワークベンチでバイナリを開き、**ファイル → ファイルの読み込み → FLIRT シグネチャファイル...** を選んで、`.json` の特徴パックまたは `.pat` ファイルを指定します。C と LLVMC のペインでは **ライブラリコードを折りたたむ** をオンにすると、認識された各ライブラリ操作が 1 行の要約で表示されます。要約をクリックするか、テンキーの + を押すと、元のソースに戻ります。コピーとエクスポートでは常に完全なソースが使われます。別のパックを読み込むと解析と折りたたみの状態は無効になり、拒否されたパックでは直前の有効なスナップショットが保たれます。

## 識別とマッピングの規約

セッションは、生の名前、リンケージ名、表示名、出力される C 識別子を別々に保持します。優先順位はユーザー名が最上位で、次にデバッグ情報、シンボル、インポート/エクスポート、リンカーの MAP データです。関数全体に一意に一致した結果が表示名になるのは、権威ある名前がないときだけです。認識は STL の型ライブラリを生成しないため、PDB 情報を使ったビューが `vector` や `basic_string` などの外部レコード型を参照していても、そのビューだけではコンパイルできません。

`neverd_resolve_addr` は、省略可能な `display_name`、`linkage_name`、名前と表示名の由来、`recognition_state`、`library_annotations` を返します。関数リスト、相互参照、コールグラフ、ソースページはこの識別を共有します。解析前の問い合わせは「一致なし」ではなく `pending` を返します。

`neverd_ir_view_json` は C ページに `function_identity` と `library_regions` を加えます。リージョンは、スコープ（`whole-function`、`inline-expression`、`inline-region`、`call-site`）、元の出現箇所、ルール/プロファイル/証拠のハッシュ、UTF-8 のバイト範囲を持ちます。呼び出し箇所のリージョンは、元の `callee` アドレスと `callee_identity` も持ちます。C ABI の構造体は変わらず、既存のクライアントはこれらの省略可能なフィールドを無視できます。[ワーカープロトコル](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping)を参照してください。

認識と折りたたみの可否は別の結果です。折りたたむには、保持される出現箇所のすべてが出力済みのソースに完全に対応づけられている必要があり、範囲を公開する前に、マーク付きの出力が通常の C とバイト単位で一致しなければなりません。削除された観測や曖昧な観測は不明のままで、重なるリージョンは展開されたままです。ただし、証明済みの包含する操作が入れ子の折りたたみを持つ場合は除きます。例外処理は保証の対象外です。不明なクリーンアップ先、不完全なメタデータ、未対応の例外パスでは、COM ポリシーを証明できません。

## 検証

[テストガイド](testing.md)の手順で `NeverDLibraryRecognitionTests` と `NeverDSessionCAPITests` をビルドして実行します。これらは特徴リポジトリの元のコンパイラー出力を使い、5 つのプロファイルすべて、惜しい不一致、競合、命名の優先順位、元に戻せるソースの対応づけを対象にします。[利用側レシート](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md)には、テストしたエンジンのリビジョン、正確な件数、ベースラインの失敗、スキップした範囲が記録されています。プロファイルのマトリクスが通っても、リポジトリ全体のテスト集計が緑であることや、未テストのランタイム構成のサポートを意味するわけではありません。

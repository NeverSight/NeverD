**言語**: [English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← ドキュメント索引](README.md)

# シグネチャの自動選択

> このページは[英語版ガイド](../signature-selection.md)の要約です。選択の手順、根拠の表、レポートのフィールド、テストの入口を収録しています。同梱ライブラリごとの判断理由は英語版ガイドにあります。

`neverd sigs INPUT --auto --sig-base signatures` は、キャッシュエントリを開く、解析する、マップするより前に、パターンファイルを選びます。SDK と GUI も同じ `SignatureDB` の選択を使います。`--sig-file` と `--sig-dir` を明示した読み込みは、呼び出し側が選んだ内容のままです。ディレクトリの選択は、通常の `.pat` と NeverD の `.npat` パターンを対象とし、両者はライブラリ名の語幹と番号付きパートを共有します。`.npat` には明示的なコンテキスト制約が含まれており、古いリーダーはこのファイルを無視して通常のパックだけを使います。

ワークベンチは、有効にしない限りファイルを開いても付属シグネチャを適用しません。有効時は実行ファイル横の `signature/` を優先し、そこにある壊れたシンボリックリンクは欠落とみなします。見つからない場合は `NEVERD_SIGNATURE_DIR`、証明書で署名された macOS 版に限り続いてユーザーデータディレクトリ（macOS では `~/Library/Application Support/NeverD/signature`、存在すれば `/Library/Application Support/NeverD/signature`）を試します。CLI の `--auto` も `neverd` 横の `signature/` と従来の `signatures/` の後で同じフォールバックを使い、`--sig-base` が検索を上書きします。フォールバック先には `pe`、`elf`、`macho`、`features` が必要です。macOS の配布物はシグネチャツリーを同梱しません。`neverd sigs --fetch` は NeverSight/NeverD の GitHub Releases を照会し、日次 nightly のプレリリースを含む最新の `*-signatures.tar.xz` を取得します。そのリリースが公開していれば `SHA256SUMS` を照合し、プログラムまたは `.app` と同じ階層の `signature/` に保存します。証明書で署名された macOS 版のみ、ユーザーの Application Support を使用します。ワークベンチもローカルツリーが無いときに同じダウンロードを提案します。`NEVERD_SIGNATURE_URL` と `NEVERD_SIGNATURE_TAG` は特定のアーカイブを固定します。`NEVERD_SIGNATURE_SUMS_URL`、`NEVERD_SIGNATURE_SHA256`、`NEVERD_SIGNATURE_RELEASES_API_URL` はテスト向けにチェックサム一覧とリリース照会を上書きします。リリース一覧を読めないときは `v<version>` リリースの `neverd-<version>-signatures.tar.xz` に戻ります。オフラインでは同じディレクトリへ自分で展開できます。認識された Linux カーネルには `linux-kernel` を使います。圧縮された x86 ブートイメージは先に展開してください。

## 選択の手順

1. イメージ形式、アーキテクチャ、ポインタ幅から、既存の `pe`、`elf`、`macho` のツリーディレクトリを選びます。
2. `loader/ImageProfile` は、ローダーが保持済みのメタデータから、宣言されたオペレーティングシステム、実行ドメイン、C ランタイムを分類します。`sigs/SignatureScopes.def` は、レビュー済みの同梱ライブラリを記述します。ファイルをスキップするのは、既知のイメージ次元がそのファイルに記録された範囲と矛盾する場合だけです。
3. チェックサムが有効な PE の Rich ヘッダーは、既存の `vs<year>` リリースのファイルを選びます。そのリリースがなければ、プラットフォームに適合する候補が残ります。ライブラリのパートは、そのライブラリの選択結果を共有します。

| イメージ | 使う根拠 |
| --- | --- |
| Windows ユーザープログラム | GUI/コンソールサブシステム、またはユーザーランタイムのインポート |
| Windows カーネル/ドライバー | Native サブシステムとシステムイメージフラグ、またはカーネルプロバイダーのインポート |
| Windows CE / UEFI | それぞれ固有の PE サブシステム |
| Android ネイティブイメージ | Android 識別ノート、または正確な Android リンカーのパス |
| Linux / FreeBSD | 明示的な OS ABI、GNU/FreeBSD ABI ノート、または認識できるランタイム |
| glibc / musl | 認識できるインタープリター。glibc は `libc.so.6` でも特定できる |
| Linux カーネルモジュール | モジュール記述子と終端された `vermagic` レコードを持つ ELF 再配置可能オブジェクト |
| macOS / iOS / シミュレーター | Mach-O のビルドプラットフォーム、またはサポート対象の旧式の最小バージョンコマンド |
| Apple カーネル拡張 | Mach-O の `MH_KEXT_BUNDLE` ファイルタイプ |

## 分類の限界

- PE の Native サブシステムだけではドライバーとネイティブのユーザープロセスを区別できず、System V ELF だけでは Linux、glibc、ユーザーモードのいずれも確定しません。そのため、通常のオブジェクト、マークのない静的イメージ、ストリップ済みカーネルは不明のまま残ることがあります。メタデータが矛盾する場合は、候補をすべて残します。
- ファイル名やアドレスのヒューリスティックは、プラットフォームの根拠になりません。分類が表すのはビルドターゲットであり、現在の CPU 特権レベルの証明にも、実行の許可にもなりません。`user`/`kernel` は x86 で想定する ring 3/ring 0 の区別に対応し、ARM には ring という用語を当てはめません。
- WDK と Windows SDK のパックは、プラットフォーム固有のコードと共通ヘルパーを併せ持ち、WDK にはユーザーモードのライブラリも含まれます。このため集約ファイルにはカーネル/ユーザーによる除外がありません。共通の MSVC、Intel math、Watcom、libgcc のヘルパーは、イメージが別のコンパイラを使う、またはカーネルであるというだけでは除外されません。
- GCC/Clang のプロデューサー文字列は、静的リンクされた各ライブラリのバージョンまでは特定しないため、正確なランタイムリリースを選ぶことはありません。未知のライブラリ名は選択対象に残ります。スコープを追加するには、ファイル名の接頭辞ではなく、その同梱ライブラリの実際の内容をレビューする必要があります。
- Linux と Android は同じカーネルファミリーです。ランタイムの根拠で bionic、glibc、musl のパックを分け、共通の libgcc ヘルパーは選択対象に残ります。Linux ABI ノートだけでは、イメージがどのユーザー環境を使うかは分かりません。

選択は[シグネチャの品質と性能の取り決め（英語）](../signature-quality.md)の一部です。新しいパックには、レコードを増やすだけでなく、実測した正味のカバレッジ、最終名の正確さ、実行時間とメモリの比較が必要です。

## レポート

`neverd info INPUT --json` は `target_profile` を報告し、根拠、矛盾、使える Visual Studio の年を含みます。テキスト表示ではシステム、ドメイン、ランタイムを示します。自動読み込みの後は、セッションのヘッダー JSON が `signature_selection` も報告し、利用可能、選択済み、スキップしたファイル数を示します。テキストの `sigs` コマンドも同じ数を表示し、その JSON のマッチ配列の契約は変わりません。読み込みに失敗しても、以前のデータベースとその選択統計は保持されます。手動での変更が成功すると、統計はクリアされます。

## テスト

`NeverDSignatureTests` は、未知または矛盾する入力、WDK が混在する内容、分割パック、利用できない MSVC リリース、独自の名前、Linux モジュールのメタデータ、実際の PE/ELF/Mach-O ヘッダーリーダーを対象とします。意図的に壊した除外対象のパターンで、選択がパターンの I/O より前に行われることを証明しています。不正または重複した `PT_INTERP` レコードは、ELF ローダーで失敗します。`NeverDSessionSignatureProfileTests` は、実際の PE ヘッダーから自動選択、JSON レポート、手動読み込みによるリセットまでを、公開 SDK 経由で検証します。

形式の参考資料：[Microsoft PE 仕様](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)、[Linux のモジュールリーダー](https://github.com/torvalds/linux/blob/master/kernel/module/main.c)、[Apple Mach-O の宣言](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h)。

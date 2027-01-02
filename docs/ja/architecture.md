**言語**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← ドキュメント索引](README.md)

# NeverD アーキテクチャ

このガイドは NeverD が所有するコードを整理する。バイナリがエンジンをどう流れるか、各判断をどのコンポーネントが担うか、どこを変更するかを示す。LLVM、Capstone、Unicorn はそれぞれのアーキテクチャを保つ。個々の命令、フォーマット、バックエンドの詳細な契約は[アーキテクチャの詳細](architecture-details.md)にある。

<a id="contents"></a>
<!-- i18n-section: contents -->
## 目次

- [システム境界](#system-boundary)
- [IR 表現と経路](#ir-representations-and-routes)
- [コンポーネントマップ](#component-map)
- [厳密リフト契約](#strict-lifting-contract)
- [フォーマットと ISA の所有権](#format-and-isa-ownership)
- [対応範囲とテスト深度](#support-and-test-depth)
- [編集箇所](#where-to-edit)
- [ディレクトリ構成](#directory-layout)
- [ソースとオブジェクトの置換](#source-and-object-replacement)
- [CPU 実行](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## システム境界

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

すべてのクライアントは `include/neverd/sdk/NeverDCAPI.h` の公開 C API からエンジンに入る。`tools/neverd` の CLI はコマンドを解析し、`neverd_session_t` を作る。エンジン状態は `lib/sdk/capi/SessionImpl.h` にある。`neverd_session_load` がローダを選び `BinaryImage` を構築し、IR 操作は必要に応じて `lib/pipeline/Pipeline.cpp` を実行する。`neverd` 実行ファイルは `neverd_shared` にリンクし、コンポーネントアーカイブと、その LLVM および Capstone 依存を非公開に保つ。

Qt ワークベンチはプロジェクトの書き込みと閲覧を 1 つの `neverd-worker` に送り、ソース、IR、グラフの読み取りは最大 2 つの使い捨て読み取り専用ワーカーで行う。すべてのワーカーは同じ C API を使うため、この分割は別系統のエンジンセマンティクスを加えない。[デスクトップワークベンチ](gui.md)を参照。

ビルド時の方針は実行ファイル境界に置く。

- `cmake/NeverDMimalloc.cmake` がプロセスアロケータを選ぶ。`libneverd`、プラグイン、コンポーネントアーカイブはホストのアロケータを使い、SDK を組み込むアプリケーションは独自のアロケータを維持する。
- `cmake/NeverDPerformance.cmake` が高速化プロバイダを担う。コンポーネントは `neverd_task_scheduler` を通じて共有 oneTBB スケジューラを使う。
- `cmake/NeverDForks.cmake` は各ビルドの前に `scripts/build.py` 経由で NeverSight 依存のブランチを解決し、コンパイル用に 1 つのソーススナップショットを固定する。

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## IR 表現と経路

| 段階 | 目的 | 所有者 |
|-------|---------|-------|
| **LowIR** | アーキテクチャ中立の `NdOp` 操作、基本ブロック、CFG、ジャンプテーブル | `lib/ir/low` |
| **MedIR** | 型、呼び出し規約、メモリとスタックのモデル、フラグ、SSA に近いデータフロー | `lib/ir/med` |
| **HighIR** | 読みやすい C 向けの構造化式と制御フロー | `lib/ir/high` |
| **LLVM IR** | 最適化、LLVM 由来の C、コード生成、バイナリ書き換え | `lib/backend/llvm` |

`LowIR -> MedIR` は共有である。その後の経路はコマンドによって変わる。

- 既定のデコンパイルは `MedIR -> HighIR -> C` を使い、`lib/backend/c/HighC` が出力する。
- `lift`、`decompile --llvm`、`patch` は `MedIR -> LLVM IR` を使い、HighIR を飛ばす。`lib/backend/c/LLVMC` は LLVM IR から C を出力する。
- `neverd fast-decompile` は `lib/fast` の別経路である。ローダ、デコーダ、リフターは再利用するが、MedIR も HighIR も作らない。出力は読むためだけにある。
- 実験的な[インタプリタのソース復元](interpreter-recovery.md)段階は、MedIR の前に厳密リフト済み LowIR を特化する。その証拠はネイティブ命令およびパッチ証明書から分離したままにする。

翻訳の検索処理は、受け取った文字列を可変長引数呼び出しの書式文字列として渡すことがあります。ソースの仮引数を復元する際は、インポートした関数でメッセージを表す引数の役割をその文字列に適用します。置換用引数の型を別に推論するのは、直接の呼び出し元が渡す読み取り専用の書式が一致し、矛盾する使い方がない場合に、該当する呼び出し箇所に限られます。専用のスタックスロットに退避した値の用途は元の引数に帰属しますが、記憶領域の所有権は移りません。これらの観測でネイティブ ABI が確定したり、可変長引数の宣言が変わったりすることはありません。

呼び出し側が下位バイトを拡張していない可能性がある場合、HighIR は通常、関数の入口で整数昇格後の型を維持します。エクスポートされていない x86-64 ELF 関数では、下位バイトだけの等値判定があり、直接呼び出しで渡される異なる実引数が同じ方法で拡張されていれば、ソース上の仮引数の型を絞り込めます。1 バイトのローカル変数が、符号拡張またはゼロ拡張したロード結果を保持する幅の広いローカル変数の値を写している場合もあります。比較で後者を代わりに参照できるのは、生存性を完全に確認できたときだけです。元のメモリ読み出しは残り、新たな読み出しは発生しません。

`PipelineOptions::allowsAnalysisRecovery` は表示用の復元とバイナリ出力を分ける。表示経路は暫定本体を残してよく、LowIR、MedIR、HighIR はそれを `AnalysisOnly` として印を付ける。パッチ、LLVM リフト、インタプリタ特化は厳密のままなので、表示が成功してもパッチやネイティブ例外処理の対象にはならない。

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## コンポーネントマップ

各コンポーネントは `add_neverd_component_library` が作る静的アーカイブである。公開ヘッダは `include/neverd` 配下でこれらのディレクトリを反映する。

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### コアパイプライン

| ディレクトリ | 責務 |
|-----------|----------------|
| `lib/loader` | フォーマット検出、PE/COFF、ELF、Mach-O の読み込み、`BinaryImage` と関数発見 |
| `lib/decode` | Capstone およびネイティブデコード、リフターへのディスパッチ |
| `lib/lift` | 各 ISA の手書き命令セマンティクス |
| `lib/ir` | 共通型、LowIR、MedIR、HighIR、イントリンシック |
| `lib/pipeline` | 関数検出とすべての IR 経路のオーケストレーション |
| `lib/backend/c` | HighC と LLVMC のレンダリング、および C++、Rust、Go の綴り |
| `lib/backend/llvm` | MedIR から LLVM へのロワリング |
| `lib/backend/codegen` | コード生成、PE/ELF/Mach-O のパッチとインプレース書き換え |
| `lib/pass` | LLVM IR の変換、単純化、難読化パス |
| `lib/fast` | 高速デコンパイルの値モデルとプリンタ |
| `lib/sdk` | 公開 C ABI、セッション、照会、永続化、プラグイン。エンジンを `libneverd` に集約 |
| `lib/support` | 共有ヘルパと SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### 型、シンボル、ライブラリ

| ディレクトリ | 責務 |
|-----------|----------------|
| `lib/debug` | DWARF、PDB、リンカマップのデバッグ情報 |
| `lib/types` | ローカル型ライブラリ、PDB 型の取り込み、型のレンダリング |
| `lib/sigs` | シグネチャ解析、データベース、照合 |
| `lib/libc` | C ライブラリルーチンの呼び出しモデル |

[ローカル型の境界](../architecture-details.md#local-types-boundary)、[Microsoft Windows の型ライブラリ](../microsoft-windows-types.md)、[再現可能な型ライブラリ日付](../type-generation-reproducibility.md)を参照。

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### 解析と証明

| ディレクトリ | 責務 |
|-----------|----------------|
| `lib/analysis/core` | 共有解析、有限ドメイン、証明のオーケストレーション |
| `lib/analysis/llvm` | LLVM の取り込み、スカラー等価、ループ復元 |
| `lib/analysis/arch` | ISA 固有の復元アダプタ。ネイティブインタプリタ復元は x64 のみ実装 |
| `lib/analysis/bytecode` | JVM、Lua、Python を含む外部バイトコードの検証とロワリング |
| `lib/symbolic` | 記号実行、有界パス探索、MBA 単純化 |
| `lib/solver` | ビットベクトル符号化と SAT 求解。任意の Z3 バックエンドを含む |
| `lib/concolic` | リプレイ付きのコンコリック分岐反転 |
| `lib/safety` | ヒープ寿命監査とコピーオーバーフロー探索 |
| `lib/diff` | 構造的バイナリ比較 |

結論の出ないソルバ結果は書き換えを許可しない。[ビットベクトル証明バックエンド](solver.md)を参照。

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### 実行とその他の入力

| ディレクトリ | 責務 |
|-----------|----------------|
| `lib/emulation` | 任意の CPU 実行とゲスト OS モデル |
| `lib/translate` | 実験的な x86-64 から AArch64 への翻訳 |
| `lib/modules` | 呼び出し側が宣言するランタイムモジュール |
| `lib/unpack` | パック済み実行ファイルの復元 |
| `lib/patch` | 対話的なバイトパッチ、アセンブル、エクスポート |
| `lib/evm` | EVM 解析と出力 |
| `lib/sbf` | Solana SBF 解析と出力 |
| `lib/dalvik` | 共有 DEX デコードと有界実行 |
| `lib/model` | オフラインモデル走査 |
| `lib/web` | オフライン Web 成果物解析 |
| `lib/plugin` | プロセスプラグインホスト |
| `lib/tools` | プラグインホスト上のツール呼び出し |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## 厳密リフト契約

デコーダとリフターは厳密モードで動作を始める。命令はデコードできてもリフターがない場合、リフターはそのアドレス、ニーモニック、オペランドとともに `UnliftedInstruction` を投げる。そうした命令を飛ばしたり、推測したり、`NOP` で置き換えたりせず、続行のためだけに例外を捕捉しない。不正なエンコーディングは厳密リフトが無効でもデコードに失敗する。

検査用に、`decompile --func` とワークベンチは拒否された命令の周囲に部分的な C 表示を残し、そのアドレスに印を付ける。長さが不明ならその経路だけを止める。この表示は再コンパイルできず、`--check-all`、ユニット全体の出力、ネイティブリフトは拒否を報告し続ける。

関数として受け入れるには、デコード済み命令と制御フローの証拠が要る。アンワインドメタデータの欠如はエントリを否定せず、コードを受け入れても例外を書き換える権限は生じない。

拒否を直す手順は次のとおり。

1. そのアーキテクチャの最小 fixture で再現する。
2. `lib/lift/<ISA>` にセマンティクスを加える。
3. `unittests/lift` で LowIR の形を確認する。
4. 命令に観測できる振る舞いがあるときは、`unittests/semantic` に Unicorn ラウンドトリップを加える。

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## フォーマットと ISA の所有権

読み込みと書き換えは分かれている。

| フォーマット | 読み込みと入力リロケーション | パッチと出力リロケーション |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

リフターは X86、AArch64、ARM、MIPS、RISCV、PowerPC、SPARC、Xtensa、AVR、M68K、SPU 向けに `lib/lift/<ISA>` にあり、宣言は `include/neverd/lift` にある。ターゲット固有の LLVM 出力は `lib/backend/llvm/<ISA>`、コード生成は `lib/backend/codegen/<ISA>` にある。

共有パス向けの新しいターゲット固有規則は、インラインのアーキテクチャ判定ではなく、ターゲット別の表に置く。

- ISA の事実は `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp` の `TargetRegInfo` 特性である。
- 呼び出し規約の規則は `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp` の `CallArgumentConvention` エントリで、`MedCallConvention.cpp` に登録する。
- 戻らない関数は `include/neverd/libc` 配下でランタイムごとに列挙する。

他のターゲットには独自のガイドがある。[MIPS 解析](mips.md)、[RISC-V と PowerPC](riscv-powerpc.md)、[SPARC](../sparc.md)、[Xtensa](../xtensa.md)、[AVR](../avr.md)、[Game Boy Advance](../game-boy-advance.md)、[16 ビット NE](../ne.md)、[EVM デコンパイル](evm.md)、[Solana SBF デコンパイル](sbf.md)を参照。マネージド入力とバイトコード入力にも独自のガイドがあります。[Java 成果物の復元](jvm-recovery.md)、[Python 成果物の復元](python-recovery.md)、[Lua ソース復元](lua-recovery.md)、[WebAssembly](../wasm.md)、[.NET アセンブリ](../cil.md)を参照。Motorola 68000 の契約とその他の命令規則は[アーキテクチャの詳細](architecture-details.md#motorola-68000)にある。あわせて [Cell SPU](architecture-details.md#cell-spu) を参照。利用者向けの命令と IR の説明は[命令リファレンス](../instruction-reference.md)と[IR リファレンス](../ir-reference.md)にある。問い合わせの所有と現在の制限は[x87 の意味契約](../x87-semantics.md)を参照。

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## 対応範囲とテスト深度

README の対応行列の各セルは実装済みだが、どのセルもすべてのオペコード、ABI の境界事例、ツールチェーンを網羅してはいない。`unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` は 12 セルすべての書き換えバックエンドを扱う。統合の深さは次のように異なる。

| フォーマット | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | リンク済み fixture | バックエンドグリッド | リンク済み fixture | リンク済み Thumb fixture |
| ELF | リンク済み fixture + ラウンドトリップ | オブジェクトパイプライン + ラウンドトリップ | リンク済み fixture + ラウンドトリップ | リンク済み fixture + ラウンドトリップ |
| Mach-O | リンク済み fixture\* | PIC/no-PIC オブジェクトパイプライン\* | リンク済み fixture\* | バックエンドグリッド |

- **リンク済み fixture**: リンク済み実行ファイルがローダ、パイプライン、パッチを通る。
- **オブジェクトパイプライン**: 再配置可能オブジェクトが読み込み、すべての IR 段階、デコンパイルを通る。リンクも、パッチ済みバイナリの実行もしない。
- **バックエンドグリッド**: 代表的な IR が書き換えコード生成器を通り、Unicorn で比較される。そのフォーマットのローダは通さない。
- `*`: Mach-O fixture はターゲット向けホストツールチェーンが要る。現行 macOS は i386 実行ファイルをリンクできないため、i386 は thin オブジェクトを使う。

コマンドは[テストガイド](testing.md)を参照。

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## 編集箇所

| 変更 | 着手箇所 | 検証 |
|--------|------------|-------------|
| 命令の追加または修正 | `lib/lift/<ISA>`。ディスパッチが変わる場合は公開リフターヘッダ | `unittests/lift` と `unittests/semantic` のラウンドトリップ |
| `NdOp` の追加 | `include/neverd/ir/NdOps.h`、続けてその操作のすべての利用側 | `NeverDLiftTests` と関連する `NeverDSemanticTests` ケース |
| CFG または関数発見の変更 | `lib/ir/low`、`lib/loader/discovery`、`lib/pipeline/PipelineFuncDetect.cpp` | CFG とジャンプテーブルのリフトテスト、対象を絞った変換スイート |
| PE 入力リロケーションまたはアンワインド規則の追加 | `lib/loader/COFF` | `COFFARMFormatTests` または新しいローダ fixture |
| PE 出力リロケーションまたはパッチ規則の追加 | `lib/backend/codegen/COFF` | `PatchFormatTests`、`RewriteCodegenRTTests`、PE バックエンドグリッド |
| ELF または Mach-O の振る舞いの変更 | `lib/loader/<Format>` または `lib/backend/codegen/<Format>` | 対応するフォーマットテストと書き換えグリッド |
| MedIR または ABI 復元の変更 | `lib/ir/med` | 呼び出し規約リフトテストと ISA 横断ラウンドトリップ |
| 構造化制御フローの変更 | `lib/ir/high` | `NeverDCFGLoopXformTests` と構造化 C テスト |
| LLVM 変換の追加 | `lib/pass/ir` と `include/neverd/pass/ir` | 対象を絞った変換スイート。パッチ出力が変わる場合は `NeverDPatchFullTests` |
| C API 操作の追加 | `include/neverd/sdk/NeverDCAPI.h` と `lib/sdk/capi/NeverDCAPI*.cpp`。状態は `SessionImpl.h` のみ | SDK と CLI テスト。`neverd_last_error` と割り当て規約を維持 |
| CLI コマンドの追加 | `tools/neverd/NeverDCLIOptions.cpp`、`NeverDCLI.h`、`tools/neverd/cmd/NeverDCmd*.cpp`、および `neverd.cpp` のディスパッチ | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| メモリ安全性解析の変更 | `lib/safety`、`include/neverd/safety`、`include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` と `NeverDSafetyIntegrationTests` |
| セマンティック回帰の追加 | `unittests/semantic` の対象を絞ったファイルを `unittests/semantic/CMakeLists.txt` に登録 | テストバイナリをビルドし、`ctest -R` を実行 |

編集は狭く保つ。揃えるためだけに、無関係なローダ、リフター、バックエンドを触らない。

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## ディレクトリ構成

- アーキテクチャ固有の実装は、所有コンポーネント配下の `X86/`、`ARM/`、または `AArch64/` に置く。`X86/` は i386、x64、x87 を含む。共有ディスパッチャとインターフェースはコンポーネント層に残す。
- C レンダラーはアーキテクチャヘルパを `render/<architecture>/` に、共有インターフェースを `render/HighC/` と `render/LLVMC/` に置く。
- 実行、解析、アンパックのコードは `arch/<target>/` を使う。
- フォーマットコードは ELF、COFF、Mach-O ごとにまとめ、フォーマットが持つエンコーディングとアンワインド記録を含める。
- アーキテクチャ固有のテストは `x86/`、`x86_64/`、`x86_32/`、`arm32/`、または `aarch64/` に置く。

ファイルを移しても、コンポーネントターゲット、エクスポートシンボル、命令セマンティクスは変わらない。

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## ソースとオブジェクトの置換

`SourcePatchCompiler` がコンパイラ識別と成果物選択を担う。`validateSourcePatchTarget` がソースと供給された IR を受け入れ、`bindSourcePatch` が IR エントリ対応を認証する。`PatchObject` がネイティブセクション、リロケーション、FDE 範囲を担う。`COFFSourceImage` がコンパイラ生成の PE 出力を載せる。両経路は `publishSourcePatch` トランザクションで公開する。[ソースおよびネイティブオブジェクトのパッチ](source-patching.md)、および SEH と C++ アンワインドについては[Windows 例外再構築](windows-exception-reconstruction.md)を参照。

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## CPU 実行

`lib/emulation` はゲスト OS とは独立にゲストコードを実行する。単独では `NEVERD_ENABLE_CPU_EMULATION` でビルドし、x64 Windows ドライバ環境を加えるには `NEVERD_ENABLE_DRIVER_EMULATION` を使う。

| ディレクトリ | 責務 |
|-----------|----------------|
| `core/` | メモリ、フォールト、レジスタ、共有実行規則 |
| `arch/` | x64 と ARM64 の状態、命令の受け入れ、ページテーブル |
| `backends/` | Unicorn、KVM（Linux）、WHP（Windows）、HVF（macOS） |
| `abi/` | ゲスト呼び出し規約 |
| `runtime/` | CPU セッションとワークロード予算 |
| `os/` | Windows、Linux、Android、Darwin のモデル |

検査済み契約では、ISA が一致するときは `auto` がホストのハードウェアバックエンドを選び、それ以外は Unicorn を選ぶ。使えないハードウェアはエラーであり、作用が起きたあとで実行がバックエンドを切り替えることはない。Linux ARM64 KVM と Windows ARM64 WHP には検証の欠落が残っている。

[CPU 実行](cpu-execution.md)、[CPU 実行とゲスト環境](emulation.md)、[ゲストプロセスのエミュレーション](process-emulation.md)、[macOS と iOS のゲストプロセス環境](darwin-emulation.md)、[macOS のネイティブ CPU 実行（HVF）](macos-hvf.md)、[Windows ドライバーエミュレーション](driver-emulation.md)を参照。あわせて[リモートデバッグ](../remote-debugging.md)、[Android ネイティブエミュレーション](../android-native-emulation.md)、[公開済み Android GKI カーネル](android-gki-kernels.md)、[Linux と Android のカーネルイメージとモジュール](../linux-kernel.md)、[ランタイムモジュール](runtime-modules.md)、[アンパック](unpack.md)、[ドライバースケジューリング](driver-scheduling.md)、[オフライン QEMU 保存検査](../qemu-save-snapshot.md) を参照。

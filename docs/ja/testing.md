**言語**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← ドキュメント索引](README.md)

# NeverD のテスト

NeverD のテストは 3 点を確認する。表現が期待どおりの形であること、パイプライン経路がバイナリ fixture を扱えること、生成コードが観測できる振る舞いを保つことである。変更を扱う最小のスイートから始め、リスクの高い変更では集約ターゲットを使う。各スイートの詳細なカバレッジは[テストの詳細](testing-details.md)にある。

<a id="contents"></a>
<!-- i18n-section: contents -->
## 目次

- [テストビルドの構成](#configure-a-test-build)
- [増分 CTest ワークフロー](#incremental-ctest-workflow)
- [ワンショットターゲット](#one-shot-targets)
- [コードと一緒に直すテスト](#which-tests-should-change-with-code)
- [テスト構成](#test-layout)
- [fixture の作り方](#how-fixtures-are-produced)
- [対象を絞ったスイート](#focused-suites)
- [アロケータ検証](#allocator-validation)
- [高速化ライブラリ](#acceleration-libraries)
- [CI との関係](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## テストビルドの構成

`BUILD_TESTING` を有効にしない限り、テストはオフである。全スイートには Release を使う。Debug はアサーションを残すが、ベンチマークには遅すぎる。

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` は実行のたびに NeverSight 依存を更新する。`neverd-dependency-inputs.json` と `neverd-build-receipt.json` をテストの証拠とともに残す。更新の失敗は合格ではない。

fixture には `PATH` 上の次のツールが要る。

- クロスコンパイル用の `clang`、およびリンク済み ELF と PE fixture 用の `ld.lld` と `lld-link`。
- SBF ソーステスト用の `rustc`、およびソース方言テスト用の `rustc` と `go`。
- Windows では、リフトと呼び出し契約のテストが x86_64 Linux ヘッダを取得する。オフラインビルドでは `NEVERD_TEST_LINUX_X64_SYSROOT` を設定する。
- macOS では、単独の Clang が `libSystem` を見つけられない場合、`SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"` を設定する。

スキップされたテストは未実行のカバレッジである。スキップ理由を読み、合格として報告しない。ビルドプロファイルは [CONTRIBUTING.md](CONTRIBUTING.md) を参照。

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## 増分 CTest ワークフロー

所有する実行ファイルをビルドし、そのラベルを実行する。

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

1 件のケースを実行するには、名前を列挙してから選ぶ。

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| オプション | 目的 |
|--------|---------|
| `-N` | 実行せずにケースを列挙する |
| `-L '<regex>'` | テストバイナリのラベルで選ぶ |
| `-R '<regex>'` | ケース名で選ぶ |
| `--output-on-failure` | 失敗時だけ出力を示す |
| `--stop-on-failure` | 最初の失敗で止める |
| `--parallel 4` | 最大 4 ケースを同時に実行する |

CTest は `DISCOVERY_MODE PRE_TEST` でケースを検出するため、先にバイナリが存在する必要がある。再利用したビルドツリーでは、古い実行ファイルが同じケースを登録することがある。`ctest --show-only=json-v1` を確認し、`ctest -I` を使うか、再ビルドしたバイナリを直接実行する。タイムアウトは `cmake/AddNeverD.cmake` にある。

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## ワンショットターゲット

これらのターゲットは依存をビルドして CTest を実行する。例は `cmake --build build-release --target check-neverd` である。

| CMake ターゲット | 選択 |
|--------------|-----------|
| `check-neverd` | 登録済みのすべてのテスト |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | すべての `NeverDSBF*Tests` ターゲット |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` は独立した変換バイナリとパッチバイナリを除く。`NeverDIndCallXformTests` と `NeverDAvxUpperXformTests` にはショートカットターゲットがないため、ラベルで選ぶ。

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## コードと一緒に直すテスト

| 変更 | 最初に | 次に検討 |
|--------|------------|---------------|
| リフターまたはデコーダ | `NeverDLiftTests` の名前付きケース | 対応するセマンティックラウンドトリップ |
| CFG、関数検出、ジャンプテーブル | `NeverDLiftTests` の CFG と switch ケース | `NeverDSwitchXformTests`、`NeverDCFGLoopXformTests`、`NeverDTwoTableXformTests` |
| MedIR、ABI、フラグ、型、SSA | MedIR と呼び出し規約のケース | ISA 横断の `NeverDSemanticTests` ケース |
| HighIR または構造化 C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`、`NeverDCSourcePresentationTests` |
| LLVM から C への出力 | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| ローダまたは入力リロケーション | `unittests/lift` の対応フォーマット fixture | そのフォーマットの全読み込みとデコンパイルテスト |
| 書き換えコード生成 | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| パッチが使う LLVM 変換 | 対象を絞った変換バイナリ | `NeverDPatchFullTests` |
| C API または CLI | `NeverDSessionCAPITests`、`unittests/semantic/common/CLIEndToEndTests.cpp`、`tools/neverd/tests/unified_cli_test.py` | 関連するパイプラインまたはフォーマットスイート |
| EVM または SBF | 所有する最小の `NeverDEVM*Tests` または `NeverDSBF*Tests` ターゲット | そのファミリのすべてのターゲット |
| Cell SPU | `SPUDecoder`、`SPUImage`、`SPUInstruction`、`SPUInstructionShape`、`FastSPU` のケース | `NeverDELFIntegerTargetTests` と `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`、`NeverDMedStackAlignmentTests`、`FastM68K.*` | フラットイメージの対応を変えるときは `NeverDObjectInspectorTests` と `NeverDSessionCAPITests` |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` と `NeverDLiftTests` の `GameBoyAdvancePipeline` ケース | カートリッジ検査が変わるときは `NeverDObjectInspectorTests` |
| Libc 認識 | `NeverDLibCTests` | セマンティックな呼び出しと ABI のケース |
| メモリ安全性解析 | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| プロセス実行 | `NeverDTestProcessTests` | 対応する各ホストで、影響を受ける 1 ケース |
| オフライン関数コーパス | `scripts.tests.test_make_function_samples`、`scripts.tests.test_prepare_function_corpus`、`scripts.tests.test_export_function_views`、`scripts.tests.test_check_function_corpus`、`scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | [関数コーパス](../function-corpus.md)のパイプライン |

最も低い安定境界でテストする。リフターを固定するには LowIR 形状テストを使い、もっともらしい 2 つの形が異なる振る舞いをし得るときはラウンドトリップを使う。関数全体のゴールデンダンプより、小さなアサーションを優先する。

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## テスト構成

`add_neverd_unittest` は 1 つの GoogleTest 実行ファイルを作り、各ケースにターゲット名と同じ CTest ラベルを付ける。`unittests/` 配下のほとんどのディレクトリは `lib/` のコンポーネントを反映する。

| ソース | ターゲットと CTest ラベル | カバレッジ |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | リフター、IR 段階、ローダ、リロケーション、デコンパイル、パッチ |
| `unittests/semantic` | `NeverDSemanticTests` | 命令、ABI、制御フロー、C 式のセマンティクス |
| `unittests/semantic` | `NeverDPatchFullTests` | 4 ISA と 3 フォーマットにわたる書き換え等価 |
| `unittests/semantic` | `NeverD*XformTests` | すばやく再リンクできる小さな変換プローブ |
| `unittests/loader` | `NeverDRawISATests` | 生バイトからの命令セット識別 |
| `unittests/libc` | `NeverDLibCTests` | 既知の libc 名と分類 |
| `unittests/safety` | `NeverDSafetyTests`、`NeverDSafetyIntegrationTests` | ヒープ寿命監査とコピーオーバーフロー探索 |
| `unittests/evm` | `NeverDEVM*Tests` | EVM のデコード、解析、セマンティクス、バックエンド |
| `unittests/sbf` | `NeverDSBF*Tests` | SBF の読み込み、検証、セマンティクス、バックエンド |
| `unittests/plugin` | `NeverDPluginTests`、`NeverDPythonPluginTests` | ネイティブおよび Python プラグイン |
| `unittests/corpus` | `NeverD*EHCorpusTests` | 実バイナリからの例外メタデータ |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | 子プロセス、引用、リダイレクション、終了コード |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) と各ディレクトリの `CMakeLists.txt` が登録の根拠である。

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### 固定バイナリコーパス

`unittests/corpus` は実ツールチェーンでビルドしたバイナリのサブモジュールで、各々がダイジェストで固定され、最小の復元期待値を持つ。構成時に有効にする。

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

各ファミリには `check-neverd-windows-eh-corpus` のような独自ターゲットもある。

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## fixture の作り方

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### 生成 fixture とチェックイン済み fixture

`unittests/lift/CMakeLists.txt` はビルド中に C とアセンブリの fixture をクロスコンパイルする。`NeverDLiftTests` のビルドは `lift-test-objects` を通じてそれらを更新する。手動実験でこれらのテストを別の CLI に向けるには `NEVERD` を設定する。

`unittests/safety/fixtures/binaries` は x86-64 と AArch64 向けのチェックイン済み PE、ELF、Mach-O イメージを持つ。1 つでも欠けると構成が失敗する。`make -C unittests/safety/fixtures matrix` で再生成する。

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Unicorn 差分ラウンドトリップ

1. 小さな C またはアセンブリのケースを書くか、LLVM IR を構築する。
2. Clang または LLVM でターゲット向けにコンパイルする。
3. 元の機械語を Unicorn で実行し、結果を記録する。
4. NeverD でリフトし、出力された LLVM IR を機械語に戻してコンパイルする。
5. 同じ ABI、入力、メモリ配置、CPU モデルで新しいコードを実行する。
6. 結果を比較する。

共有ドライバは [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp) である。その経路のデコンパイル済み C を試すには `NEVERD_SEMANTIC_HIGHC=1` または `NEVERD_SEMANTIC_LLVMC=1` を設定する。変更を判断するには、そうした 2 回の実行の失敗ケースを比較する。決定的なセマンティック失敗はテストを失敗させ、スキップは外部ツールの欠如に限る。

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### EVM と SBF の差分テスト

EVM と SBF のスイートは、生成バックエンドを独立したインタプリタと比較する。いずれかのファミリを変えたら、そのすべてのターゲットを実行する。EVM ではライブの上流監査も実行する。

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

公式オラクルまたはコーパスが必要な SBF ケースは、`NEVERD_SBPF_ORACLE` と `NEVERD_AGAVE_CONFORMANCE_ROOT` が設定されていない限りローカルでスキップする。[EVM デコンパイル](evm.md)と [Solana SBF デコンパイル](sbf.md)を参照。

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## 対象を絞ったスイート

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### 異常な ELF 入力

メモリ上のテストでは、50,000 回の直接ジャンプ、破損したセクションヘッダテーブル、4 GiB の疎なセグメントを組み合わせます。処理の完了だけでなく、命令の網羅性と戻り値も確認します。

`ET_EXEC` と `ET_DYN` の解析では、独立に検証した `PT_LOAD` マッピングを代わりに使えます。入力は変更せず、`elf.section_table_invalid` を報告します。テーブルがないだけならエラーではありません。`ELFLoader::validateBuffer` は破損したテーブルを引き続き拒否します。対象の命令セットと ABI の検証は引き続き行います。

復旧にはファイル内のデータを含む `PT_LOAD` が少なくとも一つ必要です。`ET_REL` オブジェクトのセクション表を代替したり、セクションヘッダ 0 に格納されたプログラムヘッダ数（`PN_XNUM`）を推測したりはしません。4 GiB のテストでは仮想アドレス範囲を保ちますが、読み出せるのはファイルにデータがある先頭部分だけです。

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### 高速デコンパイルの検査

`NeverDFastDecompileTests` は各アーキテクチャの小さな手作業アセンブルイメージで高速経路を実行する。省略は改善ではないため、省略した関数は別に数える。

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### GUI 関数一覧とナビゲーション

ワークベンチテストはページング、キャンセル、フィルタ再試行、ナビゲーションを扱う。[デスクトップワークベンチ](gui.md)を参照。

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### 構造的バイナリ比較

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

これらの回帰は性能の順位付けをしない。[バイナリ比較](../binary-diff.md)を参照。

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### ライブラリ認識

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

[ライブラリ認識](library-recognition.md)を参照。

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### MIPS ELF 解析とソースラウンドトリップ

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

ネイティブラウンドトリップ `unittests/lift/mips/native-object-roundtrip.py` は Linux 上の MIPS 向けに `qemu-user` と GNU binutils を要する。[MIPS 解析](mips.md)を参照。

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### ソースとネイティブオブジェクトの置換テスト

`NeverDSourcePatchTests` は C API、CLI、公開、例外を扱う。`NeverDSourcePatchMatrixTests` は 4 アーキテクチャと 3 フォーマットを扱い、`SourcePatchPE` は PE アンワインド行を検査する。`NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` を互換 Clang に向ける。`NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` は欠落した Windows ランタイム入力を失敗に変える。[ソースおよびネイティブオブジェクトのパッチ](source-patching.md)を参照。

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### CPU、プロセス、ドライバの検査

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` は使える x64 KVM ホストを要する。`NeverDThreadPointerTests` は x64 と ARM64 のスレッドポインタアクセスを検査する。ドライバでは `NEVERD_ENABLE_DRIVER_EMULATION=ON` で構成する。

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` は検査対象の各バックエンドを Unicorn と比較する。[CPU 実行](../architecture.md#cpu-execution)、[ゲストプロセスのエミュレーション](process-emulation.md)、[Windows ドライバーエミュレーション](driver-emulation.md)を参照。

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### 検査済み ARM64 CPU 計測の再現

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

再ビルド前に基準実行ファイルを保存し、2 つを比較する。

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

これらはマイクロベンチマークであり、OS 全体のスループットは測らない。[macOS のネイティブ CPU 実行（HVF）](macos-hvf.md)を参照。

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### ランタイムモジュール資源と永続バッファ

[明示的なランタイムモジュールと永続実行](../runtime-modules.md#verification)がスイートを列挙する。上記の CPU のみビルドと、実行を無効にしたビルドも試し、そこでは `NeverDExecutionSDKDisabledTests` が SDK を検査する。

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Android クラスインベントリ性能

計測前に `check-neverd-mobile` を実行する。各実行には新しい出力ディレクトリを使う。

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## アロケータ検証

アロケータテストは LLVM なしで実行できる。

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

フルビルドでは、`NeverDAllocatorTests` が SDK の割り当ても検査する。

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

システムアロケータを扱うには、`-DNEVERD_ENABLE_MIMALLOC=OFF` で単独実行を繰り返す。性能を比較するには、同じリビジョンをオプションオフとオンでビルドし、同一入力で `neverd-bench` を交互に実行し、両ビルドが同じ結果を出すことを確認する。

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## 高速化ライブラリ

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

基準として、4 つの `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` オプションをすべて `OFF` にして繰り返す。`NEVERD_ENABLE_MIMALLOC=OFF`、Debug、Unix 上の ASan/UBSan も確認する。oneTBB スケジューラは初回使用後の fork も、SDK の動的アンロードもサポートしない。そうしたホストは `NEVERD_ENABLE_TBB=OFF` が要る。`neverd-acceleration-bench` または `neverd-sorted-search-bench` で計測し、すべての出力を比較する。

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## CI との関係

- `CI` は Linux、macOS、Windows でテスト付き Release をビルドする。`Repository and script checks` ジョブが先に走り、`Source provenance` が並走する。
- `scripts/audit_ci_test_inventory.py` は検出したテストを検査し、`scripts/audit_ci_test_results.py` は選択した各テストを結果と照合する。
- `LLVM Style` は文書検査を実行する。`EVM Upstream Audit` は EVM 監査を実行する。`Desktop GUI` は `tools/neverd-qt/` を担う。
- 単一の CI シャードがすべての高価なスイートを実行するわけではないため、すべてのクロスツールを備えたローカルの `check-neverd` が最も完全な指標である。

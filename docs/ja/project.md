**言語**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**AI フレンドリーなバイナリ解析・逆コンパイルエンジン — LLVM ベースの 1:1 リフト**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; C + Python SDK

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#ビルド)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-とプラグイン)

[ドキュメント](README.md) · [Android](android.md) · [iOS](ios.md) · [ロードマップ](roadmap.md) · [貢献ガイド](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## 適正な利用

AI を活用したリバースエンジニアリングにより、クライアントの保護機構を、再現可能な突破手法として公開できる精度で復元できるようになりました。その結果、クライアントを保守する側の防御は一段と難しくなっています。クライアントのセキュリティエコシステムを守るため、NeverD を使って、クライアントの保護機構を突破・無効化・破壊する手法、コード、解説記事を公開しないでください。

セキュリティに関わる作業では、NeverD はマルウェアまたは Claude Code の分析にのみ使用してください。システムへの侵入、サービスの妨害や破壊、データや認証情報の窃取、その他ネットワークセキュリティを害する目的で使用してはいけません。適用される法律を遵守し、悪用の結果について責任を負うのは利用者です。作者と貢献者は責任を負いません。

NeverD は [GNU AGPL バージョン 3](../../LICENSE) の下で公開されています。この通知は、無保証の免責条項や責任の制限を含め、同ライセンスの内容を変更するものではありません。

<!-- i18n-section: overview -->

## 概要

NeverD は、**命令レベルの 1:1 リフト**を中核とする、ネイティブコードとスマートコントラクトの解析・逆コンパイルエンジンです。セマンティクスはすべて手書きなので、サポートする各命令は出力でも観測可能な動作を保ちます。**PE**、**ELF**、**Mach-O**、従来型の **EVM** バイトコード、Solana の **SBF** プログラムを読み込み、**LLVM IR**、**C**、SBF 向けの **Rust**、EVM 向けの **Solidity** を出力します。ネイティブターゲットでは**書き換え済みバイナリ**も生成できます。ネイティブコードのデコードには [Capstone](https://www.capstone-engine.org/) を使い、EVM と SBF にはそれぞれ専用のバージョン対応デコーダーと段階的な IR を使います。

- **失敗を隠さない** — 既定で厳格モードが有効です。リフト実装のない命令は `UnliftedInstruction` を送出し、スキップも推測も、黙って `NOP` に置き換えることもしません。
- **1 本のパイプライン、複数の出力先** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → 書き換え済みの PE / ELF / Mach-O（セクショントランポリンまたはインプレース上書き）。
- **AI とインテグレーター向け** — CLI、インテグレーター、エージェントは、純粋な C API を通じて同じエンジン **`libneverd`** を共有します。エラーは決定的で、構造化された C、LLVM IR、JSON を出力できます。いずれも Capstone、LLVM、内部 C++ に直接リンクしません。
- **解析ツールキット** — デバッグ情報、シグネチャ、プラグイン、オプションの難読化パス。
- **ゲスト実行** — 制限付きプロセス、Android のネイティブライブラリ、[Linux と Android のカーネル関数およびモジュール](../linux-kernel.md)、x64 Windows ドライバーは Unicorn（x64/ARM64 のソフトウェア実行）上で動作し、対応するホストでは KVM（Linux）、WHP（Windows）、HVF（macOS）も使えます。[CPU 実行とゲスト環境](emulation.md)を参照してください。

<!-- i18n-section: supported-targets -->

## 対応ターゲット

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE**（Windows） | ✓ | ✓ | ✓ | ✓ |
| **ELF**（Linux / Android） | ✓ | ✓ | ✓ | ✓ |
| **Mach-O**（macOS / iOS） | ✓ | ✓ | ✓ | ✓ |

表のすべてのセルが実装済みですが、統合の深さは異なります。詳しくは[アーキテクチャのカバレッジ表](architecture.md#support-and-test-depth)を参照してください。Mach-O i386 は、現在の macOS が過去の i386 実行ファイルをリンクできないため、thin（単一アーキテクチャ）の再配置可能オブジェクトを使います。静的ライブラリ（`.a` または `.lib`）は、`--archive-member` で選んだオブジェクトメンバーを 1 つずつ読み込みます。暗号化されていない PlayStation Vita のプログラムとライブラリ（SELF または ELF）は ARM32 コードとして読み込まれ、インポートするシステム関数には公開されている名前が付きます。

そのほかのターゲットには、それぞれ専用のガイドがあります。

| ターゲット | 対象範囲 | ガイド |
|------------|----------|--------|
| **MIPS** ELF | 逆アセンブル、CFG の復元、C と LLVM の出力に対応します。受け入れ基準を満たした関数は再配置可能 ELF に再コンパイルでき、`neverd patch --relink` で固定アドレスの実行ファイル、PIE、共有ライブラリを再構築できます。PlayStation 2 の R5900 ファイル（EABI、n32、o32）は、整数コア、Emotion Engine の乗算、128 ビットのロードとストアを逆コンパイルできます。 | [MIPS](mips.md) |
| **RISC-V** ELF、UEFI PE、ESP アプリイメージ | 実験的。ELF はリトルエンディアンの RV32（ILP32、ILP32D）と RV64（LP64、LP64D）に対応し、M、A、C 拡張と、Zba、Zbb、Zbs、Zbkb、Zcb、Zicond、Zicntr、Zihpm、Zicsr の一部の機能を扱います。 リンク済みの RV32 と RV64 の EFI イメージでは整数 ABI を使用し、M、A、C、Zicsr 拡張を扱います。 ESP32-C2・ESP32-C3・ESP32-C6・ESP32-H2 のアプリイメージは RV32IMC または RV32IMAC として整数 ABI で読み込みます。 | [RISC-V と PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF、Wii U モジュール | 実験的。PPC32 System V と PPC64 ELFv1 / ELFv2 を、ビッグエンディアン・リトルエンディアンの両方で扱います。スカラー整数のサブセット、PPC32 のスカラー浮動小数点、POWER10 のプレフィックス付き命令、VMX の一部に対応します。Wii U のプログラムとライブラリ（RPX、RPL）は PPC32 として読み込みます。 | [RISC-V と PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | 実験的。SPARC32（V8、V8+）と SPARC64（V9）、ビッグエンディアン：遅延スロット、レジスタウィンドウ、PLT インポート、GCC の位置独立コードに対応した整数サブセットです。 | [SPARC](../sparc.md) |
| **Xtensa** ELF、ESP アプリイメージ | 実験的。ウィンドウ ABI と CALL0 ABI のリトルエンディアン ESP32・ESP8266 コード、および ESP32・ESP32-S2・ESP32-S3 のアプリイメージ：レジスタウィンドウ、リテラルプール、ゼロオーバーヘッドループ、単精度浮動小数点、アトミック操作、プロセッサ固有のレジスタに対応しています。 | [Xtensa](../xtensa.md) |
| **AVR** ELF | 実験的。avr-gcc と Clang がリンクする avr2〜avr6 コアの 8 ビット AVR マイコン実行ファイル：レジスタペアの 16 ビット演算、スタックフレーム、フラグ、スキップ命令、プログラムメモリ。 | [AVR](../avr.md) |
| **Game Boy Advance** カートリッジ | ヘッダーの検出、ROM のマッピング、到達可能な ARM/Thumb コードの解析に試験的に対応。 | [カートリッジの解析](../game-boy-advance.md) |
| **Motorola 68000** ELF とフラットバイナリ | ビッグエンディアンのオブジェクト、静的実行ファイル、リニアマッピングの Mega Drive カートリッジで、整数命令のリフトと C 出力を試験的にサポートします。フラットバイナリでは 68010 または 68020 も選択できます。 | [68000 の解析](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | ローカルストア内の静的リンク済みビッグエンディアン ELF32 に実験的に対応。整数演算と浮動小数点演算を C に出力します。デバイスへのアクセスには外部関数が必要です。 | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Fusaka までに割り当てられた全 150 オペコード → LLVM `i256`、C23 `_BitInt(256)`、Solidity。 | [EVM](evm.md) |
| **Solana SBF** | v0〜v4 の ELF プログラム → LLVM、ポータブルな C11、安全な Rust。 | [Solana SBF](sbf.md) |
| **Android / iOS** | 実験的な `neverd mobile`。APK・DEX・smali → Java、IPA・`.app`・Mach-O → C・Objective-C・Swift、JSON レポート。 | [概要](mobile.md)、[Android](android.md)、[iOS](ios.md) |

RISC-V、PowerPC、SPARC、Xtensa、AVR は、厳格なリフト、CFG の復元、構造化された C と LLVM の出力に対応しています。ネイティブの書き換えにはまだ対応していません。

<!-- i18n-section: how-it-works -->

## 仕組み

```text
バイナリ (PE / ELF / Mach-O)
  → ローダー + DebugInfo
  → Capstone によるデコード
  → LowIR     アーキテクチャ非依存の NdOp · CFG
  → MedIR     型 · ABI · 呼び出し · メモリ · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → バイナリ

EVM（生バイトコード / hex / コンパイラ成果物）
  → ランタイムの正規化 + ハードフォーク対応のデコード
  → EVM LowIR → EVM スタック SSA MedIR → 復元された EVM HighIR
       ├─ lift        → 検証済みの LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) または Solidity の再構築

Solana SBF ELF (v0-v4)
  → バージョン対応の legacy/strict ローダー + ベリファイア
  → SBF LowIR → 正規化された MedIR → 復元された SBF HighIR
       ├─ lift        → 検証済みの LLVM i64 ランタイム ABI
       └─ decompile   → ポータブルな C11 または安全な安定版 Rust
```

| ステージ | 役割 |
|----------|------|
| **LowIR** | 約 80 個の `NdOp` オペコード + CFG |
| **MedIR** | 型、呼び出し規約、メモリモデル、SSA |
| **HighIR** | 構造化された制御フロー（`if` / `while` / `for`） |
| **LLVM** | 最適化、C の出力、機械語の生成 |

<!-- i18n-section: quick-start -->

## クイックスタート

```bash
# ビルド（初回は LLVM フォークもコンパイルします。「ビルド」を参照）
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# リフト、逆コンパイル、パッチ
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM、Solana SBF、Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# 調査
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## CLI のインストールと更新

Linux または macOS でスタンドアロン CLI をインストールまたは更新します。

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Windows PowerShell でスタンドアロン CLI をインストールまたは更新します。

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Windows の CLI 版とデスクトップ版の ZIP では、直下に `bin/` があります。手動でインストールする場合は、NeverD 専用の空のフォルダーに ZIP 全体を展開してください。更新時にそのフォルダー全体が置き換えられます。

既定のチャネルは nightly です。`NEVERD_CHANNEL=stable` または `NEVERD_VERSION=v3389.0.1` でチャネルや公開タグを固定できます。インストール後は `neverd update` がこのインストール向けの CLI アーカイブを取得します。

CLI パッケージには、Harness のターミナルワークスペースと必要なランタイムも含まれています。`neverd-harness-tui` または短縮名の `ndh-tui` で起動できます。

nightly `v3389.0.1-nightly.20270101` 以降、macOS 用のスタンドアロン CLI は Developer ID で署名され、Apple の公証を受けています。`curl ... | sh` インストーラーは `neverd-<version>-cli-macos-arm64.tar.xz` を使用し、`neverd-<version>-cli-macos-arm64.zip` は手動でダウンロードできます。`curl ... | sh` でインストールした場合は、そのまま使用できます。ブラウザーで ZIP を手動ダウンロードした場合も、`xattr` を実行する必要はありません。初回実行時に macOS がオンラインで公証を確認します。

CLI パッケージには、どのプラットフォームでもシグネチャデータベースは含まれておらず、必要に応じてダウンロードされます。

**AI アシスタントを使う場合：** インストール完了時に `AI skill:` の後に表示されるパスを、次のようなプロンプトに貼り付けます。

> `<path-to-SKILL.md>` を読んで、NeverD でバイナリの形式とアーキテクチャを確認する方法を教えてください。

手動で展開した場合は、展開先の `bin/skills/neverd-cli/SKILL.md` を指定します。`references/` はこのファイルと同じディレクトリに置いたままにしてください。インストーラーはスキルの自動登録や AI アシスタントの設定変更を行いません。

対話端末で `neverd update` を実行すると、ポータブル版の置き換えに成功した後に同じパスが標準エラー出力に表示されます。旧版の CLI で更新した場合は、対応する CLI アーカイブが更新キャッシュに残っていれば、最初の対話式テキストコマンドで一度だけパスを表示します。JSON 出力、入出力のリダイレクト、CI、無人更新（`--yes` または `--apply`）では通知を表示せず、表示済みにもしません。

<!-- i18n-section: building -->

## ビルド

**必要なもの：** CMake ≥ 3.20 · Ninja · C++20 コンパイラ · Git サブモジュール（LLVM フォークと Capstone を含む）

初回ビルドでは NeverD と一緒に LLVM フォークをソースからコンパイルするため、30〜60 分かかることがよくあります。以降のビルドは増分ビルドです。`CMakePresets.json` のプリセットは `release`、`relwithdebinfo`、`debug` です。

| 成果物 | 説明 |
|--------|------|
| `build/bin/neverd` | 統合 CLI |
| `build/bin/libneverd.*` | エンジンの共有ライブラリ |
| `build/bin/sdk/` | 正規の C SDK インクルードルート。`neverd/sdk/` の階層は維持してください（例：`<neverd/sdk/NeverDCAPI.h>`） |
| `build/bin/sdk/python/` | 型付き Python プラグインパッケージとサンプル |
| `build/bin/signature/` | 同梱のシグネチャライブラリ |
| `build/bin/skills/neverd-cli/SKILL.md` | オフラインの CLI スキルとローカルリファレンス |

テストの実行：

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` はすべてのテストを実行し、`check-neverd-semantic` は Unicorn によるセマンティクスのラウンドトリップだけを実行します。個別のターゲット、CTest ラベル、フィクスチャの要件、フォーマット横断の書き換えグリッドについては、[NeverD のテスト](testing.md)を参照してください。

| CMake オプション | 既定値 | 説明 |
|------------------|--------|------|
| `NEVERD_BUILD_SHARED` | `ON` | `libneverd` をビルドする |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | CPython 3.10+ のプラグインサポートを組み込む |
| `NEVERD_BUILD_PLUGINS` | `OFF` | サンプルプラグインをビルドする |
| `BUILD_TESTING` | `OFF` | ユニットテストをビルドする |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Unicorn に依存するセマンティクステスト（`BUILD_TESTING=ON` のとき） |

自分でコンパイルした macOS 版が隔離属性のために Gatekeeper にブロックされた場合は、起動前にそのビルドに対して `xattr -dr com.apple.quarantine <path>` を実行してください。

<!-- i18n-section: desktop-workbench -->

## デスクトップワークベンチ

オプションの[デスクトップワークベンチ](gui.md)は、定番のインタラクティブ逆アセンブラのレイアウトとショートカットを踏襲し、逆アセンブル、グラフ、擬似コード、IR、16 進、リストの各ビュー、Visual Studio Code 風のテーマ、11 の UI 言語、`.nddb` プロジェクトデータベースを備えています。解析は Qt に依存しない別プロセスのワーカーで実行されるため、CLI のみのビルドに Qt は不要です。[検証記録](gui-qualification.md)には、サポート対象のワークフローと、リリース前に必要なプラットフォーム検証をまとめています。

![NeverD デスクトップワークベンチ（ダークテーマ）: 関数リスト、AArch64 の逆アセンブル、擬似コード、出力ウィンドウ](../assets/neverd-workbench.jpg)

**デスクトップ版のインストール。** デスクトップ版パッケージは [GitHub Releases](https://github.com/NeverSight/NeverD/releases) からダウンロードできます。nightly `v3389.0.1-nightly.20270101` 以降、macOS では 2 種類のデスクトップ版パッケージを提供しています。

- **署名・公証済み（推奨）：** `neverd-<version>-macos-arm64.pkg` は Developer ID で署名され、Apple の公証を受けています。Gatekeeper の警告は表示されず、`xattr` を実行せずにそのままインストールできます。サイズの大きいシグネチャデータベースは含まれていません。初めてシグネチャを適用するときに、デスクトップワークベンチが GitHub からデータベースをダウンロードして `~/Library/Application Support/NeverD/signature` に保存するかどうかを確認します。このダウンロードにはインターネット接続が必要です。`NEVERD_SIGNATURE_DIR` に既存のシグネチャデータベースがあるディレクトリを設定すると、NeverD はそこから読み込むこともできます。
- **未署名：** `neverd-<version>-macos-arm64.tar.xz` は署名されていませんが、シグネチャデータベースが同梱されているため、オフラインで使用できます。初回起動前に `xattr -dr com.apple.quarantine <path>` を実行してください。

Linux と Windows の完全なデスクトップ版パッケージには、引き続きシグネチャデータベースが同梱されています。

**Windows へのインストール。** お使いのコンピューターに合わせて、`<arch>` に `x64` または `arm64` を選択してください。どちらのデスクトップ版パッケージにもシグネチャデータベースが含まれています。

- **インストーラー（推奨）：** `neverd-<version>-windows-<arch>-setup.exe` を実行します。既定では管理者権限を要求し、すべてのユーザー向けに `%ProgramFiles%\NeverD` へインストールします。現在のユーザーのみを対象に `%LOCALAPPDATA%\Programs\NeverD` へインストールすることもできます。NeverD と NeverD Harness のスタートメニューショートカットが作成され、既定ではデスクトップショートカットの作成と、コマンドラインツールの PATH への追加も行われます。内蔵の更新機能は、新しいインストールパッケージを使ってインストール済みのバージョンを自動的に更新します。新しいインストーラーを手動で実行して上書き更新することもできます。アンインストールするには、Windows の設定 → アプリを使用します。AppData 内のユーザーデータは保持されます。
- **ポータブル ZIP：** `neverd-<version>-windows-<arch>.zip` の内容をすべて空のフォルダーに展開し、`bin\neverd-gui.exe` または `bin\neverd-harness-gui.exe` を実行します。ZIP 版ではショートカットは作成されません。
- **PowerShell CLI：** `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` を実行すると、ターミナルワークスペースを含むスタンドアロンのコマンドラインツールのみがインストールされます。

Windows パッケージは現在署名されていません。ブラウザーでダウンロードしたインストーラーを初めて実行すると、Windows SmartScreen が不明な発行元の警告を表示することがあります。一度だけ **詳細情報 → 実行** を選択してください。インストール済みのアプリケーションでは、この警告は再び表示されません。PowerShell コマンドによる CLI のインストールでは SmartScreen の警告は表示されません。

<!-- i18n-section: cli -->

## CLI

`neverd --version` は NeverD のバージョンとビルドに使用した LLVM のバージョンを表示します。

[オブジェクトインスペクター](object-inspector.md)の `neverd objdump` でディスク上のフィールドを調べ、`neverd objedit` で変更をプレビューしてコピーを書き出せます。

```text
neverd <command> [options] <binary>
```

`neverd --help` で全コマンドを、`neverd <command> --help` で各コマンドのオプションを一覧できます。
`neverd --check-update` は現在のリリース識別子と新しい版の有無を表示します。`neverd update` はこのインストール向けのリリースをダウンロードして検証します。

<!-- i18n-section: pipeline -->

### パイプラインコマンド

| コマンド | 出力 | 説明 |
|----------|------|------|
| `lift` | `.ll` | LLVM IR へリフト |
| `decompile` | `.c` / `.sol` / `.rs` | C、EVM の Solidity、SBF の Rust を `--language` で選択 |
| `decompile --check-all` | 件数 | 読み込んだすべての関数を既定の C で処理。各関数の本体は検査後に破棄 |
| `decompile --llvm` | `.c` | LLVM IR とオプティマイザー経由 |
| `decompile --stack-layout` | `.c` | C 出力の簡潔なローカル変数表示を完全なスタック配置に切り替えます。`--llvm` でも使用できます |
| `decompile --func ADDR --stack-offset-names` | `.c` | [関数入口のスタックポインター（SP）からのオフセット](../gui-stack-frame.md)に基づいて独立したローカル変数に名前を付けます。例えば SP − 12 の変数は `local_C` です |
| `decompile --devirtualize` | `.c` + 任意の JSON | 実験的な x64 インタープリター復元。`--func` が必要。[仕様と例](interpreter-recovery.md)を参照 |
| `fast-decompile` | `.c` | 読解用の高速な擬似コード。再コンパイル不可 |
| `decompile --inline-asm` | text / JSON | 関数シグネチャ内の読み取り専用ネイティブ命令一覧。x86 では `--asm-syntax=auto|intel|att`。`--language=c` は C ラッパーを強制 |
| `wasm` | `.c` / JSON | [WebAssembly バイナリモジュール](../wasm.md) |
| `cil` | `.c` / JSON | [マネージド .NET アセンブリ](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [外部デコーダープロファイルと上限付きの観測](../bytecode-profiles.md) |
| `web` | JSON | [JavaScript、ソースマップ、アーカイブ、パッケージのオフライン分析](web-analysis.md) |
| `java` | Java / JVM IR / バイトコード / JSON | [クラスファイルとマルチリリース JAR](jvm-recovery.md) |
| `python` | `.py` / JSON / ネイティブコンポーネント | [CPython と PyInstaller 成果物の復元](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Lua、LuaJIT、Luau のソース復元](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | 実験的：[Android](android.md)、[iOS](ios.md) |
| `patch` | バイナリ | 機械語を書き換え |
| `patch-bytes` | バイナリ | その場のバイトパッチをプレビュー、適用、取り消し、または書き出し |
| `ne` | 一覧 / C | [16 ビット NE モジュール](../ne.md) |
| `unpack` | バイナリ | [パックされた実行ファイルのアンパック](unpack.md) |

調査用の `decompile --func`（既定の C 出力）とワークベンチの C および LLVM から C への変換ページでは、ある命令のためにリフトを完了できない場合でも部分表示を残します。命令ごとの擬似コードを表示し、拒否された箇所をインラインアセンブリとアドレスで示します。命令長が不明な場合はその経路だけを停止し、ほかの既知のブロックには影響しません。この表示は C として再コンパイルできません。`--check-all`、ユニット全体の出力、ネイティブリフトでは引き続き元の拒否理由を報告します。

```bash
# プログラム自身の言語による擬似コード（C++、Rust、Go、C）
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# 単一のネイティブ関数に対する任意の変換（通常の HighC では適用されません）
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# 関数シグネチャ内の読み取り専用ネイティブ命令
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# インタープリター復元
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

ソースパッチでは、[検証済みのソース／オブジェクトプロファイル](source-patching.md)を通じて Clang、NeverC の通常モード、GCC を使えます。ネイティブオブジェクトは生成元の機械語をそのまま保持し、コンパイラとランタイムの互換性、例外の伝播はプロファイルごとに確認されます。

32 ビット ARM のバイナリで関数の ARM/Thumb モードが省略されている場合は、逆コンパイルの前にエントリのモードを明示してください。ほかのエントリにはオプションを繰り返し指定し、必要に応じて `:arm` を使います。

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

検証済みのバイナリメタデータと矛盾する指定は読み込みに失敗します。有効な指定は、そのエントリにだけ影響します。C API では、同じ読み込み前の設定を `neverd_session_set_arm_function_mode()` で行えます。

<!-- i18n-section: analysis -->

### 解析コマンド

| コマンド | 用途 |
|----------|------|
| `info` / `dashboard` / `headers` | メタデータと概要 |
| `funcs` | 検出された関数 |
| `identify` | 読み込みダイアログと同じく、NeverD がそのファイルを読める方法を一覧表示 |
| `disasm` | `--func` で名前またはアドレスを指定して関数を逆アセンブル。`--instruction` と 16 進アドレスを加えると、復元された LowIR を確認できる |
| `objdump` / `objedit` | [オブジェクトインスペクタ](object-inspector.md) |
| `isa` | [11 のインターフェイス言語で機械命令を説明する](../instruction-reference.md) |
| `ir` | [11 のインターフェイス言語で LowIR と MedIR の操作を説明する](../ir-reference.md) |
| `sym-explore` | 範囲を制限したネイティブ LowIR のパス探索（`--func`、JSON 出力） |
| `concolic` | 再実行で検証した LowIR の条件分岐シード |
| `simplify` | [ビットベクトル式を簡約する](solver.md) |
| `optimize-ir` | テキストの LLVM IR をトランザクションとして最適化する |
| `scan --gguf` | [ローカルモデルの検査、テンソルの比較、別途再構築した GGUF の検証](model-scan.md) |
| `scan` | [オブジェクトの生存期間、初期化、境界、書式文字列の検査（JSON）](memory-safety-scan.md) |
| `hex` | 指定アドレスの 16 進ダンプ |
| `cfg` / `callgraph` | CFG / コールグラフ（JSON、DOT または SVG も可） |
| `paths` | 経由点を通る関数間の呼び出しパス |
| `calltree` | 指定した深さまでの関数の呼び出し元と呼出先 |
| `xrefs` | 相互参照 |
| `switches` | プログラム全体の解析で得たスイッチのジャンプテーブル |
| `types` | 局所型、レイアウト、ソース表示 |
| `items` | データ項目を定義または一覧する |
| `operands` | 指定した基数でオペランドを表示するか、その形式を一覧する |
| `function-edits` | 関数編集を作成、削除、または一覧する |
| `analysis-sections` | [解析イメージのセクションを一覧、追加、または削除する](analysis-sections.md) |
| `strings` / `search` | 文字列 / バイト列またはテキストの検索 |
| `imports` / `exports` / `symbols` / `relocs` | 各種テーブル |
| `segments` / `sections` / `entrypoints` | レイアウト |
| `diff` | 2 つのバイナリを比較（`-a` / `-b`） |
| `lineage` | [保持したバイナリ比較をまたいで関数を追跡する](../binary-diff-lineage.md) |
| `bench` | ベンチマークハーネス（JSON で計測結果を出力） |
| `sigmaker` / `sigmaker --verify` | 静的ライブラリから `.pat` を生成 |
| `emulate` | [ゲストプロセスのエミュレーション](process-emulation.md) |
| `emulate-driver` | [Windows ドライバーエミュレーション](driver-emulation.md) |
| `execution` | [JSON 行で一つの永続ワークロードを制御する](runtime-modules.md) |
| `cpu-capabilities` | [CPU 構成、能力、バックエンドを問い合わせる](cpu-execution.md) |
| `x87-capabilities` | [範囲を限定した x87 の意味能力を報告する](../x87-semantics.md) |
| `translate-object` | [制限した x86-64 部分集合を監査済み AArch64 オブジェクトへコンパイルする](architecture-details.md) |
| `debug` | [リモートデバッグ](../remote-debugging.md) |
| `sigs` | シグネチャパターン（`--auto`） |
| `modules` | 明示的なランタイムモジュール資源の検査または検証 |
| `rename` / `annotate` / `bookmarks` | セッションの注釈 |
| `export` | 結果のエクスポート |
| `arch` | [Python プロセッサープラグインで逆アセンブル結果、制御フローグラフ、擬似コードを表示（Tiny8 と Zenella の例）](architecture-plugins.md) |
| `plugins` | プラグインの一覧表示と実行 |
| `setup-git` / `merge-project` | NeverD プロジェクトの git 共有と三者マージを設定する |

ほとんどの解析コマンドは `--json` に対応しています。`sigs --auto` は、形式、アーキテクチャ、ビット幅に合う同梱のシグネチャセットを選びます（[シグネチャの選択](signature-selection.md)を参照）。`sigs --fetch` はプログラムまたは `.app` と同じ階層の `signature/` に保存します。証明書で署名された macOS 版のみユーザーの Application Support を使います。端末では `sigs --fetch` がダウンロードサイズを表示して確認を求めます。確認を省くには `--yes` を指定します。標準入力が端末でない場合はこの指定が必須です。解析済みの大きなライブラリは、ユーザーのキャッシュディレクトリに保存されます。`NEVERD_SIGNATURE_CACHE` で別のディレクトリを指定でき、`off` でキャッシュを無効にできます。

<!-- i18n-section: sdk-and-plugins -->

## SDK とプラグイン

インテグレーターは `libneverd` の**純粋な C API** を使います。

| ヘッダー | 役割 |
|----------|------|
| `NeverDCAPI.h` | セッション、リフト、逆コンパイル、パッチ、IR / CFG、注釈 |
| `NeverDPlugin.h` | 動的ライブラリプラグインの ABI |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

EVM では、`neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` で Solidity を明示的に選べます。従来の `neverd_decompile_all` は引き続き C を出力します。[EVM の C API の例](evm.md#c-api)を参照してください。

ネイティブ共有ライブラリと Python の `.py` ファイルは同じプラグインライフサイクルを共有し、`<neverd-dir>/plugins`、`~/.neverd/plugins`、`$NEVERD_PLUGIN_PATH` から検出されます。ネイティブのサンプルは `-DNEVERD_BUILD_PLUGINS=ON` でビルドします。ディスクリプター、コールバック、ビルド手順、ABI の規則は[ネイティブプラグインガイド](plugins.md)にまとめています。Python サポートは既定で有効で、`-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF` で無効にできます。型付き SDK とパッケージの手順は [Python プラグインガイド](python-plugins.md)を参照してください。

ローカルの stdio MCP サーバーとプロセスプラグインは [Harness ツールセンター](harness-tools.md) に一度だけ登録します。Harness と外部クライアントには別々にアクセスを許可します。各クライアントに設定するのは MCP ゲートウェイ 1 件だけです。

<!-- i18n-section: contributing -->

## 貢献方法

開発は **`dev`** ブランチに統合されます。[CONTRIBUTING.md](CONTRIBUTING.md) には、セットアップ、Release ビルドと Debug ビルドの違い、スタイル、対象を絞ったテスト、プルリクエストの要件がまとまっています。[アーキテクチャ](architecture.md)、[アーキテクチャの詳細](architecture-details.md)、[実装原則](../development-principles.md)、[テスト](testing.md)、[テストの詳細](testing-details.md)のガイドでは、よくある変更を、それを担うコードとテストスイートに対応付けています。

<!-- i18n-section: license -->

## ライセンス

NeverD は [GNU AGPL バージョン 3 のみ](../../LICENSE)でライセンスされています。対象のコードや改変物を再配布するときは（AI／LLM を使った再利用や LLVM ベースのコード変換も含みます）、著作権表示、ライセンス、保証に関する表示と、[NOTICE](../../NOTICE) にあるプロジェクトの帰属表示およびソースを残してください。要件、適用範囲、例は[帰属表示と引用](ATTRIBUTION.md)にまとめています。追跡できる形で参照するには、ソースファイルと正確なバージョンまたはコミットを引用してください。[CITATION.cff](../../CITATION.cff) はソフトウェアの引用メタデータを提供しますが、引用はライセンス遵守の代わりにはなりません。

LLVM コンポーネントは Apache-2.0 WITH LLVM-exception ライセンスのままです。Capstone などの[サードパーティソース](../../third_party/README.md)も、それぞれのライセンスのままです。

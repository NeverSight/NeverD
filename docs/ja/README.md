**Languages**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← NeverD プロジェクト](project.md)

# NeverD ドキュメント

プロジェクト概要・ビルド・CLI はリポジトリ README にあります。コントリビューター向けの設計・テスト資料をここにまとめています。

Linux または macOS では `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh` でスタンドアロン CLI をインストールまたは更新します。Windows PowerShell では `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` を使います。`NEVERD_CHANNEL=stable` または `NEVERD_VERSION=v3389.0.1` で固定し、続けて `neverd update` を実行できます。nightly `v3389.0.1-nightly.20270101` 以降、macOS 用のスタンドアロン CLI は Developer ID で署名され、Apple の公証を受けています。`curl ... | sh` インストーラーは `neverd-<version>-cli-macos-arm64.tar.xz` を使用し、`neverd-<version>-cli-macos-arm64.zip` は手動でダウンロードできます。`curl ... | sh` でインストールした場合は、そのまま使用できます。ブラウザーで手動ダウンロードした ZIP も、初回実行時に macOS がオンラインで公証を確認するため、`xattr` を実行する必要はありません。CLI パッケージには、どのプラットフォームでもシグネチャデータベースは含まれておらず、必要に応じてダウンロードされます。 CLI パッケージには、Harness のターミナルワークスペースと必要なランタイムも含まれています。`neverd-harness-tui` または短縮名の `ndh-tui` で起動できます。

**デスクトップ版のインストール。** デスクトップ版パッケージは [GitHub Releases](https://github.com/NeverSight/NeverD/releases) からダウンロードできます。nightly `v3389.0.1-nightly.20270101` 以降、macOS では 2 種類のデスクトップ版パッケージを提供しています。

- **署名・公証済み（推奨）：** `neverd-<version>-macos-arm64.pkg` は Developer ID で署名され、Apple の公証を受けています。Gatekeeper の警告は表示されず、`xattr` を実行せずにそのままインストールできます。サイズの大きいシグネチャデータベースは含まれていません。初めてシグネチャを適用するときに、デスクトップワークベンチが GitHub からデータベースをダウンロードして `~/Library/Application Support/NeverD/signature` に保存するかどうかを確認します。このダウンロードにはインターネット接続が必要です。`NEVERD_SIGNATURE_DIR` に既存のシグネチャデータベースがあるディレクトリを設定すると、NeverD はそこから読み込むこともできます。
- **未署名：** `neverd-<version>-macos-arm64.tar.xz` は署名されていませんが、シグネチャデータベースが同梱されているため、オフラインで使用できます。初回起動前に `xattr -dr com.apple.quarantine <path>` を実行してください。

Linux と Windows の完全なデスクトップ版パッケージには、引き続きシグネチャデータベースが同梱されています。

**Windows へのインストール。** お使いのコンピューターに合わせて、`<arch>` に `x64` または `arm64` を選択してください。どちらのデスクトップ版パッケージにもシグネチャデータベースが含まれています。

- **インストーラー（推奨）：** `neverd-<version>-windows-<arch>-setup.exe` を実行します。既定では管理者権限を要求し、すべてのユーザー向けに `%ProgramFiles%\NeverD` へインストールします。現在のユーザーのみを対象に `%LOCALAPPDATA%\Programs\NeverD` へインストールすることもできます。NeverD と NeverD Harness のスタートメニューショートカットが作成され、既定ではデスクトップショートカットの作成と、コマンドラインツールの PATH への追加も行われます。内蔵の更新機能は、新しいインストールパッケージを使ってインストール済みのバージョンを自動的に更新します。新しいインストーラーを手動で実行して上書き更新することもできます。アンインストールするには、Windows の設定 → アプリを使用します。AppData 内のユーザーデータは保持されます。
- **ポータブル ZIP：** `neverd-<version>-windows-<arch>.zip` の内容をすべて空のフォルダーに展開し、`bin\neverd-gui.exe` または `bin\neverd-harness-gui.exe` を実行します。ZIP 版ではショートカットは作成されません。
- **PowerShell CLI：** `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex` を実行すると、ターミナルワークスペースを含むスタンドアロンのコマンドラインツールのみがインストールされます。

Windows パッケージは現在署名されていません。ブラウザーでダウンロードしたインストーラーを初めて実行すると、Windows SmartScreen が不明な発行元の警告を表示することがあります。一度だけ **詳細情報 → 実行** を選択してください。インストール済みのアプリケーションでは、この警告は再び表示されません。PowerShell コマンドによる CLI のインストールでは SmartScreen の警告は表示されません。

**モバイル対応（実験的 CLI）：** `neverd mobile` は [Android](android.md) の APK、DEX、smali から Java を、[iOS](ios.md) の IPA、`.app`、Mach-O からネイティブ C と対応する Objective-C/Swift ソースを復元します。JSON レポートは結果とカバレッジを示します。[モバイル概要](mobile.md)から始め、各プラットフォームのガイドでコマンドと制約を確認してください。

英語のガイドは `docs/` 直下にあります。翻訳は `ar/`、`de/`、`es/`、`fr/`、`it/`、`ja/`、`ko/`、`ru/`、`zh-CN/`、`zh-TW/` に分かれています。各言語のディレクトリにはドキュメント索引 `README.md`、プロジェクト概要 `project.md`、各ガイド、`CONTRIBUTING.md`、`ATTRIBUTION.md`、`roadmap.md` があります。共有画像は `assets/` にあります。

| 文書 | 説明 |
|------|------|
| [プロジェクト説明（日本語）](project.md) | 概要、クイックスタート、ビルド、SDK、CLI |
| [貢献ガイド](CONTRIBUTING.md) | 開発環境、ビルドプロファイル、ワークフロー、スタイル、PR 要件 |
| [アーキテクチャ](architecture.md) | IR 経路、コンポーネント境界、strict lifting、サポート深度、変更箇所 |
| [アーキテクチャの詳細](architecture-details.md) | アーキテクチャガイドの背後にある命令、形式、バックエンドの契約 |
| [実装原則](../development-principles.md) | 実装とレビューにおける検証、エラーの所有、推測的な防御 |
| [命令リファレンス](../instruction-reference.md) | 11 のインターフェイス言語による機械命令の、モデルを使わないローカル説明 |
| [IR リファレンス](../ir-reference.md) | LowIR と MedIR 操作の、モデルを使わないローカル説明 |
| [C プロトタイプなしの広い整数引数](../neverd-highc-unprototyped-arguments.md) | HighC がプロトタイプなし呼び出しへ戻るとき、完全な整数キャリアを残す |
| [共通の終端継続](../neverd-highir-common-terminal-continuations.md) | 任意の接頭辞のあとで同等な HighIR 終端継続を共有する |
| [ガード付きアドレス基底](../neverd-highir-guarded-address-bases.md) | ガードが復号済みアドレス基底をゼロと比較済みならその基底に名前を付ける |
| [共有される間接呼び出し先](../neverd-highir-shared-indirect-call-targets.md) | ガードや引数がまだ使う計算済み間接呼び出し先を残す |
| [リテラル XOR の等価](../neverd-mba-literal-xor-equality.md) | 平坦化されたオペランドを含め、固定幅等価でリテラル XOR を反転する |
| [観測されたフラグ消費者](../neverd-mba-observed-flag-consumers.md) | 共有 MBA 簡約器で単一の観測フラグ窓を射影する |
| [HighC と LLVMC の構造化出口](../neverd-structured-exception-exits.md) | 構造化 C のガード、ループ、例外スコープ出口を読む |
| [x87 の意味契約](../x87-semantics.md) | 命令認識、表現、数値動作、能力問い合わせ、現在の制限 |
| [x87 能力一覧](../x87-capabilities.md) | 実装済み x87 経路、数値精度、アーキテクチャ状態の生成一覧 |
| [オブジェクトインスペクター](object-inspector.md) | CLI、ワークベンチ、SDK によるディスク上のフィールドと物理範囲の確認、検証済みコピーの書き出し |
| [バイナリ比較](../binary-diff.md) | ネイティブ関数、基本ブロック、命令の構造比較と、保存したレポート |
| [バージョン比較グラフ](../binary-diff-lineage.md) | 保存した `.nddiff` レポートを、元のバイナリなしでバージョングラフにまとめる |
| [オフライン関数コーパス](../function-corpus.md) | 既知入口の ELF 関数対、読み取り専用 SDK ビュー、独立した実行確認 |
| [ソースとネイティブオブジェクトのパッチ](source-patching.md) | コンパイラ選択、ネイティブオブジェクト、束縛、例外、公開処理と検証済みプロファイル |
| [ソースパッチの契約](../source-patching-details.md) | ソースパッチガイドの背後にあるコンパイラ、束縛、検証記録 |
| [オフラインモデルセキュリティスキャン](model-scan.md) | GGUF、分割 Safetensors、付属テンプレート、ONNX 構造、ローカル基準モデルとの比較 |
| [オフライン Web 解析](web-analysis.md) | C++ による成果物・ソース・バインディング・マップの検査、メタデータ方針、SDK と現在の検証範囲 |
| [JavaScript の基本書き換え](web-source-rewrite-profile.md) | 明示的なパス、局所置換の検証、厳密な逆変換、検証記録に結び付いたローカル出力 |
| [Bun 単体実行ファイルのプロファイル](web-bun-profile.md) | 範囲を限定した x64/ARM64 の ELF、単一アーキテクチャ Mach-O、PE 抽出、元の範囲と固定テスト素材の出所 |
| [ASAR 抽出プロファイル](web-asar-profile.md) | 格納済み・外部ファイルの取得対応、整合性状態、メンバーの利用側とネイティブ Unicode 依存関係 |
| [Electron 証拠プロファイル](web-electron-profile.md) | 取得した入口パス、マニフェストとソースの範囲、ウィンドウ・ブリッジの証拠と IPC チャネル候補 |
| [HTML ソースプロファイル](web-html-profile.md) | 有界な C++ スクリプト一覧、取得したローカル参照と元のインラインソース位置 |
| [MIPS 解析](mips.md) | MIPS32/64 ELF プロファイル、遅延スロット、整数 ABI、検証、TP-Link ファームウェアの例 |
| [RISC-V と PowerPC](riscv-powerpc.md) | RISC-V と PowerPC の ELF、EFI、モジュールのプロファイル、検証、現在の制限 |
| [SPARC](../sparc.md) | SPARC32 と SPARC64 の ELF 整数サブセット、遅延スロット、レジスタウィンドウ |
| [Xtensa](../xtensa.md) | Xtensa ELF と ESP アプリイメージ、レジスタウィンドウ、リテラルプール、現在の制限 |
| [AVR](../avr.md) | 8 ビット AVR ELF 実行ファイル、レジスタペア、スタックフレーム、プログラムメモリ |
| [Game Boy Advance カートリッジ](../game-boy-advance.md) | 線形カートリッジと明示マルチブートの認識、GPIO ロードを動的に保つカートリッジ I/O、ARM/Thumb 入口、ヘッダー検査、セーブライブラリ ID |
| [Motorola 68000](architecture-details.md#motorola-68000) | ビッグエンディアン 68000 ELF オブジェクト、静的実行ファイル、線形 Mega Drive カートリッジ向けの実験的な整数リフトと C 出力。フラットイメージでは 68010 または 68020 を明示的に選べます |
| [Cell SPU](architecture-details.md#cell-spu) | ローカルストア内の静的なビッグエンディアン ELF32 イメージ向けの実験的な対応。C 出力は整数演算と浮動小数点演算を対象とします。デバイスアクセスには外部ヘルパが必要です |
| [16 ビット NE モジュール](../ne.md) | セグメント化された NE 一覧、ルーチンの C 出力、現在の制限 |
| [テスト](testing.md) | テストスイート、生成 fixture、Unicorn ラウンドトリップ、増分コマンド |
| [テストの詳細](testing-details.md) | テストガイドの背後にあるスイート範囲、fixture、検証記録 |
| [デスクトップワークベンチ](gui.md) | 従来の逆アセンブラ風レイアウト、独立ワーカー、プロジェクトデータベース、多言語対応、MCP 接続 |
| [スタックフレームの修正](../gui-stack-frame.md) | 簡潔表示と完全なスタックレイアウト、ポインタ局所変数、整列、プロジェクトのフレーム修正 |
| [配列、整列、列挙オペランド](../gui-data-presentation.md) | ワークベンチでの配列化、整列化、列挙オペランド編集 |
| [命令ナビゲーション](../gui-instruction-navigation.md) | 即値と命令列の検索、1 命令の確認、物理レジスタの移動 |
| [NeverD Harness](../../tools/neverd-harness/README.md) | プロジェクト会話、モデルプロトコル、解析の委任、移植可能なメモリと GUI チャットプラグイン |
| [Harness ツールセンターと MCP ゲートウェイ](harness-tools.md) | ローカルの MCP サーバーとプロセスプラグインを一元管理し、Harness と外部クライアントに個別に許可を与える |
| [Harness とワークベンチのアーキテクチャ](harness-architecture.md) | 複数の解析対象にまたがる調査、根拠の確認、現在のプロジェクトでの変更レビューの役割分担 |
| [解析イメージのセクション](analysis-sections.md) | C ABI、ワーカー、CLI、ワークベンチによるコードとデータの追加、ネイティブ表示とプロジェクトへの保存 |
| [ライブラリ認識](library-recognition.md) | 証拠に基づく STL、ATL/MFC、COM、libc の識別、プロファイル、元に戻せる C コードの折りたたみ |
| [シグネチャの自動選択](signature-selection.md) | `sigs --auto`、SDK、ワークベンチが使う同梱 FLIRT パックの選択 |
| [Microsoft Windows の型ライブラリ](../microsoft-windows-types.md) | SDK/WDK から Windows のユーザーおよびカーネル型ライブラリを生成し、宣言の優先順位を保つ |
| [再現可能な型ライブラリ日付](../type-generation-reproducibility.md) | 生成した型ライブラリ告知日付のための `SOURCE_DATE_EPOCH` |
| [デスクトップ検証記録](gui-qualification.md) | GUI の実測証拠、パッケージの境界、残るプラットフォーム検証 |
| [インタープリターのソース復元](interpreter-recovery.md) | 実験的な x64 インタープリター特化、HighC/LLVMC 出力、実行前提、証拠と制限; 入れ子ループの証明候補; 明示的な探索予算とバージョン付き C API; 正確なネイティブから LLVM への証明 API |
| [Windows 例外再構築](windows-exception-reconstruction.md) | SEH/C++ サポート表、IR 契約、ネイティブ patch 規則、PE 検証 |
| [CPU 実行とゲスト環境](emulation.md) | バックエンドの選択、ゲスト環境、ネイティブ検証、現在の制限 |
| [CPU 実行](cpu-execution.md) | 構成、機能照会、バックエンド可用性、型付き結果 |
| [リモートデバッグ](../remote-debugging.md) | gdbserver、lldb-server、QEMU などの GDB リモートスタブでプログラムを駆動する |
| [オフライン QEMU 保存検査](../qemu-save-snapshot.md) | 完了した libvirt 保存から採取済みの CPU/APIC フィールド、選択したデバイス状態、上限付き RAM 読み取りを読む |
| [Bitvector 証明バックエンド](solver.md) | オプションの Z3 証明、証明付き合成、独立検査、query export |
| [Linux と Android のカーネルイメージとモジュール](../linux-kernel.md) | ブート形式、シンボルの復元、カーネルのエクスポート、モジュールのリンク、i386 での制限付きスカラー呼び出しと x86-64 および arm64 での制限付き呼び出し |
| [公開済み Android GKI カーネル](android-gki-kernels.md) | 公開済み Android GKI 5.10–6.18 のプロセス、I/O、モジュール契約 |
| [ゲストプロセスのエミュレーション](process-emulation.md) | Linux ELF プロファイル、起動、サービス、制限、テスト |
| [オフライン Linux ネットワーク契約](../linux-network-contracts.md) | ゲストプロセス作業向けの明示的なリゾルバ、TCP/UDP、poll、epoll 入力 |
| [ライブ Linux プロセス観測](../linux-live-proc.md) | モデル化したプロセスの有界な proc ビュー。マップ、タスク、ライブ記述子リンクを含む |
| [明示的な Linux デバイス取引](../linux-device-contracts.md) | 解析入力として与える、記述子所有の ioctl 取引と読み取り専用マップのスナップショット |
| [Android ネイティブエミュレーション](../android-native-emulation.md) | 有界な API 28 ネイティブライブラリプロファイル、明示的な入力、観測可能な失敗 |
| [Android アプリケーションスナップショット](../android-application-runtime.md) | 有界な Android ネイティブ作業向けのアプリケーション、クラスローダ、JNI 実行時入力 |
| [Android ログ読み取り](../android-log-reader.md) | 明示的な liblog スナップショット、テキストとイベントの書き込み、中止記録 |
| [Android ディレクトリ作成](../android-directory-creation.md) | 明示的な親スナップショット向けの有界な noatime tmpfs ディレクトリ提供者 |
| [macOS/iOS プロセス環境](darwin-emulation.md) | Mach-O 起動、デバイスとシミュレータの区別、Darwin サービスとページ規則 |
| [macOS HVF](macos-hvf.md) | ホストと同じ ISA のハードウェア実行、署名権限、パッケージと検証 |
| [Windows ドライバーエミュレーション](driver-emulation.md) | 有界 x64 WDM/KMDF ライフサイクル、要求、ハードウェアシナリオ、SEH、PnP サブセット、バックエンド選択と制限 |
| [ドライバーのプリエンプティブスケジューリング](driver-scheduling.md) | x64 Windows ドライバー向けの任意の決定的プリエンプションと仮想時間 |
| [メモリ安全性スキャン](memory-safety.md) | ヒープ寿命とコピー越境解析：形式ごとの識別契約、シンク／ソースカタログ、判定、予算、JSON スキーマ |
| [ネイティブのメモリ安全性スキャン](memory-safety-scan.md) | 生存期間、初期化、境界、書式文字列検査の CLI とワークベンチのコマンド |
| [プロセスプラグイン SDK](process-plugin-sdk.md) | 独立した Python ヘルパー、プロトコルとサンプル |
| [Tools 層](tools-layer.md) | 厳密なプラグイン呼び出し、固定された利用側ステップと操作記録 |
| [GUI プロセスプラグイン](gui-plugins.md) | マネージャー、メニュー配置、タスク結果とプロセスプロトコル |
| [NPH プロセスプラグインホスト](plugin-host.md) | 共有の所有権、タスク受付、プロトコルとプロセスの寿命 |
| [ネイティブプラグイン](plugins.md) | 純粋 C descriptor ABI、callback と event、build/link workflow、discovery、互換性規則 |
| [Java 成果物の復元](jvm-recovery.md) | JVM クラスファイルのバージョン、JAR 内の選択、型付き IR、メソッド単位の Java 復元 |
| [Python 成果物の復元](python-recovery.md) | CPython のバージョン別対応状況、PyInstaller の構成要素、ネイティブ解析、ソースの検証 |
| [Lua ソース復元](lua-recovery.md) | Lua、LuaJIT、Luau のソース復元と現在の制限 |
| [WebAssembly](../wasm.md) | WebAssembly バイナリモジュールを C へデコンパイルする手順と現在の制限 |
| [.NET アセンブリ](../cil.md) | CLI アセンブリのメソッドを C へデコンパイルする手順と現在の制限 |
| [外部バイトコードプロファイル](../bytecode-profiles.md) | 呼び出し側が指定する命令言語、符号化プロファイル、上限付きの観測 |
| [Python プラグイン](python-plugins.md) | プラグイン作成、セッション／イベント API、分離、テスト、公開 |
| [アーキテクチャプラグイン](architecture-plugins.md) | 同梱の Zenella でファイルを開く方法と Tiny8 の登録方法、逆アセンブル、制御フローグラフ、F5 での疑似コード表示 |
| [モバイル対応の概要](mobile.md) | Android / iOS の入力、ソース出力、CLI の流れと制限 |
| [Android の Java 復元](android.md) | APK（multidex）・DEX・smali ファイル／ディレクトリ → Java。CLI 手順、実行環境、オプション、JSON レポート、エラー処理、検証の限界 |
| [iOS ソース復元](ios.md) | IPA・`.app`・Mach-O → ネイティブ C と対応する Objective-C / Swift ソース。入力選択、メソッド本体と配置、CLI/export、JSON カバレッジレポート、制限と実行検証 |
| [EVM 逆コンパイル](evm.md) | 入力、hardfork、段階 IR、C/LLVM host ABI、Solidity 復元、制限 |
| [Solana SBF 逆コンパイル](sbf.md) | SBF v0-v4、LLVM IR、C/Rust 出力、検証、既知の制限 |
| [固定した Solana SBF コーパス資格](../sbf-corpus.md) | 認証済みプログラム一覧、CALLX 証拠台帳、資格コマンド |
| [ロードマップ](roadmap.md) | 状態：native format、EVM、Solana SBF を実装済み |
| 各言語のドキュメント | 上部の言語リンクから各言語の索引とプロジェクト概要を開けます |
| [パックされた実行ファイルのアンパック](unpack.md) | 有界なゲストプロセスの観測によるパックされた PE32+ イメージの復元：エントリの規則、再構築されたイメージ、識別、制限 |
| [明示的な実行時モジュールと永続実行](runtime-modules.md) | 呼び出し側が渡すバイナリとデバッグファイル、取引的なゲストマップ、JSON 行の実行 |

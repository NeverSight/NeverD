**言語**: [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← ドキュメント索引](README.md)

# アクティブな解析イメージにコードやデータを追加する

> このページは[英語版ガイド](../analysis-sections.md)の要約です。モデル、ワークベンチでの流れ、C ABI とその例、制限、ワーカーの操作、CLI、検証コマンドを掲載しています。一覧表示の回帰の詳細や、キャッシュと永続化の細かい説明は英語版ガイドを参照してください。

解析セクションは、呼び出し側が渡したバイト列を、読み込み済みのネイティブイメージにマップします。`BinaryImage` のセグメント、セクション、シンボルを再利用し、既存のデコーダー、関数解析、LowIR → MedIR → HighIR → HighC のパイプラインをそのまま使うため、元のインポート、シンボル、グローバルは同じイメージに残ります。LLVM IR への変換や新しいデコンパイラーは関与しません。

これは解析データベースの操作です。PE/ELF/Mach-O のヘッダーの書き換え、元の関数のパッチ、渡された機械語の再配置、実行可能な変更済みバイナリのエクスポートは行いません。生成側は、PC 相対の参照も含め、指定した仮想アドレス向けにバイト列をエンコードする必要があります。`source_address` は宣言された出所を記録するだけで、元の関数との等価性を保証するものではありません。

## ワークベンチ

ネイティブバイナリを開き、**編集 → 解析セクションを追加…** を選びます。生のバイナリファイル、未使用の 16 進仮想アドレス、セクション名、アクセス権（`r`、`rw`、`rx`、`rwx`）を指定し、必要ならそのバイト列全体をカバーする関数を 1 つ宣言します。成功するとワークベンチがその位置に移動し、通常の関数リスト、逆アセンブル、CFG、F5 の擬似コードのビューが使えます。検証に失敗するとダイアログはエンジンの診断を表示したまま開いたままになり、古いエンジンではこの操作が無効になり、読み取り専用のプロジェクトではセクションを追加も削除もできません。

**保存** は、バイト列と宣言を、元の入力の SHA-256 に結び付けて `<input>.neverd/analysis-sections.json` に書き込み、**ファイル → データベースにパック** はこのサイドカーを `.nddb` に含めます。入力またはプロジェクトを開くと保存済みのセクションが復元され、ハッシュが一致しない場合やセクションが不正な場合は、現在のセッションを置き換えずに読み込みが失敗します。入力のバイト列は変更されず、**入力ファイルを再読み込み** すると未保存の追加は破棄されます。

## 公開 C ABI

宣言は `include/neverd/sdk/NeverDCAPISession.h` にあり、`NeverDCAPI.h` から取り込まれます。

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

追加と削除は **成功時に 1、失敗時に 0** を返します。失敗したら `neverd_last_error()` を読み、返された文字列は `neverd_free_string()` で解放します。バイトポインターは呼び出しの間だけ借用され、同じセッションへの呼び出しは、他のイメージ編集と同様に直列化する必要があります。1 回の追加で、セクションとその中の任意の数の関数をアトミックに宣言できます。ロード済みの x64 セッションの例を示します。

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

実際のイメージで使われていないアドレスを選んでください。データセクションでは `functions` を省略します。サイズは正のバイト数で、アドレス、オフセット、ソースアドレスは **16 進数の文字列** です。これにより 64 ビット値が JSON を通しても保たれます。関数の範囲は渡したデータに収まる必要があり、他の宣言と重なってはいけません。

クエリは `schema: "neverd.analysis-sections.v1"` と `sections` 配列を返し、各セクションには `size` が加わり、`include_data` が 0 以外なら `data_hex` とルートの `sample_sha256` も加わります。エクスポートした記述を追加に渡す前に `size` と `data_hex` を取り除き、デコード済みのバイト列は別に渡します。`neverd_analysis_sections_import_json()` は、完全なエクスポートとその元の SHA-256 を検証してから、現在のセクションをアトミックに置き換えます。後ろのセクションが不正でも、稼働中のイメージは変わりません。C ABI はサイドカーを読み書きしないため、永続化は呼び出し側またはワーカーの境界で明示的に行います。

## 検証と制限

検証の対象は、マップ済みのセグメントやセクションとの名前や範囲の衝突、アドレスのオーバーフローとターゲットの幅、アクセス権の文字列、シンボルの衝突、関数の範囲、デコード可能な先頭命令で、AArch64 のエントリには 4 バイト境界が必要です。サポートされるアーキテクチャーは **x86、x64、AArch64** で、それ以外は明示的に失敗します。検証を通った関数でも、後から未対応のセマンティクスに当たることがあり、通常の解析は既存のエラーとして報告します。

1 セッションあたりの上限は、追加 128 回、実体化したバイト 64 MiB、宣言した関数 4096 個です。暗黙のゼロ埋めはなく、元のファイルのオフセットもありません。削除できるのは、この API で作成したセクションだけです。セクションのクエリは、これらのバイト列について `file_sz: 0` とは別に `materialized_sz` を報告するため、一覧を扱う側は追加されたコードやデータと未初期化の領域を区別できます。編集に成功するとパイプライン、検出、文字列、検索のキャッシュが破棄され、検証に失敗してもイメージは変更されません。セクションと衝突する PDB、DWARF、MAP ファイルは拒否され、セッションはそのままです。

## ワーカーと GUI の統合

ワーカーは 3 つの操作を提供します。

| 操作 | ペイロード | 結果 |
| --- | --- | --- |
| `analysis_sections` | `{}` | バージョン付きのセクション記述（バイト列なし） |
| `analysis_section_add` | 記述と、`path` または `data_hex` のどちらか一方のみ | 更新後のメタデータ |
| `analysis_section_remove` | `{"name":".recovered"}` | 更新後のメタデータ |

`path` は生のバイト列への UTF-8 パスで、IPC を通さずにセッションの上限まで扱えます。インラインの 16 進数は、既存の 8 MiB のフレーム上限の対象のままです。バッチの関数には、C ABI と同じ `functions` 配列を使います。追加と削除にはライターセッションが必要で、リビジョンを 1 つ発行し、拒否された場合はリビジョンが保たれます。`metadata.analysis_sections_supported` はエンジンの対応を示すので、古いエンジンでも従来の閲覧操作は使えます。GUI 側の呼び出しは `Session::addAnalysisSection()` と `Session::removeAnalysisSection()` を使います。

バックグラウンド解析のスナップショットは、未保存のコードを含む現在の追加分を、1 つのワーカーフレームに 16 進数で入れて読み取り専用の解析ワーカーへ渡します。フレームに収まらない追加分は、バイト列をエンコードする前に `budget_exceeded` でバックグラウンド解析を失敗させます。

## CLI

スタンドアロンの CLI は、ワークベンチと同じライブラリとサイドカーを使います。

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` は、上で示した `neverd.analysis-section.v1` の記述です。編集フラグがなければ、コマンドは追加分を一覧表示します。追加には記述と生のバイト列ファイルの両方が必要で、追加と削除は同時に指定できません。編集に成功すると入力のサイドカーをアトミックに公開し、失敗した場合は保存済みの状態に手を触れません。

CLI は、保存済みの状態を復元する **前** にプロジェクトのライターロックを取得するため、GUI やワーカーがそのリースを持っている間は編集を拒否します。読み取りコマンドにリースは不要です。既存の `.nddb` はそれ自身の保存済みスナップショットのままで、このコマンドはそれを作成も編集もしません。

## 検証コマンド

`NeverDWorkerAnalysisSections` は実際の共有ライブラリを直接および IPC 経由でテストし、`NeverDGuiAnalysisSections` は実際のワーカーに対して本番の「解析セクションの追加」ダイアログを操作し、`NeverDAnalysisSectionsCLI` は x64 と AArch64 の PE32、PE64、ELF にわたって実際の追加、一覧、削除のサブプロセスを実行します。

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```

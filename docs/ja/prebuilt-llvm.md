**言語**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← ドキュメント索引](README.md)

# ビルド済み LLVM パッケージ

> このページは[英語版ガイド](../prebuilt-llvm.md)の要約です。CMake のオプション、リリースアセット、検証とキャッシュ、リビジョンの規則、公開コマンドを収録しています。

NeverD は既定で LLVM フォーク（`third_party/llvm-project`）をソースからビルドし、最初の configure には 30〜60 分かかることがよくあります。ビルド済みパッケージを使うと、この手順を省けます。短い説明は[プロジェクト概要](project.md)にあります。

## パッケージを使う

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

CMake は、実行したホストに合ったアセットを選びます。

| ホスト | リリースアセット |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

手動実行の `CI` ワークフローは、既定で LLVM サブモジュールをソースからビルドします。公開済みのパッケージを検証するには、`use_prebuilt_llvm` を `true` にします。

## 検証とキャッシュ

- 各アーカイブは展開前に検証します。`cmake/NeverDLLVMPrebuilt.cmake` に固定されたダイジェストと照合し、固定値が対象にしないタグは、公開された `.sha256` ファイルと照合します。検証後は `~/.cache/neverd-llvm/<tag>/<arch>/`（`NEVERD_LLVM_PREBUILT_CACHE_DIR` で指定したパスでも可）に展開します。
- 固定された既定のパッケージでは、パッケージ内の `BUILDINFO.txt` も LLVM サブモジュールの正確なコミットを示している必要があります。古いアーカイブや再公開されたアーカイブは、展開前に失敗します。
- リリースビルドは macOS と Linux で ccache を使い、Windows の clang-cl ビルドでは GitHub Actions のキャッシュバックエンドで sccache を使います。コンパイラキャッシュは再ビルドを速めるだけで、リリースアセットとしては公開しません。

## パッケージのリビジョン

- 既定は `neverd-llvm-v23.0.0-r25` です。Git タグ、リリース対象、ソースコミット、3 つのアーカイブのダイジェストが、変更不可でリビジョン付きのソースピンを構成します。リビジョンごとに専用のキャッシュディレクトリを持ちます。
- 旧来のベースタグ、または `neverd-llvm-v23.0.0-r1` から `neverd-llvm-v23.0.0-r24` までのいずれかをキャッシュしているビルドディレクトリは、`NEVERD_LLVM_PREBUILT_SHA256` を明示していない限り、自動的に `r25` へ移行します。

## 新しいリビジョンを公開する

LLVM が `23.0.0` のまま LLVM フォークが変わったら、既存のリリースを上書きしたり LLVM バージョン `23.0.1` を作ったりせず、次のリビジョン（`neverd-llvm-v23.0.0-r26`、その次は `-r27`）を公開します。

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

ワークフローが成功したら、`cmake/NeverDLLVMPrebuilt.cmake` の既定タグ、固定コミット、3 つのダイジェストをまとめて更新します。`overwrite_existing_assets` は旧来の復旧専用で、通常の手順ではオフのままにします。

## 監査

リビジョンを確認するには、`Prebuilt LLVM Audit` ワークフローを手動で実行します。`scripts/audit_prebuilt_llvm_release.py` を実行し、ソースピンを、GitHub 上の現行リリースおよび公開済みの各チェックサムサイドカーと比較します。

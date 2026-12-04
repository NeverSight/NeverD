**语言**：[English](../prebuilt-llvm.md) | [简体中文](prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← 文档索引](README.md)

# 预编译 LLVM 包

> 本页是[英文指南](../prebuilt-llvm.md)的精简版，保留 CMake 选项、发布资产、校验与缓存、修订规则和发布命令。

NeverD 默认从源码构建其 LLVM fork（`third_party/llvm-project`），首次配置通常需要 30–60 分钟。预编译包可以跳过这一步。[项目概览](project.md)中有简要说明。

## 使用预编译包

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

CMake 会按运行它的主机选择发布资产：

| 主机 | 发布资产 |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

手动触发的 `CI` 工作流默认从源码构建 LLVM 子模块；将 `use_prebuilt_llvm` 设为 `true`，即可改为验证已发布的包。

## 校验与缓存

- 每个归档在解压前都要校验：先对照 `cmake/NeverDLLVMPrebuilt.cmake` 中固定的摘要；固定值未覆盖的标签，则对照其发布的 `.sha256` 文件。校验通过后解压到 `~/.cache/neverd-llvm/<tag>/<arch>/`，或 `NEVERD_LLVM_PREBUILT_CACHE_DIR` 指定的路径。
- 对于固定的默认版本，包内的 `BUILDINFO.txt` 还必须写明确切的 LLVM 子模块提交。过期或被重新发布的归档会在解压前失败。
- 发布构建在 macOS 和 Linux 上使用 ccache，Windows clang-cl 构建使用以 GitHub Actions 缓存为后端的 sccache。编译器缓存只加速重新构建，从不作为发布资产发布。

## 包修订

- 默认版本是 `neverd-llvm-v23.0.0-r25`。它的 Git 标签、发布目标、源码提交和三个归档摘要共同构成一个不可变、带修订号的源码固定项；每个修订都有自己的缓存目录。
- 缓存了旧版基础标签，或 `neverd-llvm-v23.0.0-r1` 至 `neverd-llvm-v23.0.0-r24` 中任意一个的构建目录，会自动迁移到 `r25`，除非它们还显式设置了 `NEVERD_LLVM_PREBUILT_SHA256`。

## 发布新修订

如果 LLVM fork 有变化而 LLVM 仍报告 `23.0.0`，请发布下一个修订（`neverd-llvm-v23.0.0-r26`，然后是 `-r27`），不要覆盖已有发布，也不要自造 LLVM 版本 `23.0.1`：

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

工作流成功后，请一并更新 `cmake/NeverDLLVMPrebuilt.cmake` 中的默认标签、固定提交和全部三个摘要。`overwrite_existing_assets` 只用于旧版恢复，正常流程中保持关闭。

## 审计

手动运行 `Prebuilt LLVM Audit` 工作流来检查某个修订。它会运行 `scripts/audit_prebuilt_llvm_release.py`，把源码固定项与线上的 GitHub 发布以及每个已发布的校验和附属文件逐一比对。

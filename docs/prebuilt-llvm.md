**Languages**: [English](prebuilt-llvm.md) | [简体中文](zh-CN/prebuilt-llvm.md) | [繁體中文](zh-TW/prebuilt-llvm.md) | [日本語](ja/prebuilt-llvm.md) | [한국어](ko/prebuilt-llvm.md) | [Français](fr/prebuilt-llvm.md) | [Deutsch](de/prebuilt-llvm.md) | [Español](es/prebuilt-llvm.md) | [Italiano](it/prebuilt-llvm.md) | [Русский](ru/prebuilt-llvm.md) | [العربية](ar/prebuilt-llvm.md)

# Prebuilt LLVM packages

NeverD builds its LLVM fork (`third_party/llvm-project`) from source by default, and the first configure often takes 30–60 minutes. A prebuilt package skips that step. This guide covers selecting and verifying a package, its caches, and how maintainers publish a new revision. The [README](../README.md#building) has the short version.

## Use a package

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

The manual `CI` workflow builds the LLVM submodule from source by default. Set `use_prebuilt_llvm` to `true` to validate the published packages instead.

CMake selects the package for the host that runs it:

| Host | Release asset |
|------|---------------|
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

## Verification and caches

Each archive is checked against the digest pinned in `cmake/NeverDLLVMPrebuilt.cmake`, or against its published `.sha256` file for a tag those pins do not describe, before it is extracted under `~/.cache/neverd-llvm/<tag>/<arch>/` (or the path set by `NEVERD_LLVM_PREBUILT_CACHE_DIR`). For the pinned default, the package's `BUILDINFO.txt` must also name the exact LLVM submodule commit. A stale or republished archive fails before extraction.

The release build uses ccache on macOS and Linux. Windows clang-cl builds use sccache with the GitHub Actions cache backend. Compiler caches only speed up rebuilds and are never published as release assets.

## Package revisions

The default is the package revision `neverd-llvm-v23.0.0-r25`. Unlike the legacy mutable base tag, its Git tag, release target, source commit and three archive digests form one revisioned source pin that NeverD treats as immutable. Each revision has its own cache directory; the current default lives under `.cache/neverd-llvm/neverd-llvm-v23.0.0-r25`.

Existing build directories that still cache the legacy base tag, or any of `neverd-llvm-v23.0.0-r1` through `neverd-llvm-v23.0.0-r24`, move to `r25` automatically unless they also provide an explicit `NEVERD_LLVM_PREBUILT_SHA256` override.

## Publish a new revision

If the LLVM fork changes while LLVM still reports `23.0.0`, publish the next package revision—`neverd-llvm-v23.0.0-r26`, then `-r27`—rather than overwriting an existing release or inventing LLVM version `23.0.1`:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

After the workflow succeeds, update the default tag, the pinned commit and all three digests in `cmake/NeverDLLVMPrebuilt.cmake` together. `overwrite_existing_assets` exists only for legacy recovery; the normal revision workflow leaves it off.

## Audit

Run the `Prebuilt LLVM Audit` workflow manually to check a package revision. It invokes `scripts/audit_prebuilt_llvm_release.py` to compare the source pin with the live GitHub release and each published checksum sidecar.

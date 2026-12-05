**언어**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← 문서 색인](README.md)

# 사전 빌드된 LLVM 패키지

> 이 문서는 [영문 가이드](../prebuilt-llvm.md)를 요약한 것입니다. CMake 옵션, 릴리스 자산, 검증과 캐시, 리비전 규칙, 게시 명령을 담고 있습니다.

NeverD는 기본적으로 LLVM 포크(`third_party/llvm-project`)를 소스에서 빌드하며, 처음 구성할 때 보통 30–60분이 걸립니다. 사전 빌드된 패키지를 쓰면 이 단계를 건너뛸 수 있습니다. 간단한 설명은 [프로젝트 개요](project.md)에 있습니다.

## 패키지 사용하기

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26
cmake --build build
```

CMake는 실행되는 호스트에 맞는 자산을 선택합니다.

| 호스트 | 릴리스 자산 |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

수동 `CI` 워크플로는 기본적으로 LLVM 서브모듈을 소스에서 빌드합니다. 게시된 패키지를 대신 검증하려면 `use_prebuilt_llvm`을 `true`로 설정하세요.

## 검증과 캐시

- 각 아카이브는 압축을 풀기 전에 검증합니다. `cmake/NeverDLLVMPrebuilt.cmake`에 고정된 다이제스트와 대조하고, 고정 값이 다루지 않는 태그는 게시된 `.sha256` 파일과 대조합니다. 검증을 통과하면 `~/.cache/neverd-llvm/<tag>/<arch>/`(또는 `NEVERD_LLVM_PREBUILT_CACHE_DIR`로 지정한 경로) 아래에 압축을 풉니다.
- 고정된 기본 패키지는 패키지 안의 `BUILDINFO.txt`도 정확한 LLVM 서브모듈 커밋을 명시해야 합니다. 오래되었거나 다시 게시된 아카이브는 압축을 풀기 전에 실패합니다.
- 릴리스 빌드는 macOS와 Linux에서 ccache를, Windows clang-cl 빌드에서는 GitHub Actions 캐시 백엔드를 쓰는 sccache를 사용합니다. 컴파일러 캐시는 재빌드만 빠르게 하며 릴리스 자산으로 게시되지 않습니다.

## 패키지 리비전

- 기본값은 `neverd-llvm-v23.0.0-r26`입니다. Git 태그, 릴리스 대상, 소스 커밋, 아카이브 다이제스트 세 개가 하나의 불변 리비전 소스 고정 값을 이룹니다. 리비전마다 별도의 캐시 디렉터리를 가집니다.
- 예전 기본 태그나 `neverd-llvm-v23.0.0-r1`부터 `neverd-llvm-v23.0.0-r25`까지 중 하나를 캐시한 빌드 디렉터리는 `NEVERD_LLVM_PREBUILT_SHA256`을 명시하지 않았다면 자동으로 `r26`로 옮겨집니다.

## 새 리비전 게시하기

LLVM이 계속 `23.0.0`을 보고하는데 LLVM 포크가 바뀌면, 기존 릴리스를 덮어쓰거나 LLVM 버전 `23.0.1`을 만들지 말고 다음 리비전(`neverd-llvm-v23.0.0-r27`, 그다음 `-r28`)을 게시하세요.

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r27 \
  -f overwrite_existing_assets=false
```

워크플로가 성공하면 `cmake/NeverDLLVMPrebuilt.cmake`의 기본 태그, 고정 커밋, 다이제스트 세 개를 함께 갱신합니다. `overwrite_existing_assets`는 예전 방식의 복구에만 쓰며 일반 절차에서는 끕니다.

## 감사

리비전을 점검하려면 `Prebuilt LLVM Audit` 워크플로를 수동으로 실행하세요. `scripts/audit_prebuilt_llvm_release.py`를 실행해 소스 고정 값을 GitHub의 실제 릴리스 및 게시된 각 체크섬 사이드카와 비교합니다.

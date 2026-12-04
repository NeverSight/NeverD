**언어**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 2475d8d2c394946ac20b98f03b1d2ef7333466114ddfb37363bc53ab5c988fc6 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**AI 친화적인 바이너리 분석·디컴파일 엔진 — 1:1 리프트, LLVM 기반**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; C + Python SDK

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#빌드)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk와-플러그인)

[문서](README.md) · [Android](android.md) · [iOS](ios.md) · [로드맵](roadmap.md) · [기여](CONTRIBUTING.md)

</div>

---

> GitHub 저장소 홈은 항상 영어 `README.md`를 표시합니다. 위 언어 링크로 지역화 버전을 보세요.

<!-- i18n-section: acceptable-use -->

## 허용되는 사용

AI 보조 역공학은 이제 클라이언트 보호를 공개된 상태에서 재현할 수 있을 만큼 복원해 냅니다. 그런 결과가 공개되면, 클라이언트를 계속 지키는 쪽은 방어하기가 더 어려워집니다. 클라이언트 보안 생태계를 위해, 클라이언트 보호를 돌파하거나 무력화하거나 파괴하는 방법, 코드, 설명을 NeverD로 공개하지 마세요.

보안과 관련된 작업에서는 NeverD를 악성코드 분석에만 사용하세요. 시스템 침입, 서비스 방해나 파괴, 데이터나 자격 증명 탈취, 그 밖에 네트워크 보안을 해치는 행위에 사용하지 마세요. 사용자는 적용되는 법을 지키고 오용의 결과를 스스로 집니다. 작성자와 기여자는 그 결과를 지지 않습니다.

NeverD는 [GNU AGPL 버전 3](../../LICENSE)으로 공개됩니다. 그 라이선스는 보증을 부인하고 책임을 제한합니다. 이 고지는 그 라이선스를 바꾸지 않습니다.

<!-- i18n-section: overview -->

## 개요

NeverD는 **1:1 명령어 수준 리프트**를 중심으로 한 네이티브 및 스마트 컨트랙트 분석·디컴파일 엔진입니다. **PE**, **ELF**, **Mach-O**, legacy **EVM** bytecode와 Solana **SBF ELF** program을 로드합니다. native target은 [Capstone](https://www.capstone-engine.org/)으로 decode하고 EVM/SBF는 전용 version-aware decoder와 staged IR을 사용합니다. 모든 경로는 hand-written semantics입니다. 지원 instruction은 **LLVM IR**, **C**, **SBF Rust**, **EVM Solidity reconstruction**, 또는 native의 **재작성 binary**에서 observable behavior를 보존합니다.

**strict는 기본 ON**입니다. lifter가 없는 명령어는 `UnliftedInstruction`을 던지며, 건너뛰기·추측·조용한 `NOP` 변환을 하지 않습니다.

CLI, 통합, AI 에이전트는 **순수 C API**로 동일한 엔진 **`libneverd`**를 사용하며 Capstone, LLVM, 내부 C++에 직접 링크하지 않습니다.

사용법, 지원 계약과 제한은 [EVM](evm.md), [Solana SBF](sbf.md), [모바일 소스 복원](mobile.md), 실험적 [인터프리터 소스 복원](interpreter-recovery.md) 가이드를 참고하세요.

<!-- i18n-section: why-neverd -->

## 왜 NeverD인가?

- **1:1 의미론** — 손수 작성 lifter; 기본 strict에서 미지원 명령어는 예외
- **LLM 친화적** — 구조화 C, LLVM IR, JSON 분석을 순수 C API로 노출하며 오류는 결정적
- **하나의 파이프라인, 여러 출구** — `lift` → LLVM IR · `decompile` → C/Solidity/Rust · `patch` → 네이티브 바이너리 재작성
- **바이너리 재작성** — PE / ELF / Mach-O, section 트램폴린 또는 inplace
- **분석 도구 모음** — CLI, 디버그 정보, 시그니처, 플러그인, 선택적 난독화 패스

<!-- i18n-section: supported-targets -->

## 지원 대상

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

> 표의 모든 셀은 구현되어 있지만 통합 테스트 깊이는 서로 다릅니다. 자세한 내용은 [아키텍처 범위 표](architecture.md#support-and-test-depth)를 참고하세요. 현대 macOS는 과거 i386 실행 파일을 링크할 수 없으므로 Mach-O i386에는 `thin` 재배치 가능 객체를 사용합니다.

**MIPS ELF**의 디스어셈블, 제어 흐름 복원, C 및 LLVM 출력을 지원합니다. SDK는 NeverSight LLVM의 Mips 백엔드로 지원 대상 함수를 재배치 가능한 ELF 오브젝트로 다시 컴파일하며 원래 바이트 순서와 호출 규약(o32, n32, n64)을 유지합니다. 고정 주소 실행 파일과 PIE는 정적 링크와 동적 링크를 모두 지원합니다. 원래 오브젝트, 라이브러리 및 링커 스크립트가 있으면 `neverd patch --relink`로 수정한 함수를 별도 섹션에 배치하거나 원래 크기 한도 안에서 같은 주소에 유지할 수 있습니다. 공유 라이브러리를 갱신하려면 매니페스트에 `"shared": true`를 지정합니다. [MIPS 프로필 및 네이티브 출력(영문)](../mips.md)

실험적 정수 ELF 대상은 엄격한 명령어 리프팅, 제어 흐름 그래프 복원, 구조화된 C 출력, LLVM IR 출력 및 LLVM IR에서 생성한 C 출력을 지원합니다.

| 대상 | 검증된 ELF 프로필 |
|---|---|
| RISC-V | 리틀 엔디언 RV32 (ILP32, ILP32D) 및 RV64 (LP64, LP64D). ELF 정보에 따라 M, A, 정수 C 또는 개별 Zmmul, Zaamo, Zalrsc, Zca 확장을 선택합니다. ELF ISA 속성에 따라 Zba 1.0, Zbb 1.0, Zbs 1.0 및 Zicond 1.0도 활성화됩니다. Zicntr 2.0은 `rdcycle`, `rdtime`, `rdinstret`를 지원하며 RV32에서는 각 카운터의 상위 32비트도 읽을 수 있습니다. Zbkb 1.0은 `pack`과 `packh`를 지원하며 RV64에서는 `packw`도 지원합니다. 두 비트 폭 모두 `brev8`을 지원하며 RV32에서는 `zip`과 `unzip`도 지원합니다. Zbkb만으로도 Zbb와 공유하는 논리 연산, 회전 명령과 `andn`, `orn`, `xnor`, `rev8`을 사용할 수 있으며 RV64에서는 워드 회전도 지원합니다. Zcb 1.0의 압축 정수 로드, 저장 및 산술 명령을 지원합니다. Zihpm 2.0에서는 `hpmcounter3`부터 `hpmcounter31`까지 읽을 수 있으며 RV32에서는 각 카운터의 상위 32비트도 읽을 수 있습니다. Zicsr는 `mvendorid`부터 `mconfigptr`까지의 머신 정보 CSR 읽기를 지원합니다. `misa`도 읽고 쓸 수 있습니다. `mcycle`과 `minstret`를 읽을 수 있으며 RV32에서는 `mcycleh`와 `minstreth`도 읽을 수 있습니다. |
| PowerPC | 빅 엔디언 및 리틀 엔디언 PPC32 System V와 PPC64 ELFv1/ELFv2. PPC32는 secure PLT와 기존 BSS-PLT를 통한 모듈 간 호출을 지원합니다. 두 PPC64 ABI 모두 PLT를 통한 모듈 간 호출과 TOC 전환을 지원합니다. ELFv1은 함수 디스크립터를 사용하고 ELFv2는 전역 및 지역 진입점을 지원합니다. 검증된 스칼라 연산에는 부호 있는 나눗셈과 부호 없는 나눗셈, 곱의 상위 워드를 반환하는 곱셈, 오버플로를 표시하는 곱셈이 포함되며, 이 연산들이 CR0와 XER에 미치는 영향도 검증했습니다. PPC64는 접두사가 있는 POWER10 정수 덧셈, 로드, 스토어 명령도 지원합니다. VMX의 `vaddubm`, `vadduhm`, `vadduwm`은 각각 8, 16, 32비트 부호 없는 요소를 더하고 각 요소의 너비를 넘는 비트는 버립니다. 같은 요소 너비의 모듈러 뺄셈 명령은 `vsububm`, `vsubuhm`, `vsubuwm`입니다. `vaddcuw`와 `vsubcuw`는 각 부호 없는 워드의 덧셈과 뺄셈에서 발생하는 캐리를 반환합니다. VMX 논리 명령으로 `vand`, `vandc`, `vor`, `vxor`, `vnor` 명령을 지원합니다. VMX는 부호 있는 바이트, 하프워드, 워드와 부호 없는 바이트, 하프워드, 워드의 원소별 최솟값과 최댓값도 지원합니다. POWER8 VMX는 64비트 요소에 대해 `vaddudm`, `vsubudm`, `vminud`, `vmaxud`, `vminsd`, `vmaxsd`를 지원합니다. VMX는 부호 있는 바이트, 하프워드, 워드 및 부호 없는 같은 크기의 원소별 평균을 올림합니다. `vaddubs`, `vadduhs`, `vadduws`는 각각 부호 없는 바이트, 하프워드, 워드를 포화 덧셈하고 VSCR[SAT]를 갱신합니다. 대응하는 뺄셈 명령 `vsububs`, `vsubuhs`, `vsubuws`도 포화 시 SAT를 설정합니다. |

이 프로필의 네이티브 코드 재작성은 향후 과제입니다. [RISC-V 및 PowerPC 지원 범위(영문)](../riscv-powerpc.md)

legacy EVM bytecode는 native container와 독립적으로 지원합니다. Frontier부터 Fusaka까지
assigned opcode 150개가 전용 Low/Med/High IR, verified LLVM `i256`, C23
`_BitInt(256)`, Solidity output으로 이어집니다. [EVM 디컴파일](evm.md)을 참고하세요.

Solana SBF v0-v4 ELF 프로그램은 전용 strict loader, 완전한 버전별 ISA metadata,
Low/Med/High IR, 검증된 LLVM, portable C11, 안전한 stable Rust를 사용합니다.
[Solana SBF 디컴파일](sbf.md)을 참고하세요.

<!-- i18n-section: mobile-source-recovery -->

### 모바일 소스 복원

실험적 `neverd mobile` CLI는 다음 모바일 입력과 소스 출력을 지원합니다.

| 플랫폼 | 입력 | 출력 |
|--------|------|------|
| [Android](android.md) | APK(multidex 포함), DEX, smali 파일/디렉터리 | Java 및 JSON 보고서 |
| [iOS](ios.md) | IPA, `.app`, Mach-O(arm64 / x86_64) | 네이티브 C, 지원되는 Objective-C / Swift 소스 및 JSON 커버리지 보고서 |

복원은 지원하는 코드 패턴에 따라 달라집니다. 범위와 제한은 [모바일 개요(영어)](../mobile.md) 및 플랫폼별 가이드를 참고하세요.

<!-- i18n-section: cpu-workloads -->

### CPU 실행과 게스트 환경

NeverD는 CPU 백엔드와 게스트 OS 모델을 분리하여 제한된 프로세스, Android 네이티브 라이브러리와 x64 Windows 드라이버를 실행합니다. Unicorn은 x64/ARM64 소프트웨어 실행을 제공하며, 같은 ISA의 호스트는 KVM(Linux), WHP(Windows), HVF(macOS)를 사용할 수 있습니다. 지원 환경, 검증과 제한은 [CPU 실행과 게스트 워크로드](emulation.md)를 참고하세요.

<!-- i18n-section: how-it-works -->

## 동작 방식

```text
Binary (PE / ELF / Mach-O)
  → Loader + DebugInfo
  → Capstone decode
  → LowIR     architecture-neutral NdOps · CFG
  → MedIR     types · ABI · calls · memory · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (-llvm)
       └─ patch       MedIR → LLVM IR → codegen → binary

EVM (raw / hex / compiler artifact)
  → runtime normalization + hardfork-aware decode
  → EVM LowIR → EVM stack-SSA MedIR → recovered EVM HighIR
       ├─ lift        → verified LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) 또는 Solidity reconstruction

Solana SBF ELF (v0-v4)
  → 버전 인식 legacy/strict loader + verifier
  → SBF LowIR → 정규화 MedIR → 복구된 SBF HighIR
       ├─ lift        → 검증된 LLVM i64 runtime ABI
       └─ decompile   → portable C11 또는 안전한 stable Rust
```

| 단계 | 역할 |
|------|------|
| **LowIR** | 약 77종 `NdOp` + CFG |
| **MedIR** | 타입, 호출 규약, 메모리 모델, SSA |
| **HighIR** | 구조화 제어 흐름(`if` / `while` / `for`) |
| **LLVM** | 최적화, C 출력, 또는 기계어 생성 |

<!-- i18n-section: quick-start -->

## 빠른 시작

```bash
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# 파이프라인
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch -hello -o patched binary

# 프로그램 자체 언어(C++, Rust, Go, C)로 된 의사 코드
./build/bin/neverd decompile --language=source -o out.rs rust-binary
./build/bin/neverd decompile --language=cpp -o out.cpp cpp-binary
./build/bin/neverd decompile --language=go --func main.main go-binary

# 읽기용 고속 의사 코드(별도 명령, 재컴파일 불가)
./build/bin/neverd fast-decompile -o fast.c binary

# 단일 네이티브 함수의 선택적 변환 (일반 HighC는 이 단계를 건너뜁니다)
./build/bin/neverd decompile --func main --symbolic-simplify -o enhanced.c binary
./build/bin/neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
./build/bin/neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# EVM
./build/bin/neverd lift contract.evm -o contract.ll
./build/bin/neverd decompile --language=c contract.evm -o contract.c
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol

# Solana SBF
./build/bin/neverd info program.so
./build/bin/neverd lift program.so -o program.ll
./build/bin/neverd decompile --language=c program.so -o program.c
./build/bin/neverd decompile --language=rust program.so -o program.rs

# Android / iOS 소스 복원 (실험적)
./build/bin/neverd mobile app.apk -o recovered-android
./build/bin/neverd mobile App.ipa -o recovered-ios

# 분석
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
./build/bin/neverd sym-explore --func 0x401000 --expressions binary
./build/bin/neverd scan binary
./build/bin/neverd sigs --auto binary
```

빌드 시 시그니처 라이브러리는 `build/bin/signatures/`에 설치됩니다. `sigs --auto`는 포맷·아키텍처·비트 너비로 세트를 고릅니다. PE 파일의 Rich 헤더가 링커의 Visual Studio 릴리스를 알려 주면 그 릴리스의 `vs<year>.pat`와 어느 릴리스에도 속하지 않는 파일만 불러옵니다. `--sig-base <dir>`는 다른 시그니처 트리에서 같은 방식으로 고릅니다. 1 MiB 이상인 패턴 파일은 한 번만 파싱됩니다. 그 모듈은 사용자 캐시 디렉터리의 `neverd/signatures`에 보관되고 이후 로드에서는 매핑됩니다. `NEVERD_SIGNATURE_CACHE`로 다른 디렉터리를 지정하거나 `off`로 캐시를 끌 수 있습니다.

<!-- i18n-section: building -->

## 빌드

**요구 사항:** CMake ≥ 3.20 · Ninja · C++20 컴파일러 · Git submodule(LLVM fork + Capstone)

```bash
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

첫 configure는 LLVM fork를 로컬 빌드합니다(보통 30–60분). 이후는 증분입니다. 프리셋: `CMakePresets.json` → `release` / `relwithdebinfo` / `debug`.

<details>
<summary><strong>사전 빌드 LLVM · 산출물 · 테스트 · CMake 옵션</strong></summary>

<br>

**사전 빌드 LLVM**

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

수동 `CI` 워크플로는 기본적으로 LLVM 서브모듈을 소스에서 빌드합니다. 공개된 패키지를 검증하려면 `use_prebuilt_llvm`을 `true`로 설정합니다.

공개 패키지는 CMake를 실행하는 호스트에 따라 선택됩니다:

| 호스트 | 릴리스 자산 |
|--------|-------------|
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

각 아카이브는 `~/.cache/neverd-llvm/<tag>/<arch>/` 또는 `NEVERD_LLVM_PREBUILT_CACHE_DIR` 경로에 압축을 풀기 전에 `cmake/NeverDLLVMPrebuilt.cmake`에 고정된 다이제스트로 검증됩니다. 고정 정보에 없는 태그는 게시된 `.sha256`을 사용합니다. 기본 고정 버전은 `BUILDINFO.txt`의 LLVM 서브모듈 커밋도 정확히 일치해야 합니다. 릴리스 빌드는 macOS/Linux에서 ccache, Windows clang-cl에서 sccache와 GitHub Actions 캐시를 사용합니다. 컴파일러 캐시는 재빌드만 가속하며 릴리스 자산으로 게시하지 않습니다.

기본 패키지 리비전은 `neverd-llvm-v23.0.0-r25`입니다. Git 태그, 릴리스 대상, 소스 커밋, 아카이브 세 개의 다이제스트를 하나의 변경 불가 소스 리비전으로 고정합니다. 이전 기본 태그, `neverd-llvm-v23.0.0-r1`, `neverd-llvm-v23.0.0-r2`, `neverd-llvm-v23.0.0-r3`, `neverd-llvm-v23.0.0-r4`, `neverd-llvm-v23.0.0-r5`, `neverd-llvm-v23.0.0-r6`, `neverd-llvm-v23.0.0-r7`, `neverd-llvm-v23.0.0-r8`, `neverd-llvm-v23.0.0-r9`, `neverd-llvm-v23.0.0-r10`, `neverd-llvm-v23.0.0-r11`, `neverd-llvm-v23.0.0-r12`, `neverd-llvm-v23.0.0-r13`, `neverd-llvm-v23.0.0-r14`, `neverd-llvm-v23.0.0-r15`, `neverd-llvm-v23.0.0-r16`, `neverd-llvm-v23.0.0-r17`, `neverd-llvm-v23.0.0-r18`, `neverd-llvm-v23.0.0-r19`, `neverd-llvm-v23.0.0-r20`, `neverd-llvm-v23.0.0-r21`, `neverd-llvm-v23.0.0-r22`, `neverd-llvm-v23.0.0-r23`, `neverd-llvm-v23.0.0-r24`를 캐시한 빌드 디렉터리는 명시적인 `NEVERD_LLVM_PREBUILT_SHA256`이 없으면 자동으로 `r25`로 이동합니다. `Prebuilt LLVM Audit`를 수동으로 실행하면 `scripts/audit_prebuilt_llvm_release.py`가 고정 정보와 현재 GitHub 릴리스 및 각 체크섬 파일을 비교합니다.

LLVM fork가 변경되었지만 LLVM 버전이 여전히 `23.0.0`이면 다음 패키지 리비전인 `neverd-llvm-v23.0.0-r26`, 이후 `-r27`를 게시합니다. 기존 릴리스를 덮어쓰거나 LLVM 버전 `23.0.1`을 임의로 만들지 않습니다.

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

워크플로 성공 후 `cmake/NeverDLLVMPrebuilt.cmake`의 기본 태그, 고정 커밋, 다이제스트 세 개를 함께 갱신합니다. 각 패키지 리비전은 별도 캐시 디렉터리를 사용하며 현재 기본 리비전은 `.cache/neverd-llvm/neverd-llvm-v23.0.0-r25` 아래에 저장됩니다. 오래되거나 다시 게시된 아카이브는 압축 해제 전에 실패합니다. `overwrite_existing_assets`는 이전 릴리스 복구 전용이며 일반 리비전 게시에서는 끕니다.

**산출물**

| 경로 | 설명 |
|------|------|
| `build/bin/neverd` | 통합 CLI |
| `build/bin/neverd-bench` | 벤치마크(JSON) |
| `build/bin/neverd-sigmaker` | 정적 라이브러리에서 `.pat` 생성 |
| `build/bin/libneverd.*` | 엔진 공유 라이브러리 |
| `build/bin/sdk/` | C SDK의 canonical include root. `neverd/sdk/` 계층을 유지한 `<neverd/sdk/NeverDCAPI.h>` 또는 `<neverd/sdk/NeverDPlugin.h>` 사용 |
| `build/bin/sdk/python/` | 타입 정보를 제공하는 Python 플러그인 패키지와 예제 |
| `build/bin/signatures/` | 번들 시그니처 |

**테스트**

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

| 타깃 | 설명 |
|------|------|
| `check-neverd` | 전체 테스트 |
| `check-neverd-semantic` | 시맨틱 roundtrip만(Unicorn) |

집중 타깃, CTest 레이블, fixture 요구사항, 형식 간 재작성 그리드는 [NeverD 테스트](testing.md)를 참고하세요.

**CMake 옵션**

| 옵션 | 기본 | 설명 |
|------|------|------|
| `NEVERD_LLVM_PREBUILT` | `OFF` | CI 사전 빌드 LLVM |
| `NEVERD_BUILD_SHARED` | `ON` | `libneverd` 빌드 |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | CPython 3.10+ 플러그인 지원 내장 |
| `NEVERD_BUILD_PLUGINS` | `OFF` | 예제 플러그인 |
| `BUILD_TESTING` | `OFF` | 단위 테스트 |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Unicorn에 의존하는 의미론 테스트 그룹 (`BUILD_TESTING=ON`일 때) |

</details>

<!-- i18n-section: desktop-workbench -->

## 데스크톱 워크벤치

선택적인 [데스크톱 워크벤치 (영문)](../gui.md)는 고전적인 대화형 디스어셈블러의 레이아웃과 단축키를 따르며 디스어셈블리·그래프·의사 코드·IR·16진수·목록 보기, Visual Studio Code 스타일 테마, 11개 UI 언어, `.nddb` 프로젝트 데이터베이스를 제공합니다. 분석은 Qt에 의존하지 않는 별도 작업 프로세스에서 실행되며 CLI 전용 빌드는 독립적으로 유지됩니다. 지원하는 작업 흐름과 출시 전에 남아 있는 플랫폼 검증은 [검증 기록 (영문)](../gui-qualification.md)을 참고하세요.

<!-- i18n-section: cli -->

## CLI

```text
neverd <command> [options] <binary>
```

<!-- i18n-section: pipeline -->

### 파이프라인

| 명령 | 출력 | 설명 |
|------|------|------|
| `lift` | `.ll` | LLVM IR로 리프트 |
| `decompile` | `.c` / `.sol` / `.rs` | `--language`로 C, EVM Solidity 또는 SBF Rust 선택 |
| `decompile --check-all` | 집계 | 로드된 모든 함수를 기본 C 경로로 처리하고 검사 후 각 함수 본문을 해제 |
| `decompile -llvm` | `.c` | LLVM IR + 최적화 경로 |
| `decompile --devirtualize` | `.c` + 선택적 JSON | 실험적 x64 인터프리터 복원. `--func` 필수. [계약과 예제](interpreter-recovery.md) |
| `java` | Java / JVM IR / 바이트코드 / JSON | [클래스 파일 및 다중 릴리스 JAR](../jvm-recovery.md) |
| `python` | `.py` / JSON / 네이티브 구성 요소 | [CPython 및 PyInstaller 산출물 복원](../python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Lua, LuaJIT 및 Luau 소스 복원](../lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | 실험적: [Android](android.md), [iOS](ios.md) |
| `patch` | 바이너리 | 기계어 재작성 |

```bash
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
neverd patch -hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

소스 패치는 Clang, NeverC 일반 모드 또는 GCC를 선택할 수 있습니다. [검증된 소스/object 프로필](../source-patching.md)을 참고하세요. native object는 생성 도구의 기계어를 보존하며, 컴파일러와 런타임의 호환성 및 예외 전파는 프로필별로 검증합니다.

32비트 ARM 바이너리에 함수의 ARM/Thumb 모드 메타데이터가 없다면 디컴파일 전에 진입 모드를 지정합니다.

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

모호한 다른 진입점에는 옵션을 반복해서 사용하고 필요하면 `:arm`을 지정합니다. 검증된 바이너리 메타데이터와 충돌하는 지정은 로드를 실패시키며, 유효한 지정은 해당 진입점에만 적용됩니다. C API는 `neverd_session_set_arm_function_mode()`로 같은 로드 전 설정을 제공합니다.

<details>
<summary><strong>분석 명령</strong></summary>

<br>

| 명령 | 용도 |
|------|------|
| `info` / `dashboard` / `headers` | 메타데이터와 개요 |
| `funcs` | 발견된 함수 |
| `disasm` | `--func`에 이름이나 주소를 지정해 함수를 디스어셈블한다. `--instruction`에 16진수 주소를 지정하면 해당 명령의 LowIR을 확인할 수 있다. |
| `sym-explore` | 제한된 네이티브 LowIR 경로 탐색(`--func`, JSON 출력) |
| `scan --gguf` | [로컬 모델 검사, 텐서 비교 및 별도 파일로 재구성한 GGUF 검증](../model-scan.md) |
| `scan` | [객체 수명, 초기화, 경계 및 서식 문자열 검사(JSON)](../memory-safety-scan.md) |
| `hex` | 주소의 hex dump |
| `cfg` / `callgraph` | CFG / 호출 그래프(JSON; DOT/SVG 선택) |
| `xrefs` | 교차 참조 |
| `switches` | 전체 프로그램 분석이 복원한 switch 점프 테이블 |
| `strings` / `search` | 문자열 / 바이트 또는 텍스트 검색 |
| `imports` / `exports` / `symbols` / `relocs` | 테이블 |
| `segments` / `sections` / `entrypoints` | 레이아웃 |
| `diff` | 두 바이너리 비교(`-a` / `-b`) |
| `sigs` | 시그니처(`--auto`) |
| `rename` / `annotate` / `bookmarks` | 세션 주석 |
| `export` | 결과 내보내기 |
| `plugins` | 플러그인 목록 또는 실행 |

대부분의 분석 명령은 `--json`을 받습니다.

</details>

<!-- i18n-section: sdk-and-plugins -->

## SDK와 플러그인

통합은 `libneverd`의 **순수 C API**를 사용합니다:

| 헤더 | 역할 |
|------|------|
| `NeverDCAPI.h` | 세션, 리프트, 디컴파일, patch, IR / CFG, 주석 |
| `NeverDPlugin.h` | 동적 라이브러리 플러그인 ABI |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

EVM은 `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)`로 Solidity를
명시적으로 선택합니다. 기존 `neverd_decompile_all`은 C를 출력합니다.
[EVM C API 예시](evm.md#c-api)를 참고하세요.

네이티브 공유 라이브러리와 Python `.py` file은 같은 플러그인 lifecycle을 사용합니다.
`-DNEVERD_BUILD_PLUGINS=ON`으로 네이티브 예제를 빌드합니다. 순수 C descriptor,
callback, build/link, discovery, CLI workflow 및 ABI 제약은
[네이티브 플러그인 가이드](plugins.md)를 참고하십시오. Python 지원은 default로
활성화되며 `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`로 완전히 제외할 수 있습니다.
typed SDK와 package workflow는 [Python 플러그인 가이드](python-plugins.md)에
설명되어 있습니다. 두 종류 모두 `<neverd-dir>/plugins`, `~/.neverd/plugins`,
`$NEVERD_PLUGIN_PATH`를 사용합니다.

<!-- i18n-section: dependencies -->

## 의존성

| 구성 요소 | 역할 | 소스 |
|-----------|------|------|
| **LLVM**(fork) | IR, 최적화, 코드 생성, 진단 | `third_party/llvm-project` 또는 사전 빌드 |
| **Capstone** | 디코드 | `third_party/capstone` |

서드파티 구성 요소는 자체 라이선스를 유지합니다.

<!-- i18n-section: contributing -->

## 기여

개발 결과는 **`dev`** 브랜치에 통합합니다. 환경 설정, Release/Debug 지침, 스타일, 집중 테스트, 풀 리퀘스트 요구사항은 [기여 가이드](CONTRIBUTING.md)를 참고하세요. [아키텍처](architecture.md)와 [테스트](testing.md) 가이드는 일반적인 변경을 관련 코드 및 검증 스위트에 연결합니다.

<!-- i18n-section: license -->

## 라이선스

[GNU AGPL 버전 3 전용](../../LICENSE). 해당 NeverD 코드나 파생물을 재배포할 때 저작권, 라이선스, 보증 부인 고지와 [NOTICE](../../NOTICE)의 프로젝트 귀속 및 출처를 유지해야 합니다. AI/LLM을 이용한 재사용 및 LLVM 기반 코드 변환에도 적용됩니다.

요구 사항, 범위, 예시는 [귀속 및 인용](ATTRIBUTION.md)을 참고하세요. 추적 가능한 참조에는 소스 파일과 정확한 버전 또는 커밋을 인용하는 것을 권장합니다. [CITATION.cff](../../CITATION.cff)는 소프트웨어 인용 메타데이터를 제공하지만 인용만으로 라이선스 준수를 대체할 수는 없습니다.

LLVM 구성 요소는 Apache-2.0 WITH LLVM-exception 라이선스를 유지합니다. Capstone은 자체 라이선스를 유지합니다.

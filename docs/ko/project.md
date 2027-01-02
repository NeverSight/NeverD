**언어**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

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

[문서](README.md) · [Android](android.md) · [iOS](ios.md) · [로드맵](roadmap.md) · [기여 가이드](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## 사용 정책

AI를 활용한 리버스 엔지니어링으로 클라이언트 보호 장치를 재현 가능한 우회 방법으로 공개할 수 있을 만큼 정확하게 복원할 수 있게 되었고, 그 결과 해당 클라이언트를 유지·관리하는 쪽의 방어가 더 어려워졌습니다. 클라이언트 보안 생태계를 지키기 위해, NeverD로 클라이언트 보호 장치를 우회·비활성화·파괴하는 방법, 코드, 분석 글을 공개하지 마세요.

보안 관련 작업에서는 NeverD를 악성코드 또는 Claude Code 분석에만 사용하세요. 시스템 침입, 서비스 방해나 파괴, 데이터 또는 자격 증명 탈취, 그 밖에 네트워크 보안을 해치는 용도로 사용해서는 안 됩니다. 사용자는 자신에게 적용되는 법률을 준수해야 하며 오용의 결과에 대한 책임도 사용자에게 있습니다. 작성자와 기여자는 책임을 지지 않습니다.

NeverD는 [GNU AGPL 버전 3](../../LICENSE)에 따라 배포됩니다. 이 고지는 보증 부인과 책임 제한을 포함해 해당 라이선스를 변경하지 않습니다.

<!-- i18n-section: overview -->

## 개요

NeverD는 **1:1 명령어 수준 리프트**를 중심으로 한 네이티브 코드 및 스마트 컨트랙트 분석·디컴파일 엔진입니다. 모든 의미론을 직접 작성했으므로, 지원하는 모든 명령어는 출력에서도 관찰 가능한 동작을 그대로 유지합니다. **PE**, **ELF**, **Mach-O**, 레거시 **EVM** 바이트코드, Solana **SBF** 프로그램을 로드하여 **LLVM IR**, **C**, SBF용 **Rust**, EVM용 **Solidity**를 생성하며, 네이티브 타깃에서는 **재작성된 바이너리**도 생성합니다. 네이티브 코드는 [Capstone](https://www.capstone-engine.org/)으로 디코딩하고, EVM과 SBF는 각각 전용의 버전 인식 디코더와 단계별 IR을 사용합니다.

- **실패를 숨기지 않음** — 엄격 모드가 기본으로 켜져 있습니다. 리프트 구현이 없는 명령어는 `UnliftedInstruction` 예외를 던지며, 건너뛰거나 추측하거나 조용히 `NOP` 명령으로 바꾸지 않습니다.
- **하나의 파이프라인, 다양한 출력** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → 재작성된 PE / ELF / Mach-O(섹션 트램폴린 또는 제자리 덮어쓰기).
- **AI와 통합 개발자를 위한 설계** — CLI, 통합 개발자, 에이전트는 순수 C API를 통해 하나의 엔진 **`libneverd`**를 공유합니다. 오류는 결정적이며, 구조화된 C, LLVM IR, JSON 출력을 제공합니다. 어느 쪽도 Capstone, LLVM, 내부 C++에 직접 링크하지 않습니다.
- **분석 도구 모음** — 디버그 정보, 시그니처, 플러그인, 선택형 난독화 패스.
- **게스트 실행** — 제한된 프로세스, Android 네이티브 라이브러리, [Linux 및 Android 커널 함수와 모듈](../linux-kernel.md), x64 Windows 드라이버는 Unicorn(x64/ARM64 소프트웨어 실행) 위에서 실행되며, 지원되는 호스트에서는 KVM(Linux), WHP(Windows), HVF(macOS)도 사용할 수 있습니다. [CPU 실행과 게스트 환경](emulation.md)을 참고하세요.

<!-- i18n-section: supported-targets -->

## 지원 타깃

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE**(Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF**(Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O**(macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

표의 모든 칸이 구현되어 있지만 통합 깊이는 다릅니다. 자세한 내용은 [아키텍처 커버리지 매트릭스](architecture.md#support-and-test-depth)를 참고하세요. 최신 macOS는 과거의 i386 실행 파일을 링크할 수 없기 때문에, Mach-O i386은 thin(단일 아키텍처) 재배치 가능 오브젝트를 사용합니다. 정적 라이브러리(`.a` 또는 `.lib`)는 `--archive-member`로 고른 오브젝트 멤버를 하나씩 불러옵니다. 암호화되지 않은 PlayStation Vita 프로그램과 라이브러리(SELF 또는 ELF)는 ARM32 코드로 불러오며, 가져오는 시스템 함수에는 공개된 이름이 붙습니다.

그 밖의 타깃에는 각각 전용 가이드가 있습니다.

| 타깃 | 범위 | 가이드 |
|------|------|--------|
| **MIPS** ELF | 디스어셈블, CFG 복원, C 및 LLVM 출력을 지원합니다. 허용 기준을 통과한 함수는 재배치 가능 ELF로 다시 컴파일되며, `neverd patch --relink` 명령으로 고정 주소 실행 파일, PIE, 공유 라이브러리를 다시 빌드할 수 있습니다. PlayStation 2 R5900 파일(EABI, n32 및 o32)은 정수 코어, Emotion Engine의 곱셈, 128비트 로드와 스토어를 디컴파일합니다. | [MIPS](mips.md) |
| **RISC-V** ELF, UEFI PE, ESP 앱 이미지 | 실험적. ELF는 리틀 엔디언 RV32(ILP32, ILP32D)와 RV64(LP64, LP64D)를 지원하며, M, A, C 확장과 Zba, Zbb, Zbs, Zbkb, Zcb, Zicond, Zicntr, Zihpm, Zicsr 기능 중 일부를 다룹니다. 링크된 RV32 및 RV64 EFI 이미지는 정수 ABI와 M, A, C, Zicsr 확장을 사용합니다. ESP32-C2, ESP32-C3, ESP32-C6, ESP32-H2 앱 이미지는 정수 ABI의 RV32IMC 또는 RV32IMAC로 로드됩니다. | [RISC-V와 PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF, Wii U 모듈 | 실험적. PPC32 System V와 PPC64 ELFv1 / ELFv2를 빅 엔디언과 리틀 엔디언 모두 지원합니다. 스칼라 정수 하위 집합, PPC32 스칼라 부동소수점, POWER10 접두 명령어, VMX 일부를 다룹니다. Wii U 프로그램과 라이브러리(RPX, RPL)는 PPC32로 로드합니다. | [RISC-V와 PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | 실험적. SPARC32(V8, V8+)와 SPARC64(V9), 빅 엔디언: 지연 슬롯, 레지스터 윈도우, PLT 임포트, GCC 위치 독립 코드를 다루는 정수 하위 집합입니다. | [SPARC](../sparc.md) |
| **Xtensa** ELF, ESP 앱 이미지 | 실험적. 윈도우 ABI와 CALL0 ABI의 리틀 엔디언 ESP32·ESP8266 코드와 ESP32, ESP32-S2, ESP32-S3 앱 이미지: 레지스터 윈도우, 리터럴 풀, 제로 오버헤드 루프, 단정밀도 부동소수점, 원자적 연산, 프로세서 고유 레지스터를 다룹니다. | [Xtensa](../xtensa.md) |
| **AVR** ELF | 실험적. avr-gcc와 Clang이 링크한 avr2~avr6 코어용 8비트 AVR 마이크로컨트롤러 실행 파일: 레지스터 쌍의 16비트 연산, 스택 프레임, 플래그, 스킵 명령, 프로그램 메모리. | [AVR](../avr.md) |
| **Game Boy Advance** 카트리지 | 헤더 감지, ROM 매핑, 도달 가능한 ARM/Thumb 코드 분석을 실험적으로 지원합니다. | [카트리지 분석](../game-boy-advance.md) |
| **Motorola 68000** ELF 및 플랫 바이너리 | 빅 엔디언 오브젝트 파일, 정적 실행 파일, 선형으로 매핑한 Mega Drive 카트리지의 정수 명령어 리프팅과 C 출력을 실험적으로 지원합니다. 플랫 바이너리에서는 68010이나 68020도 선택할 수 있습니다. | [68000 분석](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | 로컬 저장소의 정적 링크 빅 엔디언 ELF32 이미지를 실험적으로 지원합니다. 정수 및 부동소수점 연산을 C로 출력합니다. 장치에 접근하려면 외부 보조 함수가 필요합니다. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Fusaka까지 할당된 150개 옵코드 전체 → LLVM `i256`, C23 `_BitInt(256)`, Solidity. | [EVM](evm.md) |
| **Solana SBF** | v0–v4 ELF 프로그램 → LLVM, 이식 가능한 C11, 안전한 Rust. | [Solana SBF](sbf.md) |
| **Android / iOS** | 실험적인 `neverd mobile`: APK·DEX·smali → Java, IPA·`.app`·Mach-O → C·Objective-C·Swift, JSON 보고서. | [개요](mobile.md), [Android](android.md), [iOS](ios.md) |

RISC-V, PowerPC, SPARC, Xtensa, AVR은 엄격한 리프트, CFG 복원, 구조화된 C와 LLVM 출력을 지원하며, 네이티브 재작성은 아직 지원하지 않습니다.

<!-- i18n-section: how-it-works -->

## 동작 방식

```text
바이너리 (PE / ELF / Mach-O)
  → 로더 + DebugInfo
  → Capstone 디코딩
  → LowIR     아키텍처 중립 NdOp · CFG
  → MedIR     타입 · ABI · 호출 · 메모리 · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → 바이너리

EVM (원시 바이트코드 / hex / 컴파일러 산출물)
  → 런타임 정규화 + 하드포크 인식 디코딩
  → EVM LowIR → EVM 스택 SSA MedIR → 복원된 EVM HighIR
       ├─ lift        → 검증된 LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) 또는 Solidity 재구성

Solana SBF ELF (v0-v4)
  → 버전 인식 legacy/strict 로더 + 검증기
  → SBF LowIR → 정규화된 MedIR → 복원된 SBF HighIR
       ├─ lift        → 검증된 LLVM i64 런타임 ABI
       └─ decompile   → 이식 가능한 C11 또는 안전한 안정 버전 Rust
```

| 단계 | 역할 |
|------|------|
| **LowIR** | 약 80개의 `NdOp` 옵코드 + CFG |
| **MedIR** | 타입, 호출 규약, 메모리 모델, SSA |
| **HighIR** | 구조화된 제어 흐름(`if` / `while` / `for`) |
| **LLVM** | 최적화, C 출력, 기계어 생성 |

<!-- i18n-section: quick-start -->

## 빠른 시작

```bash
# 빌드 (첫 빌드에서는 LLVM 포크도 컴파일합니다. '빌드' 절 참고)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# 리프트, 디컴파일, 패치
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# 살펴보기
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## CLI 설치 및 업데이트

Linux 또는 macOS에서 독립 CLI를 설치하거나 업데이트합니다.

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Windows PowerShell에서 독립 CLI를 설치하거나 업데이트합니다.

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Windows CLI 및 데스크톱 버전의 ZIP 파일에는 최상위에 `bin/`이 있습니다. 수동으로 설치할 때는 NeverD 전용 빈 폴더에 ZIP 전체를 압축 해제하세요. 업데이트 시 해당 폴더 전체가 교체됩니다.

기본 채널은 nightly입니다. `NEVERD_CHANNEL=stable` 또는 `NEVERD_VERSION=v3389.0.1`로 채널이나 게시된 태그를 고정할 수 있습니다. 설치 후 `neverd update`가 이 설치에 맞는 CLI 아카이브를 받습니다.

CLI 패키지에는 Harness 터미널 작업 공간과 이에 필요한 런타임도 포함되어 있습니다. `neverd-harness-tui` 또는 단축 별칭 `ndh-tui`를 실행하여 열 수 있습니다.

nightly `v3389.0.1-nightly.20270101`부터 macOS용 독립 CLI는 Developer ID로 서명되고 Apple의 공증을 받습니다. `curl ... | sh` 설치 프로그램은 `neverd-<version>-cli-macos-arm64.tar.xz`를 사용하며, `neverd-<version>-cli-macos-arm64.zip`를 직접 다운로드할 수도 있습니다. `curl ... | sh`로 설치하면 바로 사용할 수 있습니다. 브라우저에서 ZIP을 직접 다운로드한 경우에도 더 이상 `xattr`를 실행할 필요가 없습니다. 처음 실행할 때 macOS가 온라인으로 공증을 확인합니다.

모든 플랫폼의 CLI 패키지에는 시그니처 데이터베이스가 포함되어 있지 않으며, 필요할 때 다운로드합니다.

**AI 어시스턴트 사용:** 설치가 끝나면 `AI skill:` 뒤에 표시된 경로를 다음과 같은 프롬프트에 붙여 넣으세요.

> `<path-to-SKILL.md>`를 읽고 NeverD로 바이너리의 형식과 아키텍처를 확인하는 방법을 알려 주세요.

압축을 직접 풀었다면 압축을 푼 디렉터리의 `bin/skills/neverd-cli/SKILL.md`를 사용하세요. `references/`는 이 파일과 같은 디렉터리에 두세요. 설치 프로그램은 스킬을 자동으로 등록하거나 AI 어시스턴트의 설정을 변경하지 않습니다.

대화형 터미널에서 `neverd update`를 실행하면 포터블 버전 교체에 성공한 후 같은 경로를 표준 오류로 출력합니다. 이전 CLI로 업데이트한 경우 업데이트 캐시에 해당 CLI 압축 파일이 남아 있으면 첫 대화형 텍스트 명령에서 경로를 한 번만 표시합니다. JSON 출력, 입출력 리디렉션, CI 및 무인 업데이트(`--yes` 또는 `--apply`)에서는 안내를 표시하지 않으며 표시한 것으로 기록하지도 않습니다.

<!-- i18n-section: building -->

## 빌드

**요구 사항:** CMake ≥ 3.20 · Ninja · C++20 컴파일러 · Git 서브모듈(LLVM 포크와 Capstone 포함)

NeverD를 처음 빌드할 때 LLVM 포크도 소스에서 함께 컴파일하며, 보통 30–60분이 걸립니다. 이후 빌드는 증분 빌드입니다. `CMakePresets.json`의 프리셋은 `release`, `relwithdebinfo`, `debug`입니다.

| 산출물 | 설명 |
|--------|------|
| `build/bin/neverd` | 통합 CLI |
| `build/bin/libneverd.*` | 엔진 공유 라이브러리 |
| `build/bin/sdk/` | 표준 C SDK include 루트입니다. `neverd/sdk/` 계층 구조를 유지하세요(예: `<neverd/sdk/NeverDCAPI.h>`) |
| `build/bin/sdk/python/` | 타입 힌트를 갖춘 Python 플러그인 패키지와 예제 |
| `build/bin/signature/` | 함께 제공되는 시그니처 라이브러리 |
| `build/bin/skills/neverd-cli/SKILL.md` | 오프라인 CLI 스킬 및 로컬 참고 자료 |

테스트 실행:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd`는 모든 테스트를 실행하고, `check-neverd-semantic`은 Unicorn 기반 의미론 왕복 테스트만 실행합니다. 개별 타깃, CTest 레이블, 픽스처 요구 사항, 포맷 간 재작성 매트릭스는 [NeverD 테스트](testing.md)를 참고하세요.

| CMake 옵션 | 기본값 | 설명 |
|------------|--------|------|
| `NEVERD_BUILD_SHARED` | `ON` | `libneverd` 빌드 |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | CPython 3.10+ 플러그인 지원 내장 |
| `NEVERD_BUILD_PLUGINS` | `OFF` | 예제 플러그인 빌드 |
| `BUILD_TESTING` | `OFF` | 단위 테스트 빌드 |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Unicorn에 의존하는 의미론 테스트(`BUILD_TESTING=ON`일 때) |

직접 컴파일한 macOS 빌드가 격리 속성 때문에 Gatekeeper에 의해 차단되면, 실행하기 전에 해당 빌드에 `xattr -dr com.apple.quarantine <path>`를 실행하십시오.

<!-- i18n-section: desktop-workbench -->

## 데스크톱 워크벤치

선택 사항인 [데스크톱 워크벤치](gui.md)는 고전적인 대화형 디스어셈블러의 레이아웃과 단축키를 따르며, 디스어셈블리·그래프·의사 코드·IR·16진수·목록 뷰, Visual Studio Code 스타일 테마, 11개 UI 언어, `.nddb` 프로젝트 데이터베이스를 제공합니다. 분석은 Qt에 의존하지 않는 별도의 워커 프로세스에서 실행되므로, CLI만 빌드할 때는 Qt가 필요하지 않습니다. [검증 기록](gui-qualification.md)에는 지원되는 워크플로와 릴리스 전에 필요한 플랫폼 검증이 정리되어 있습니다.

![NeverD 데스크톱 워크벤치(다크 테마): 함수 목록, AArch64 디스어셈블리, 의사 코드, 출력 창](../assets/neverd-workbench.jpg)

**데스크톱 버전 설치.** 데스크톱 패키지는 [GitHub Releases](https://github.com/NeverSight/NeverD/releases)에서 다운로드할 수 있습니다. nightly `v3389.0.1-nightly.20270101`부터 macOS에서는 두 가지 데스크톱 패키지를 제공합니다.

- **서명 및 공증됨(권장):** `neverd-<version>-macos-arm64.pkg`는 Developer ID로 서명되고 Apple의 공증을 받았습니다. Gatekeeper 경고나 `xattr` 단계 없이 바로 설치할 수 있습니다. 용량이 큰 시그니처 데이터베이스는 포함되어 있지 않습니다. 처음 시그니처를 적용할 때 데스크톱 워크벤치가 GitHub에서 데이터베이스를 `~/Library/Application Support/NeverD/signature`로 다운로드할지 묻습니다. 이때 인터넷 연결이 필요합니다. `NEVERD_SIGNATURE_DIR`를 기존 시그니처 데이터베이스가 있는 디렉터리로 설정하면 NeverD가 해당 디렉터리에서 데이터베이스를 읽을 수도 있습니다.
- **서명 없음:** `neverd-<version>-macos-arm64.tar.xz`는 서명되지 않았지만 시그니처 데이터베이스가 포함되어 있어 오프라인으로 사용할 수 있습니다. 처음 실행하기 전에 `xattr -dr com.apple.quarantine <path>`를 실행하십시오.

Linux와 Windows의 전체 데스크톱 패키지에는 계속해서 시그니처 데이터베이스가 포함됩니다.

**Windows 설치.** 컴퓨터에 맞게 `<arch>`를 `x64` 또는 `arm64`로 선택하세요. 두 데스크톱 패키지 모두 시그니처 데이터베이스를 포함합니다.

- **설치 프로그램(권장):** `neverd-<version>-windows-<arch>-setup.exe`을 실행하세요. 기본적으로 관리자 권한을 요청하고 모든 사용자를 위해 `%ProgramFiles%\NeverD`에 설치합니다. 현재 사용자만을 위해 `%LOCALAPPDATA%\Programs\NeverD`에 설치할 수도 있습니다. NeverD와 NeverD Harness의 시작 메뉴 바로 가기가 생성되며, 기본적으로 바탕 화면 바로 가기를 만들고 명령줄 도구를 PATH에 추가합니다. 내장 업데이트 도구는 새 설치 패키지를 사용해 설치된 버전을 자동으로 업그레이드합니다. 새 설치 프로그램을 직접 실행해 기존 위치에서 업그레이드할 수도 있습니다. 제거하려면 Windows 설정 → 앱을 사용하세요. AppData의 사용자 데이터는 유지됩니다.
- **포터블 ZIP:** `neverd-<version>-windows-<arch>.zip` 전체를 빈 폴더에 압축 해제한 후 `bin\neverd-gui.exe` 또는 `bin\neverd-harness-gui.exe`를 실행하세요. ZIP은 바로 가기를 만들지 않습니다.
- **PowerShell CLI:** `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`를 사용하면 터미널 작업 공간을 포함한 독립형 명령줄 도구만 설치됩니다.

Windows 패키지는 현재 서명되지 않았습니다. 브라우저에서 다운로드한 설치 프로그램을 처음 실행하면 Windows SmartScreen이 알 수 없는 게시자 경고를 표시할 수 있습니다. **추가 정보 → 실행**을 한 번 선택하세요. 설치된 애플리케이션에서는 이 경고가 다시 나타나지 않습니다. PowerShell 명령으로 CLI를 설치하면 SmartScreen 경고가 나타나지 않습니다.

<!-- i18n-section: cli -->

## CLI

`neverd --version`은 NeverD 버전과 빌드에 사용한 LLVM 버전을 표시합니다.

[오브젝트 검사기](object-inspector.md)의 `neverd objdump`로 디스크 필드를 확인하고 `neverd objedit`로 변경을 미리 본 뒤 복사본을 내보낼 수 있습니다.

```text
neverd <command> [options] <binary>
```

`neverd --help`는 모든 명령을, `neverd <command> --help`는 해당 명령의 옵션을 보여 줍니다.
`neverd --check-update`는 현재 릴리스 식별자와 새 버전 여부를 알려 줍니다. `neverd update`는 이 설치에 맞는 릴리스를 내려받아 검증합니다.

<!-- i18n-section: pipeline -->

### 파이프라인 명령

| 명령 | 출력 | 설명 |
|------|------|------|
| `lift` | `.ll` | LLVM IR로 리프트 |
| `decompile` | `.c` / `.sol` / `.rs` | `--language` 옵션으로 C, EVM Solidity, SBF Rust 중에서 선택 |
| `decompile --check-all` | 개수 | 로드된 모든 함수를 기본 C로 처리하며, 각 본문은 검사 후 버림 |
| `decompile --llvm` | `.c` | LLVM IR과 옵티마이저 경유 |
| `decompile --stack-layout` | `.c` | C 출력에서 간결한 지역 변수 대신 전체 스택 레이아웃을 표시합니다. `--llvm`과 함께 사용할 수 있습니다 |
| `decompile --func ADDR --stack-offset-names` | `.c` | [함수 진입 시점의 스택 포인터(SP)를 기준으로 한 오프셋](../gui-stack-frame.md)에 따라 독립적인 지역 변수의 이름을 지정합니다. 예를 들어 SP − 12 위치의 변수 이름은 `local_C`입니다 |
| `decompile --devirtualize` | `.c` + 선택적 JSON | 실험적 x64 인터프리터 복원. `--func` 필요. [규약과 예제](interpreter-recovery.md) 참고 |
| `fast-decompile` | `.c` | 읽기용 빠른 의사 코드. 다시 컴파일할 수 없음 |
| `decompile --inline-asm` | text / JSON | 함수 시그니처 안의 읽기 전용 네이티브 명령 목록. x86에서는 `--asm-syntax=auto|intel|att`. `--language=c`는 C 래퍼를 강제 |
| `wasm` | `.c` / JSON | [WebAssembly 바이너리 모듈](../wasm.md) |
| `cil` | `.c` / JSON | [관리형 .NET 어셈블리](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [외부 디코더 프로필과 범위가 제한된 관찰](../bytecode-profiles.md) |
| `web` | JSON | [JavaScript, 소스 맵, 아카이브 및 패키지 오프라인 분석](web-analysis.md) |
| `java` | Java / JVM IR / 바이트코드 / JSON | [클래스 파일과 멀티 릴리스 JAR](jvm-recovery.md) |
| `python` | `.py` / JSON / 네이티브 구성 요소 | [CPython 및 PyInstaller 산출물 복원](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Lua, LuaJIT, Luau 소스 복원](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | 실험적: [Android](android.md), [iOS](ios.md) |
| `patch` | 바이너리 | 기계어 재작성 |
| `patch-bytes` | 바이너리 | 제자리 바이트 패치를 미리 보고, 적용하고, 되돌리거나 내보내기 |
| `ne` | 목록 / C | [16비트 NE 모듈](../ne.md) |
| `unpack` | 바이너리 | [패킹된 실행 파일 언패킹](unpack.md) |

명령어 하나 때문에 리프팅을 완료할 수 없더라도 `decompile --func`(기본 C 출력)와 워크벤치의 C 및 LLVM에서 C로 변환하는 페이지에는 검토용 부분 보기가 남습니다. 명령어별 의사 코드를 표시하고 거부된 위치는 인라인 어셈블리와 주소로 표시합니다. 명령어 길이를 알 수 없으면 해당 경로만 중단하고 이미 알려진 다른 블록은 계속 처리합니다. 이 결과는 C로 다시 컴파일할 수 없습니다. `--check-all`, 전체 단위 출력 및 네이티브 리프팅은 여전히 원래의 거부 사유를 보고합니다.

```bash
# 프로그램 자체 언어로 된 의사 코드(C++, Rust, Go 또는 C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# 네이티브 함수 하나에 대한 선택적 변환(일반 HighC에서는 적용되지 않음)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# 함수 시그니처 안의 읽기 전용 네이티브 명령
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# 인터프리터 복원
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

소스 패치는 [검증된 소스/오브젝트 프로파일](source-patching.md)을 통해 Clang, NeverC 일반 모드, GCC를 사용할 수 있습니다. 네이티브 오브젝트는 생성한 쪽의 기계어를 그대로 유지하며, 컴파일러/런타임 호환성과 예외 전파는 프로파일별로 확인합니다.

32비트 ARM 바이너리에 함수의 ARM/Thumb 모드 정보가 없다면, 디컴파일하기 전에 엔트리 모드를 명시하세요. 다른 엔트리에는 옵션을 반복해서 지정하고, 필요하면 `:arm`을 사용합니다.

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

검증된 바이너리 메타데이터와 충돌하는 지정은 로드에 실패합니다. 올바른 지정은 해당 엔트리에만 영향을 줍니다. C API에서는 같은 로드 전 설정을 `neverd_session_set_arm_function_mode()` 함수로 지정할 수 있습니다.

<!-- i18n-section: analysis -->

### 분석 명령

| 명령 | 용도 |
|------|------|
| `info` / `dashboard` / `headers` | 메타데이터와 개요 |
| `funcs` | 발견된 함수 |
| `identify` | 불러오기 대화 상자와 같이 NeverD가 그 파일을 열 수 있는 방식을 나열 |
| `disasm` | `--func`로 이름이나 주소를 지정해 함수를 디스어셈블합니다. `--instruction`과 16진 주소를 추가하면 복원된 LowIR을 확인할 수 있습니다 |
| `objdump` / `objedit` | [오브젝트 검사기](object-inspector.md) |
| `isa` | [11개 인터페이스 언어로 기계 명령을 설명합니다](../instruction-reference.md) |
| `ir` | [11개 인터페이스 언어로 LowIR 및 MedIR 연산을 설명합니다](../ir-reference.md) |
| `sym-explore` | 범위가 제한된 네이티브 LowIR 경로 탐색(`--func`, JSON 출력) |
| `concolic` | 재실행으로 검증한 LowIR 조건 분기 시드 |
| `simplify` | [비트벡터 식 단순화](solver.md) |
| `optimize-ir` | 텍스트 LLVM IR을 트랜잭션으로 최적화 |
| `scan --gguf` | [로컬 모델 검사, 텐서 비교, 별도로 재구성한 GGUF 검증](model-scan.md) |
| `scan` | [객체 수명, 초기화, 경계, 형식 문자열 검사(JSON)](memory-safety-scan.md) |
| `hex` | 지정한 주소의 16진 덤프 |
| `cfg` / `callgraph` | CFG / 호출 그래프(JSON, DOT 또는 SVG 선택) |
| `paths` | 경유지를 지나는 함수 간 호출 경로 |
| `calltree` | 지정한 깊이까지의 함수 호출자와 피호출자 |
| `xrefs` | 교차 참조 |
| `switches` | 프로그램 전체 분석으로 얻은 switch 점프 테이블 |
| `types` | 지역 형식, 배치, 소스 표시 |
| `items` | 데이터 항목을 정의하거나 나열 |
| `operands` | 지정한 진법으로 피연산자를 표시하거나 그 형식을 나열 |
| `function-edits` | 함수 편집을 만들거나 삭제하거나 나열 |
| `analysis-sections` | [분석 이미지 섹션을 나열, 추가 또는 제거](analysis-sections.md) |
| `strings` / `search` | 문자열 / 바이트 또는 텍스트 검색 |
| `imports` / `exports` / `symbols` / `relocs` | 각종 테이블 |
| `segments` / `sections` / `entrypoints` | 레이아웃 |
| `diff` | 두 바이너리 비교(`-a` / `-b`) |
| `lineage` | [보존된 바이너리 비교를 가로질러 함수 추적](../binary-diff-lineage.md) |
| `bench` | 벤치마크 도구(측정값을 JSON으로 출력) |
| `sigmaker` / `sigmaker --verify` | 정적 라이브러리에서 `.pat` 생성 |
| `emulate` | [게스트 프로세스 에뮬레이션](process-emulation.md) |
| `emulate-driver` | [Windows 드라이버 에뮬레이션](driver-emulation.md) |
| `execution` | [JSON 줄로 하나의 지속 작업 부하 제어](runtime-modules.md) |
| `cpu-capabilities` | [CPU 구성, 기능, 백엔드 조회](cpu-execution.md) |
| `x87-capabilities` | [범위가 정해진 x87 의미 기능 보고](../x87-semantics.md) |
| `translate-object` | [제한된 x86-64 부분집합을 감사된 AArch64 객체로 컴파일](architecture-details.md) |
| `debug` | [원격 디버깅](../remote-debugging.md) |
| `sigs` | 시그니처 패턴(`--auto`) |
| `modules` | 명시적 런타임 모듈 리소스 검사 또는 검증 |
| `rename` / `annotate` / `bookmarks` | 세션 주석 |
| `export` | 결과 내보내기 |
| `arch` | [Python 프로세서 플러그인으로 디스어셈블리, 제어 흐름 그래프 또는 의사 코드 보기(Tiny8 및 Zenella 예제)](architecture-plugins.md) |
| `plugins` | 플러그인 목록 보기 또는 실행 |
| `setup-git` / `merge-project` | NeverD 프로젝트의 git 공유와 3방향 병합 설정 |

대부분의 분석 명령은 `--json`을 지원합니다. `sigs --auto`는 형식, 아키텍처, 비트 수에 맞는 번들 시그니처 세트를 선택합니다([시그니처 선택](signature-selection.md) 참고). `sigs --fetch`는 프로그램 또는 `.app` 옆의 `signature/`에 저장합니다. 인증서로 서명된 macOS 패키지만 사용자의 Application Support를 사용합니다. 터미널에서는 `sigs --fetch`가 다운로드 크기를 표시하고 확인을 요청합니다. 확인 없이 다운로드하려면 `--yes`를 지정합니다. 표준 입력이 터미널이 아니면 이 옵션이 필수입니다. 파싱한 대형 라이브러리는 사용자 캐시 디렉터리에 저장됩니다. `NEVERD_SIGNATURE_CACHE`로 다른 디렉터리를 지정하거나 `off`로 캐시를 끌 수 있습니다.

<!-- i18n-section: sdk-and-plugins -->

## SDK와 플러그인

통합 개발자는 `libneverd`의 **순수 C API**를 사용합니다.

| 헤더 | 역할 |
|------|------|
| `NeverDCAPI.h` | 세션, 리프트, 디컴파일, 패치, IR / CFG, 주석 |
| `NeverDPlugin.h` | 동적 라이브러리 플러그인 ABI |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

EVM에서는 `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` 호출로 Solidity를 명시적으로 선택합니다. 기존 `neverd_decompile_all`은 여전히 C를 출력합니다. [EVM C API 예제](evm.md#c-api)를 참고하세요.

네이티브 공유 라이브러리와 Python `.py` 파일은 하나의 플러그인 수명 주기를 공유하며 `<neverd-dir>/plugins`, `~/.neverd/plugins`, `$NEVERD_PLUGIN_PATH`에서 검색됩니다. 네이티브 예제는 `-DNEVERD_BUILD_PLUGINS=ON`으로 빌드합니다. 디스크립터, 콜백, 빌드 절차, ABI 규칙은 [네이티브 플러그인 가이드](plugins.md)에서 다룹니다. Python 지원은 기본으로 켜져 있으며 `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`로 끌 수 있습니다. 타입 힌트를 갖춘 SDK와 패키지 워크플로는 [Python 플러그인 가이드](python-plugins.md)에서 다룹니다.

[Harness 도구 센터](harness-tools.md)에 로컬 stdio MCP 서버와 프로세스 플러그인을 한 번만 등록하고 Harness와 외부 클라이언트에 각각 접근 권한을 부여하세요. 각 클라이언트에는 MCP 게이트웨이 항목 하나만 추가하면 됩니다.

<!-- i18n-section: contributing -->

## 기여

개발은 **`dev`** 브랜치에 통합됩니다. [CONTRIBUTING.md](CONTRIBUTING.md)에서 환경 설정, Release와 Debug 빌드의 차이, 스타일, 대상별 테스트, 풀 리퀘스트 요건을 다룹니다. [아키텍처](architecture.md), [아키텍처 세부 사항](architecture-details.md), [구현 원칙](../development-principles.md), [테스트](testing.md), [테스트 세부 사항](testing-details.md) 가이드는 자주 하는 변경을 해당 코드와 테스트 스위트에 연결해 줍니다.

<!-- i18n-section: license -->

## 라이선스

NeverD는 [GNU AGPL 버전 3 전용](../../LICENSE) 라이선스로 배포됩니다. 적용 대상 코드나 개작물을 재배포할 때는(AI/LLM을 활용한 재사용과 LLVM 기반 코드 변환 포함) 저작권, 라이선스, 보증 관련 고지와 [NOTICE](../../NOTICE)에 있는 프로젝트 저작자 표시 및 소스를 유지하세요. 요건, 적용 범위, 예시는 [저작자 표시와 인용](ATTRIBUTION.md)에 설명되어 있습니다. 추적 가능한 참조가 되도록 소스 파일과 정확한 버전 또는 커밋을 인용하세요. [CITATION.cff](../../CITATION.cff)는 소프트웨어 인용 메타데이터를 제공하지만, 인용이 라이선스 준수를 대신하지는 않습니다.

LLVM 구성 요소는 Apache-2.0 WITH LLVM-exception 라이선스를 유지하며, Capstone과 기타 [서드파티 소스](../../third_party/README.md)도 각자의 라이선스를 유지합니다.

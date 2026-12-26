**언어**: [English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← 문서 색인](README.md)

# 시그니처 자동 선택

> 이 문서는 [영문 가이드](../signature-selection.md)를 요약한 것입니다. 선택 단계, 근거 표, 보고 필드, 테스트 진입점을 담고 있으며, 번들된 라이브러리별 판단 근거는 영문 가이드에 있습니다.

`neverd sigs INPUT --auto --sig-base signatures`는 캐시 항목을 열거나 파싱하거나 매핑하기 전에 패턴 파일을 선택합니다. SDK와 GUI도 같은 `SignatureDB` 선택을 사용합니다. `--sig-file`과 `--sig-dir`로 명시한 로드는 호출자가 고른 내용을 그대로 유지합니다. 디렉터리 선택은 일반 `.pat`와 NeverD `.npat` 패턴을 모두 다루며, 두 형식은 라이브러리 이름 줄기와 번호가 붙은 파트를 공유합니다. `.npat` 파일에는 명시적인 컨텍스트 제약이 들어 있어 이전 리더는 이 파일을 무시하고 일반 팩만 사용합니다.

워크벤치는 기본적으로 파일을 열 때 기본 제공 시그니처를 적용하지 않습니다. 켜면 실행 파일 옆의 `signature/` 폴더를 우선하며, 그곳의 끊어진 심볼릭 링크는 없는 것으로 봅니다. 없으면 `NEVERD_SIGNATURE_DIR`와 인증서로 서명된 macOS 패키지에만 해당하는 사용자 데이터 디렉터리(macOS에서는 `~/Library/Application Support/NeverD/signature`, 있으면 `/Library/Application Support/NeverD/signature`)를 차례로 찾습니다. CLI의 `--auto`도 `neverd` 옆의 `signature/`와 기존 `signatures/` 다음에 같은 대체 경로를 쓰며 `--sig-base`가 검색을 덮어씁니다. 대체 디렉터리에는 `pe`, `elf`, `macho`, `features`가 있어야 합니다. macOS 배포본은 시그니처 트리를 넣지 않습니다. `neverd sigs --fetch`는 NeverSight/NeverD GitHub Releases를 조회해 일일 nightly 시험판을 포함한 최신 `*-signatures.tar.xz`를 받습니다. 해당 릴리스가 제공하면 `SHA256SUMS`를 확인하고 프로그램 또는 `.app` 옆의 `signature/`에 설치합니다. 인증서로 서명된 macOS 패키지만 사용자의 Application Support에 저장합니다. 워크벤치도 로컬 트리가 없으면 같은 다운로드를 제안합니다. `NEVERD_SIGNATURE_URL`과 `NEVERD_SIGNATURE_TAG`는 특정 아카이브를 고정합니다. `NEVERD_SIGNATURE_SUMS_URL`, `NEVERD_SIGNATURE_SHA256`, `NEVERD_SIGNATURE_RELEASES_API_URL`는 테스트용 체크섬 목록과 릴리스 조회를 바꿉니다. 릴리스 목록을 읽지 못하면 `v<version>` 릴리스의 `neverd-<version>-signatures.tar.xz`로 돌아갑니다. 오프라인에서는 같은 디렉터리에 직접 풀 수 있습니다. 인식된 Linux 커널은 `linux-kernel` 트리를 사용합니다. 압축된 x86 부팅 이미지는 먼저 압축을 풀어야 합니다.

## 선택 단계

1. 이미지 형식, 아키텍처, 포인터 폭으로 기존 `pe`, `elf`, `macho` 트리 디렉터리를 고릅니다.
2. `loader/ImageProfile`은 로더가 이미 보관한 메타데이터로 선언된 운영 체제, 실행 도메인, C 런타임을 분류합니다. `sigs/SignatureScopes.def`는 검토를 마친 번들 라이브러리를 기술합니다. 알려진 이미지 차원이 파일에 기록된 범위와 모순될 때만 그 파일을 건너뜁니다.
3. 체크섬이 유효한 PE Rich 헤더는 기존 `vs<year>` 릴리스 파일을 고릅니다. 해당 릴리스가 없으면 플랫폼과 호환되는 후보가 남습니다. 라이브러리의 파트는 그 라이브러리의 선택 결과를 공유합니다.

| 이미지 | 사용하는 근거 |
| --- | --- |
| Windows 사용자 프로그램 | GUI/콘솔 서브시스템 또는 사용자 런타임 임포트 |
| Windows 커널/드라이버 | Native 서브시스템과 시스템 이미지 플래그, 또는 커널 제공자 임포트 |
| Windows CE / UEFI | 각자 고유한 PE 서브시스템 |
| Android 네이티브 이미지 | Android 식별 노트 또는 정확한 Android 링커 경로 |
| Linux / FreeBSD | 명시적 OS ABI, GNU/FreeBSD ABI 노트 또는 인식된 런타임 |
| glibc / musl | 인식된 인터프리터. glibc는 `libc.so.6`으로도 지정할 수 있음 |
| Linux 커널 모듈 | 모듈 디스크립터와 종료된 `vermagic` 레코드가 있는 ELF 재배치 가능 오브젝트 |
| macOS / iOS / 시뮬레이터 | Mach-O 빌드 플랫폼 또는 지원되는 레거시 최소 버전 명령 |
| Apple 커널 확장 | Mach-O `MH_KEXT_BUNDLE` 파일 유형 |

## 분류의 한계

- PE Native 서브시스템만으로는 드라이버와 네이티브 사용자 프로세스를 구별할 수 없고, System V ELF만으로는 Linux, glibc, 사용자 모드 중 무엇인지 확정할 수 없습니다. 그래서 일반 오브젝트, 표시 없는 정적 이미지, 스트립된 커널은 알 수 없음으로 남을 수 있습니다. 메타데이터가 충돌하면 후보를 모두 남깁니다.
- 파일 이름이나 주소 휴리스틱은 플랫폼 근거가 되지 않습니다. 분류는 빌드 대상을 기술할 뿐, 현재 CPU 권한 수준을 증명하거나 실행을 허가하지 않습니다. `user`/`kernel`은 x86에서 의도한 ring 3/ring 0 구분에 해당하며, ARM에는 ring 용어를 적용하지 않습니다.
- WDK와 Windows SDK 팩에는 플랫폼별 코드와 공통 도우미가 섞여 있고 WDK에는 사용자 모드 라이브러리도 들어 있어, 이 집계 파일에는 커널/사용자 제외 규칙이 없습니다. 공통 MSVC, Intel math, Watcom, libgcc 도우미는 이미지가 다른 컴파일러를 쓰거나 커널이라는 이유만으로 버려지지 않습니다.
- GCC/Clang 생성기 문자열로는 정적으로 링크된 모든 라이브러리의 버전을 알 수 없으므로 정확한 런타임 릴리스를 선택하지 않습니다. 알 수 없는 라이브러리 이름은 계속 후보로 남습니다. 범위를 추가하려면 파일 이름 접두사가 아니라 해당 번들 라이브러리의 실제 내용을 검토해야 합니다.
- Linux와 Android는 같은 커널 계열입니다. 런타임 근거로 bionic, glibc, musl 팩을 구분하고, 공통 libgcc 도우미는 계속 후보로 남습니다. Linux ABI 노트만으로는 이미지가 어느 사용자 환경을 쓰는지 알 수 없습니다.

선택은 [시그니처 품질·성능 계약(영문)](../signature-quality.md)의 일부입니다. 새 팩에는 레코드 수가 아니라 실측한 순 커버리지, 최종 이름 정확도, 실행 시간과 메모리 비교가 필요합니다.

## 보고

`neverd info INPUT --json`은 근거, 충돌, 사용 가능한 Visual Studio 연도를 포함한 `target_profile`을 보고하며, 텍스트 보기는 시스템, 도메인, 런타임을 보여 줍니다. 자동 로드 후에는 세션의 헤더 JSON이 사용 가능, 선택됨, 건너뜀 파일 수를 담은 `signature_selection`도 보고하고, 텍스트 `sigs` 명령도 같은 수를 표시하며 그 JSON 매치 배열 계약은 그대로입니다. 로드에 실패하면 이전 데이터베이스와 선택 통계를 유지하고, 수동 변경이 성공하면 통계를 지웁니다.

## 테스트

`NeverDSignatureTests`는 알 수 없거나 충돌하는 입력, 섞인 WDK 내용, 분할 팩, 사용할 수 없는 MSVC 릴리스, 사용자 지정 이름, Linux 모듈 메타데이터, 실제 PE/ELF/Mach-O 헤더 리더를 다룹니다. 의도적으로 깨뜨린 제외 대상 패턴으로 선택이 패턴 I/O보다 먼저 일어남을 증명합니다. 형식이 잘못되었거나 중복된 `PT_INTERP` 레코드는 ELF 로더에서 실패합니다. `NeverDSessionSignatureProfileTests`는 실제 PE 헤더에서 자동 선택, JSON 보고, 수동 로드 초기화까지 공개 SDK를 통해 검증합니다.

형식 참고 자료: [Microsoft PE 사양](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format), [Linux 모듈 리더](https://github.com/torvalds/linux/blob/master/kernel/module/main.c), [Apple Mach-O 선언](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).

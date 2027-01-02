**언어**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← NeverD 프로젝트](project.md)

# NeverD 문서

프로젝트 개요·빌드·CLI는 저장소 README에 있습니다. 기여자용 설계와 테스트 자료를 여기에 모았습니다.

Linux 또는 macOS에서는 `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`로 독립 CLI를 설치하거나 업데이트합니다. Windows PowerShell에서는 `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`를 사용합니다. `NEVERD_CHANNEL=stable` 또는 `NEVERD_VERSION=v3389.0.1`로 고정한 뒤 `neverd update`를 실행할 수 있습니다. nightly `v3389.0.1-nightly.20270101`부터 macOS용 독립 CLI는 Developer ID로 서명되고 Apple의 공증을 받습니다. `curl ... | sh` 설치 프로그램은 `neverd-<version>-cli-macos-arm64.tar.xz`를 사용하며, `neverd-<version>-cli-macos-arm64.zip`를 직접 다운로드할 수도 있습니다. `curl ... | sh`로 설치하면 바로 사용할 수 있으며, 브라우저에서 직접 다운로드한 ZIP도 처음 실행할 때 macOS가 온라인으로 공증을 확인하므로 더 이상 `xattr`를 실행할 필요가 없습니다. 모든 플랫폼의 CLI 패키지에는 시그니처 데이터베이스가 포함되어 있지 않으며, 필요할 때 다운로드합니다. CLI 패키지에는 Harness 터미널 작업 공간과 이에 필요한 런타임도 포함되어 있습니다. `neverd-harness-tui` 또는 단축 별칭 `ndh-tui`를 실행하여 열 수 있습니다.

**데스크톱 버전 설치.** 데스크톱 패키지는 [GitHub Releases](https://github.com/NeverSight/NeverD/releases)에서 다운로드할 수 있습니다. nightly `v3389.0.1-nightly.20270101`부터 macOS에서는 두 가지 데스크톱 패키지를 제공합니다.

- **서명 및 공증됨(권장):** `neverd-<version>-macos-arm64.pkg`는 Developer ID로 서명되고 Apple의 공증을 받았습니다. Gatekeeper 경고나 `xattr` 단계 없이 바로 설치할 수 있습니다. 용량이 큰 시그니처 데이터베이스는 포함되어 있지 않습니다. 처음 시그니처를 적용할 때 데스크톱 워크벤치가 GitHub에서 데이터베이스를 `~/Library/Application Support/NeverD/signature`로 다운로드할지 묻습니다. 이때 인터넷 연결이 필요합니다. `NEVERD_SIGNATURE_DIR`를 기존 시그니처 데이터베이스가 있는 디렉터리로 설정하면 NeverD가 해당 디렉터리에서 데이터베이스를 읽을 수도 있습니다.
- **서명 없음:** `neverd-<version>-macos-arm64.tar.xz`는 서명되지 않았지만 시그니처 데이터베이스가 포함되어 있어 오프라인으로 사용할 수 있습니다. 처음 실행하기 전에 `xattr -dr com.apple.quarantine <path>`를 실행하십시오.

Linux와 Windows의 전체 데스크톱 패키지에는 계속해서 시그니처 데이터베이스가 포함됩니다.

**Windows 설치.** 컴퓨터에 맞게 `<arch>`를 `x64` 또는 `arm64`로 선택하세요. 두 데스크톱 패키지 모두 시그니처 데이터베이스를 포함합니다.

- **설치 프로그램(권장):** `neverd-<version>-windows-<arch>-setup.exe`을 실행하세요. 기본적으로 관리자 권한을 요청하고 모든 사용자를 위해 `%ProgramFiles%\NeverD`에 설치합니다. 현재 사용자만을 위해 `%LOCALAPPDATA%\Programs\NeverD`에 설치할 수도 있습니다. NeverD와 NeverD Harness의 시작 메뉴 바로 가기가 생성되며, 기본적으로 바탕 화면 바로 가기를 만들고 명령줄 도구를 PATH에 추가합니다. 내장 업데이트 도구는 새 설치 패키지를 사용해 설치된 버전을 자동으로 업그레이드합니다. 새 설치 프로그램을 직접 실행해 기존 위치에서 업그레이드할 수도 있습니다. 제거하려면 Windows 설정 → 앱을 사용하세요. AppData의 사용자 데이터는 유지됩니다.
- **포터블 ZIP:** `neverd-<version>-windows-<arch>.zip` 전체를 빈 폴더에 압축 해제한 후 `bin\neverd-gui.exe` 또는 `bin\neverd-harness-gui.exe`를 실행하세요. ZIP은 바로 가기를 만들지 않습니다.
- **PowerShell CLI:** `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`를 사용하면 터미널 작업 공간을 포함한 독립형 명령줄 도구만 설치됩니다.

Windows 패키지는 현재 서명되지 않았습니다. 브라우저에서 다운로드한 설치 프로그램을 처음 실행하면 Windows SmartScreen이 알 수 없는 게시자 경고를 표시할 수 있습니다. **추가 정보 → 실행**을 한 번 선택하세요. 설치된 애플리케이션에서는 이 경고가 다시 나타나지 않습니다. PowerShell 명령으로 CLI를 설치하면 SmartScreen 경고가 나타나지 않습니다.

**모바일 지원(실험적 CLI):** `neverd mobile`은 [Android](android.md) APK, DEX, smali에서 Java를, [iOS](ios.md) IPA, `.app`, Mach-O에서 네이티브 C 및 지원되는 Objective-C/Swift 소스를 복원합니다. JSON 보고서는 복원 결과와 범위를 설명합니다. [모바일 개요](mobile.md)부터 읽고 플랫폼 가이드에서 명령과 제한을 확인하세요.

영어 가이드는 `docs/` 바로 아래에 있습니다. 번역은 `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/`, `zh-TW/`로 나뉩니다. 각 언어 디렉터리는 문서 색인 `README.md`, 프로젝트 개요 `project.md`, 주제별 가이드, `CONTRIBUTING.md`, `ATTRIBUTION.md`, `roadmap.md`를 포함합니다. 공용 이미지는 `assets/`에 있습니다.

| 문서 | 설명 |
|------|------|
| [프로젝트 설명（한국어）](project.md) | 개요, 빠른 시작, 빌드, SDK, CLI |
| [기여 가이드](CONTRIBUTING.md) | 개발 환경, 빌드 프로필, 워크플로, 스타일, PR 요구 사항 |
| [아키텍처](architecture.md) | IR 경로, 구성 요소 경계, strict lifting, 지원 깊이, 수정 위치 |
| [아키텍처 세부 사항](architecture-details.md) | 아키텍처 가이드 뒤의 명령, 형식, 백엔드 계약 |
| [구현 원칙](../development-principles.md) | 구현과 검토를 위한 검증, 오류 소유, 추측성 방어 |
| [명령 참조](../instruction-reference.md) | 11개 인터페이스 언어로 된 기계 명령의 로컬·모델 없는 설명 |
| [IR 참조](../ir-reference.md) | LowIR 및 MedIR 연산의 로컬·모델 없는 설명 |
| [C 프로토타입이 없는 넓은 정수 인자](../neverd-highc-unprototyped-arguments.md) | HighC가 프로토타입 없는 호출로 돌아갈 때 완전한 정수 운반자를 유지 |
| [공통 종료 연속](../neverd-highir-common-terminal-continuations.md) | 선택적 접두어 뒤에서 동등한 HighIR 종료 연속을 공유 |
| [가드된 주소 기저](../neverd-highir-guarded-address-bases.md) | 가드가 이미 디코드된 주소 기저를 0과 비교하면 그 기저에 이름을 붙임 |
| [공유 간접 호출 대상](../neverd-highir-shared-indirect-call-targets.md) | 가드나 인자가 아직 쓰는 계산된 간접 호출 대상을 유지 |
| [리터럴 XOR 동등](../neverd-mba-literal-xor-equality.md) | 평탄화된 피연산자를 포함해 고정 폭 동등에서 리터럴 XOR을 반전 |
| [관측된 플래그 소비자](../neverd-mba-observed-flag-consumers.md) | 공유 MBA 단순화기에서 단일 관측 플래그 창을 투영 |
| [HighC와 LLVMC의 구조화 출구](../neverd-structured-exception-exits.md) | 구조화 C의 가드, 루프, 예외 범위 출구를 읽음 |
| [x87 의미 계약](../x87-semantics.md) | 명령 인식, 표현, 수치 동작, 기능 조회와 현재 제한 |
| [x87 기능 목록](../x87-capabilities.md) | 구현된 x87 경로, 수치 정밀도, 아키텍처 상태의 생성 목록 |
| [오브젝트 검사기](object-inspector.md) | CLI, 워크벤치, SDK에서 디스크 필드와 물리 범위를 확인하고 검증된 복사본을 내보내기 |
| [바이너리 비교](../binary-diff.md) | 네이티브 함수, 기본 블록, 명령의 구조 비교와 저장된 보고서 |
| [버전 비교 그래프](../binary-diff-lineage.md) | 저장된 `.nddiff` 보고서를 원래 바이너리 없이 버전 그래프로 결합 |
| [오프라인 함수 코퍼스](../function-corpus.md) | 알려진 진입점의 ELF 함수 쌍, 읽기 전용 SDK 보기, 독립 실행 검사 |
| [소스 및 네이티브 오브젝트 패치](source-patching.md) | 컴파일러 선택, 네이티브 오브젝트, 바인딩, 예외, 출력 및 검증 프로파일 |
| [소스 패치 계약](../source-patching-details.md) | 소스 패치 가이드 뒤의 컴파일러, 바인딩, 검증 기록 |
| [오프라인 모델 보안 검사](model-scan.md) | GGUF, 분할 Safetensors, 동봉된 템플릿, ONNX 구조 및 로컬 기준 모델 비교 |
| [오프라인 Web 분석](web-analysis.md) | C++ 산출물·소스·바인딩·맵 검사, 메타데이터 정책, SDK 및 현재 검증 범위 |
| [JavaScript 기본 재작성](web-source-rewrite-profile.md) | 명시적 패스, 지역 치환 검사, 정확한 역변환 및 검증 기록에 연결된 로컬 내보내기 |
| [Bun 독립 실행 파일 프로필](web-bun-profile.md) | x64/ARM64 ELF, 단일 아키텍처 Mach-O 및 PE의 한정된 추출 범위, 원본 범위와 고정 테스트 자료의 출처 |
| [ASAR 추출 프로필](web-asar-profile.md) | 내부·외부 파일 캡처 연결, 무결성 상태, 멤버 소비자 및 네이티브 Unicode 의존성 |
| [Electron 증거 프로필](web-electron-profile.md) | 캡처한 진입 경로, 매니페스트·소스 범위, 창·브리지 증거 및 IPC 채널 후보 |
| [HTML 소스 프로필](web-html-profile.md) | 유한 범위의 C++ 스크립트 목록, 캡처한 로컬 참조 및 원본 인라인 소스 앵커 |
| [MIPS 분석](mips.md) | MIPS32/64 ELF 프로필, 지연 슬롯, 정수 ABI, 검증 및 TP-Link 펌웨어 예제 |
| [RISC-V와 PowerPC](riscv-powerpc.md) | RISC-V와 PowerPC ELF, EFI, 모듈 프로필, 검증 및 현재 제한 |
| [SPARC](../sparc.md) | SPARC32 및 SPARC64 ELF 정수 하위 집합, 지연 슬롯, 레지스터 창 |
| [Xtensa](../xtensa.md) | Xtensa ELF 및 ESP 앱 이미지, 레지스터 창, 리터럴 풀 및 현재 제한 |
| [AVR](../avr.md) | 8비트 AVR ELF 실행 파일, 레지스터 쌍, 스택 프레임 및 프로그램 메모리 |
| [Game Boy Advance 카트리지](../game-boy-advance.md) | 선형 카트리지와 명시적 멀티부트 인식, GPIO 로드를 동적으로 유지하는 카트리지 I/O, ARM/Thumb 진입, 헤더 검사 및 세이브 라이브러리 ID |
| [Motorola 68000](architecture-details.md#motorola-68000) | 빅엔디안 68000 ELF 객체, 정적 실행 파일, 선형 Mega Drive 카트리지의 실험적 정수 리프팅과 C 출력. 플랫 이미지는 68010 또는 68020을 명시적으로 고를 수도 있습니다 |
| [Cell SPU](architecture-details.md#cell-spu) | 로컬 스토어의 정적 빅엔디안 ELF32 이미지에 대한 실험적 지원. C 출력은 정수 연산과 부동소수점 연산을 다룹니다. 장치 접근에는 외부 도우미가 필요합니다 |
| [16비트 NE 모듈](../ne.md) | 분할된 NE 목록, 루틴 C 출력 및 현재 제한 |
| [테스트](testing.md) | 테스트 스위트, 생성 fixture, Unicorn 왕복, 증분 명령 |
| [테스트 세부 사항](testing-details.md) | 테스트 가이드 뒤의 스위트 범위, fixture 및 검증 기록 |
| [데스크톱 워크벤치](gui.md) | 고전적인 디스어셈블러 레이아웃, 별도 작업 프로세스, 프로젝트 데이터베이스, 현지화와 MCP 연결 |
| [스택 프레임 수정](../gui-stack-frame.md) | 간결 보기와 전체 스택 배치, 포인터 지역 변수, 정렬, 프로젝트 프레임 수정 |
| [배열, 정렬, 열거 피연산자](../gui-data-presentation.md) | 워크벤치의 배열 만들기, 정렬 만들기, 열거 피연산자 편집 |
| [명령 탐색](../gui-instruction-navigation.md) | 즉시값과 명령 시퀀스 검색, 한 명령 검사, 물리 레지스터 탐색 |
| [NeverD Harness](../../tools/neverd-harness/README.md) | 프로젝트 대화, 모델 프로토콜, 위임 분석, 이동 가능한 메모리 및 GUI 채팅 플러그인 |
| [Harness 도구 센터와 MCP 게이트웨이](harness-tools.md) | 로컬 MCP 서버와 프로세스 플러그인을 한곳에서 관리하고 Harness와 외부 클라이언트에 별도로 권한 부여 |
| [Harness와 워크벤치 아키텍처](harness-architecture.md) | 여러 대상에 걸친 조사, 근거 확인 및 현재 프로젝트에서의 변경 검토에 대한 역할 분담 |
| [분석 이미지 섹션](analysis-sections.md) | C ABI, 워커, CLI, 워크벤치로 구체화된 코드와 데이터 추가; 네이티브 뷰와 프로젝트 저장 |
| [라이브러리 인식](library-recognition.md) | 근거에 따른 STL, ATL/MFC, COM, libc 식별, 프로필 및 복원 가능한 C 코드 접기 |
| [시그니처 자동 선택](signature-selection.md) | `sigs --auto`, SDK, 워크벤치가 쓰는 번들 FLIRT 팩 선택 |
| [Microsoft Windows 타입 라이브러리](../microsoft-windows-types.md) | SDK/WDK에서 Windows 사용자 및 커널 타입 라이브러리를 생성하고 선언 우선순위를 유지 |
| [재현 가능한 타입 라이브러리 날짜](../type-generation-reproducibility.md) | 생성된 타입 라이브러리 고지 날짜를 위한 `SOURCE_DATE_EPOCH` |
| [데스크톱 검증 기록](gui-qualification.md) | 측정된 GUI 증거, 패키징 범위와 남은 플랫폼 검증 |
| [인터프리터 소스 복원](interpreter-recovery.md) | 실험적 x64 인터프리터 특수화, HighC/LLVMC 출력, 실행 전제, 근거와 제한; 중첩 루프 증명 후보; 명시적 탐색 예산과 버전별 C API; 정확한 네이티브에서 LLVM으로의 증명 API |
| [Windows 예외 재구성](windows-exception-reconstruction.md) | SEH/C++ 지원 표, IR 계약, 네이티브 patch 규칙 및 PE 검증 |
| [CPU 실행과 게스트 환경](emulation.md) | 백엔드 선택, 게스트 환경, 네이티브 검증과 현재 제한 |
| [CPU 실행](cpu-execution.md) | 구성, 기능 조회, 백엔드 가용성, 형식화된 결과 |
| [원격 디버깅](../remote-debugging.md) | gdbserver, lldb-server, QEMU 같은 GDB 원격 스텁으로 프로그램 구동 |
| [오프라인 QEMU 저장 검사](../qemu-save-snapshot.md) | 완료된 libvirt 저장에서 캡처된 CPU/APIC 필드, 선택한 장치 상태와 제한된 RAM 읽기를 읽음 |
| [비트벡터 증명 백엔드](solver.md) | 선택적 Z3 증명, 증명 게이트 합성, 독립 검사, query 내보내기 |
| [Linux 및 Android 커널 이미지와 모듈](../linux-kernel.md) | 부팅 형식, 심볼 복원, 커널 내보내기, 모듈 연결 및 i386의 실행 한도가 있는 스칼라 호출과 x86-64 및 arm64의 실행 한도가 있는 호출 |
| [출시된 Android GKI 커널](android-gki-kernels.md) | 출시된 Android GKI 5.10–6.18 프로세스, I/O, 모듈 계약 |
| [게스트 프로세스 에뮬레이션](process-emulation.md) | Linux ELF 프로필, 시작, 서비스, 제한, 테스트 |
| [오프라인 Linux 네트워크 계약](../linux-network-contracts.md) | 게스트 프로세스 작업을 위한 명시적 리졸버, TCP/UDP, poll 및 epoll 입력 |
| [실시간 Linux 프로세스 관찰](../linux-live-proc.md) | 모델링된 프로세스의 제한된 proc 보기. 맵, 작업, 실시간 서술자 링크 포함 |
| [명시적 Linux 장치 트랜잭션](../linux-device-contracts.md) | 분석 입력으로 제공하는 서술자 소유 ioctl 트랜잭션과 읽기 전용 매핑 스냅샷 |
| [Android 네이티브 에뮬레이션](../android-native-emulation.md) | 제한된 API 28 네이티브 라이브러리 프로필, 명시적 입력과 관측 가능한 실패 |
| [Android 애플리케이션 스냅샷](../android-application-runtime.md) | 제한된 Android 네이티브 작업을 위한 애플리케이션, 클래스 로더, JNI 런타임 입력 |
| [Android 로그 읽기](../android-log-reader.md) | 명시적 liblog 스냅샷, 텍스트 및 이벤트 쓰기, 중단 기록 |
| [Android 디렉터리 생성](../android-directory-creation.md) | 명시적 부모 스냅샷을 위한 제한된 noatime tmpfs 디렉터리 제공자 |
| [macOS/iOS 프로세스 환경](darwin-emulation.md) | Mach-O 시작, 기기와 시뮬레이터 구분, Darwin 서비스와 페이지 규칙 |
| [macOS HVF](macos-hvf.md) | 호스트와 동일한 ISA의 하드웨어 실행, 서명 권한, 패키징과 검증 |
| [Windows 드라이버 에뮬레이션](driver-emulation.md) | 제한된 x64 WDM/KMDF 수명 주기, 요청, 하드웨어 시나리오, SEH, PnP 하위 집합, 백엔드 선택 및 제한 |
| [드라이버 선점 스케줄링](driver-scheduling.md) | x64 Windows 드라이버의 선택적 결정적 선점과 가상 시간 |
| [메모리 안전성 검사](memory-safety.md) | 힙 수명과 복사 오버플로 분석: 형식별 신원 계약, 싱크/소스 카탈로그, 판정, 예산, JSON 스키마 |
| [네이티브 메모리 안전성 검사](memory-safety-scan.md) | 수명, 초기화, 경계, 형식 문자열 검사의 CLI와 워크벤치 명령 |
| [프로세스 플러그인 SDK](process-plugin-sdk.md) | 독립 Python 도우미, 프로토콜 및 예제 |
| [Tools 계층](tools-layer.md) | 정확한 플러그인 호출, 고정된 소비자 단계 및 작업 기록 |
| [GUI 프로세스 플러그인](gui-plugins.md) | 관리자, 메뉴 배치, 작업 결과 및 프로세스 프로토콜 |
| [NPH 프로세스 플러그인 호스트](plugin-host.md) | 공유 소유권, 작업 수락, 프로토콜 및 프로세스 수명 |
| [네이티브 플러그인](plugins.md) | 순수 C descriptor ABI, callback과 event, build/link workflow, discovery 및 호환성 규칙 |
| [Java 산출물 복원](jvm-recovery.md) | JVM 클래스 파일 버전, JAR 항목 선택, 타입이 지정된 IR 및 Java 메서드 복원 |
| [Python 산출물 복원](python-recovery.md) | CPython 버전별 지원, PyInstaller 구성 요소, 네이티브 분석, 소스 검증 |
| [Lua 소스 복원](lua-recovery.md) | Lua, LuaJIT, Luau 소스 복원과 현재 제한 |
| [WebAssembly](../wasm.md) | WebAssembly 바이너리 모듈을 C로 디컴파일하는 방법과 현재 제한 |
| [.NET 어셈블리](../cil.md) | CLI 어셈블리 메서드를 C로 디컴파일하는 방법과 현재 제한 |
| [외부 바이트코드 프로필](../bytecode-profiles.md) | 호출자가 지정하는 명령 언어, 인코딩 프로필, 한도가 있는 관찰 |
| [Python 플러그인](python-plugins.md) | 플러그인 작성, 세션·이벤트 API, 격리, 테스트 및 배포 |
| [아키텍처 플러그인](architecture-plugins.md) | 기본 제공 Zenella로 파일을 열거나 Tiny8을 등록하여 디스어셈블리, 제어 흐름 그래프 및 F5 의사 코드 확인 |
| [모바일 지원 개요](mobile.md) | Android / iOS 입력, 소스 출력, CLI 흐름 및 제한 |
| [Android Java 복구](android.md) | APK(multidex)·DEX·smali 파일/디렉터리 → Java. CLI 흐름, 실행 환경, 옵션, JSON 보고서, 오류 처리 및 검증 제한 |
| [iOS 소스 복원](ios.md) | IPA·`.app`·Mach-O → 네이티브 C 및 지원되는 Objective-C / Swift 소스. 입력 선택, 메서드 본문과 배치, CLI/export, JSON 커버리지 보고서, 제한 및 실행 검증 |
| [EVM 디컴파일](evm.md) | 입력, hardfork, 단계별 IR, C/LLVM host ABI, Solidity 복구 및 제한 |
| [Solana SBF 디컴파일](sbf.md) | SBF v0-v4, LLVM IR, C/Rust 출력, 검증 및 알려진 제한 사항 |
| [고정된 Solana SBF 코퍼스 자격](../sbf-corpus.md) | 인증된 프로그램 목록, CALLX 증거 장부 및 자격 명령 |
| [로드맵](roadmap.md) | 상태: native format, EVM, Solana SBF 구현 완료 |
| 다국어 문서 | 위의 언어 링크에서 각 언어의 색인과 프로젝트 개요를 열 수 있습니다 |
| [패킹된 실행 파일 언패킹](unpack.md) | 유한한 게스트 프로세스 관찰을 통한 패킹된 PE32+ 이미지 복구: 진입점 규칙, 재구성된 이미지, 식별, 제한 |
| [명시적 런타임 모듈 및 지속 실행](runtime-modules.md) | 호출자가 제공하는 바이너리와 디버그 파일, 트랜잭션 게스트 매핑, JSON 줄 실행 |

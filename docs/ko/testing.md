**언어**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← 문서 색인](README.md)

# NeverD 테스트

NeverD 테스트는 세 가지를 확인합니다. 표현이 기대한 형태인지, 파이프라인 경로가 바이너리 픽스처를 처리하는지, 생성된 코드가 관측 가능한 동작을 유지하는지입니다. 변경을 다루는 가장 작은 스위트부터 시작하고, 위험한 변경에는 집계 대상을 사용하세요. 각 스위트의 상세 커버리지는 [테스트 세부 사항](testing-details.md)에 있습니다.

<a id="contents"></a>
<!-- i18n-section: contents -->
## 목차

- [테스트 빌드 구성](#configure-a-test-build)
- [증분 CTest 작업 흐름](#incremental-ctest-workflow)
- [일회 실행 대상](#one-shot-targets)
- [코드와 함께 어떤 테스트를 바꿀까요?](#which-tests-should-change-with-code)
- [테스트 레이아웃](#test-layout)
- [픽스처가 만들어지는 방식](#how-fixtures-are-produced)
- [집중 스위트](#focused-suites)
- [할당자 검증](#allocator-validation)
- [가속 라이브러리](#acceleration-libraries)
- [CI와의 관계](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## 테스트 빌드 구성

`BUILD_TESTING`을 켜지 않으면 테스트는 꺼져 있습니다. 전체 스위트에는 Release를 사용하세요. Debug는 assertion을 유지하지만 벤치마크에는 너무 느립니다.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py`는 실행할 때마다 NeverSight 의존성을 갱신합니다. 테스트 증거와 함께 `neverd-dependency-inputs.json`과 `neverd-build-receipt.json`을 보관하세요. 갱신 실패는 통과가 아닙니다.

픽스처에는 `PATH`에 다음 도구가 필요합니다.

- 교차 컴파일용 `clang`, 그리고 링크된 ELF와 PE 픽스처용 `ld.lld`와 `lld-link`.
- SBF 소스 테스트용 `rustc`, 그리고 소스 방언 테스트용 `rustc`와 `go`.
- Windows에서는 리프트와 호출 계약 테스트가 x86_64 Linux 헤더를 내려받습니다. 오프라인 빌드에는 `NEVERD_TEST_LINUX_X64_SYSROOT`를 설정하세요.
- macOS에서 `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"`를 설정하세요. 독립 Clang이 `libSystem`을 찾지 못하면 필요합니다.

건너뛴 테스트는 실행되지 않은 커버리지입니다. 건너뛴 이유를 읽고 통과로 보고하지 마세요. 빌드 프로필은 [기여 가이드](CONTRIBUTING.md)를 보세요.

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## 증분 CTest 작업 흐름

소유 실행 파일을 빌드한 뒤 그 라벨을 실행합니다.

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

한 사례만 실행하려면 이름을 나열한 뒤 선택합니다.

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| 옵션 | 목적 |
|--------|---------|
| `-N` | 실행하지 않고 사례를 나열 |
| `-L '<regex>'` | 테스트 바이너리 라벨로 선택 |
| `-R '<regex>'` | 사례 이름으로 선택 |
| `--output-on-failure` | 실패한 경우에만 출력 표시 |
| `--stop-on-failure` | 첫 실패 후 중지 |
| `--parallel 4` | 한 번에 최대 네 사례 실행 |

CTest는 `DISCOVERY_MODE PRE_TEST`로 사례를 발견하므로 바이너리가 먼저 있어야 합니다. 재사용한 빌드 트리에서는 오래된 실행 파일이 같은 사례를 다시 등록할 수 있습니다. `ctest --show-only=json-v1`을 확인한 뒤 `ctest -I`를 쓰거나 다시 빌드한 바이너리를 직접 실행하세요. 시간 제한은 `cmake/AddNeverD.cmake`에 있습니다.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## 일회 실행 대상

이 대상은 의존성을 빌드하고 CTest를 실행합니다. 예: `cmake --build build-release --target check-neverd`.

| CMake 대상 | 선택 |
|--------------|-----------|
| `check-neverd` | 등록된 모든 테스트 |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | 모든 `NeverDSBF*Tests` 대상 |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic`은 별도의 변환 및 패치 바이너리를 제외합니다. `NeverDIndCallXformTests`와 `NeverDAvxUpperXformTests`에는 바로가기 대상이 없으므로 라벨로 선택하세요.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## 코드와 함께 어떤 테스트를 바꿀까요?

| 변경 | 여기서 시작 | 그다음 고려 |
|--------|------------|---------------|
| 리프터 또는 디코더 | `NeverDLiftTests`의 이름이 지정된 사례 | 일치하는 의미론 왕복 |
| CFG, 함수 탐지, 점프 테이블 | `NeverDLiftTests`의 CFG와 switch 사례 | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, 플래그, 타입, SSA | MedIR과 호출 규약 사례 | ISA 간 `NeverDSemanticTests` 사례 |
| HighIR 또는 구조화 C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| LLVM에서 C로의 출력 | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| 로더 또는 입력 재배치 | `unittests/lift`의 일치하는 형식 픽스처 | 해당 형식의 전체 로드와 디컴파일 테스트 |
| 재작성 코드 생성 | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| 패치가 쓰는 LLVM 변환 | 집중 변환 바이너리 | `NeverDPatchFullTests` |
| C API 또는 CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | 관련 파이프라인 또는 형식 스위트 |
| EVM 또는 SBF | 가장 작은 소유 `NeverDEVM*Tests` 또는 `NeverDSBF*Tests` 대상 | 해당 계열의 모든 대상 |
| Cell SPU | `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape`, `FastSPU` 사례 | `NeverDELFIntegerTargetTests`와 `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests`, `FastM68K.*` | 플랫 이미지 매핑을 바꿀 때는 `NeverDObjectInspectorTests`와 `NeverDSessionCAPITests` |
| Game Boy Advance | `NeverDGameBoyAdvanceTests`와 `NeverDLiftTests`의 `GameBoyAdvancePipeline` 사례 | 카트리지 검사가 바뀌면 `NeverDObjectInspectorTests` |
| Libc 인식 | `NeverDLibCTests` | 의미론 호출과 ABI 사례 |
| 메모리 안전 분석 | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| 프로세스 실행 | `NeverDTestProcessTests` | 지원하는 각 호스트에서 영향받은 사례 하나 |
| 오프라인 함수 코퍼스 | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | [함수 코퍼스](../function-corpus.md) 파이프라인 |

가장 낮은 안정 경계에서 테스트하세요. 리프터 동작을 확정하려면 LowIR 형태 테스트를 쓰고, 그럴듯한 두 형태가 다르게 동작할 수 있으면 왕복을 쓰세요. 함수 전체의 골든 덤프보다 작은 assertion을 선호하세요.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## 테스트 레이아웃

`add_neverd_unittest`는 GoogleTest 실행 파일 하나를 만들고 각 사례에 대상 이름과 같은 CTest 라벨을 줍니다. `unittests/` 아래 대부분의 디렉터리는 `lib/`의 구성 요소를 반영합니다.

| 소스 | 대상과 CTest 라벨 | 커버리지 |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | 리프터, IR 단계, 로더, 재배치, 디컴파일과 패치 |
| `unittests/semantic` | `NeverDSemanticTests` | 명령, ABI, 제어 흐름, C 식 의미론 |
| `unittests/semantic` | `NeverDPatchFullTests` | 네 ISA와 세 형식에 걸친 재작성 동등성 |
| `unittests/semantic` | `NeverD*XformTests` | 빠르게 다시 링크되는 작은 변환 탐침 |
| `unittests/loader` | `NeverDRawISATests` | 원시 바이트에서 명령 집합 식별 |
| `unittests/libc` | `NeverDLibCTests` | 알려진 libc 이름과 분류 |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | 힙 수명 감사와 복사 오버플로 탐지 |
| `unittests/evm` | `NeverDEVM*Tests` | EVM 디코딩, 분석, 의미론과 백엔드 |
| `unittests/sbf` | `NeverDSBF*Tests` | SBF 로딩, 검증, 의미론과 백엔드 |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | 네이티브와 Python 플러그인 |
| `unittests/corpus` | `NeverD*EHCorpusTests` | 실제 바이너리의 예외 메타데이터 |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | 자식 프로세스, 인용, 리디렉션과 종료 코드 |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt)와 각 디렉터리의 `CMakeLists.txt`가 등록의 기준입니다.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### 고정 바이너리 코퍼스

`unittests/corpus`는 실제 툴체인으로 빌드한 바이너리의 서브모듈이며, 각각 다이제스트로 고정되고 최소 복원 기대가 있습니다. 구성 시점에 켜세요.

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

각 계열에도 `check-neverd-windows-eh-corpus` 같은 자체 대상이 있습니다.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## 픽스처가 만들어지는 방식

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### 생성 픽스처와 체크인 픽스처

`unittests/lift/CMakeLists.txt`는 빌드 중에 C와 어셈블리 픽스처를 교차 컴파일합니다. `NeverDLiftTests`를 빌드하면 `lift-test-objects`를 통해 픽스처가 갱신됩니다. 수동 실험에서 이 테스트가 다른 CLI를 가리키게 하려면 `NEVERD`를 설정하세요.

`unittests/safety/fixtures/binaries`는 x86-64와 AArch64용 체크인 PE, ELF, Mach-O 이미지를 보관합니다. 하나라도 없으면 구성이 실패합니다. `make -C unittests/safety/fixtures matrix`로 다시 생성하세요.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Unicorn 차분 왕복

1. 작은 C 또는 어셈블리 사례를 쓰거나 LLVM IR을 만듭니다.
2. Clang 또는 LLVM으로 대상에 맞게 컴파일합니다.
3. 원래 기계어를 Unicorn에서 실행하고 결과를 기록합니다.
4. NeverD로 리프트한 뒤 방출된 LLVM IR을 다시 기계어로 컴파일합니다.
5. 같은 ABI, 입력, 메모리 레이아웃, CPU 모델로 새 코드를 실행합니다.
6. 결과를 비교합니다.

공유 드라이버는 [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp)입니다. 그 경로의 디컴파일된 C를 시험하려면 `NEVERD_SEMANTIC_HIGHC=1` 또는 `NEVERD_SEMANTIC_LLVMC=1`을 설정하세요. 변경을 판단하려면 그런 두 실행의 실패 사례를 비교하세요. 결정론적인 의미론 실패는 테스트를 실패시켜야 하며, 건너뛰기는 빠진 외부 도구에만 쓰세요.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### EVM과 SBF 차분 테스트

EVM과 SBF 스위트는 생성된 백엔드를 독립 인터프리터와 비교합니다. 어느 계열이든 바꾼 뒤에는 그 계열의 모든 대상을 실행하세요. EVM의 경우 실제 업스트림 감사도 실행하세요.

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

공식 오라클이나 코퍼스가 필요한 SBF 사례는 `NEVERD_SBPF_ORACLE`과 `NEVERD_AGAVE_CONFORMANCE_ROOT`가 설정되지 않으면 로컬에서 건너뜁니다. [EVM 디컴파일](evm.md)과 [Solana SBF 디컴파일](sbf.md)을 보세요.

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## 집중 스위트

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### 비정상 ELF 입력

메모리에서 직접 점프 50,000회, 손상된 섹션 헤더 테이블 및 4 GiB 희소 세그먼트를 함께 테스트합니다. 분석 완료 여부뿐 아니라 명령어 커버리지와 반환값도 확인합니다.

`ET_EXEC` 및 `ET_DYN` 분석 시 독립적으로 검증한 `PT_LOAD` 매핑을 대신 사용할 수 있습니다. 입력은 변경하지 않고 `elf.section_table_invalid`를 보고합니다. 테이블이 없는 것 자체는 오류가 아닙니다. `ELFLoader::validateBuffer`는 여전히 손상된 테이블을 거부합니다. 로더는 대상 명령어 집합과 ABI를 계속 검증합니다.

복구하려면 파일 데이터가 있는 `PT_LOAD`가 하나 이상 필요합니다. `ET_REL` 오브젝트의 섹션 테이블을 대체하거나 0번 섹션 헤더에 저장된 프로그램 헤더 수(`PN_XNUM`)를 추정하지 않습니다. 4 GiB 테스트에서는 가상 주소 범위를 유지하지만 파일 데이터가 있는 앞부분만 읽을 수 있습니다.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### 빠른 디컴파일 검사

`NeverDFastDecompileTests`는 각 아키텍처의 작은 수작업 어셈블 이미지에서 빠른 경로를 실행합니다. 생략된 함수는 따로 세세요. 생략은 개선이 아닙니다.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### GUI 함수 목록과 탐색

워크벤치 테스트는 페이징, 취소, 필터 재시도, 탐색을 다룹니다. [데스크톱 워크벤치](gui.md)를 보세요.

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### 구조적 바이너리 비교

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

이 회귀는 성능 순위를 정하지 않습니다. [바이너리 비교](../binary-diff.md)를 보세요.

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### 라이브러리 인식

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

[라이브러리 인식](library-recognition.md)을 보세요.

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### MIPS ELF 분석과 소스 왕복

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

네이티브 왕복 `unittests/lift/mips/native-object-roundtrip.py`는 Linux에서 MIPS용 `qemu-user`와 GNU binutils가 필요합니다. [MIPS 분석](mips.md)을 보세요.

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### 소스 및 네이티브 객체 치환 테스트

`NeverDSourcePatchTests`는 C API, CLI, 게시와 예외를 다룹니다. `NeverDSourcePatchMatrixTests`는 네 아키텍처와 세 형식을 다루고, `SourcePatchPE`는 PE 언와인드 행을 확인합니다. `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE`을 호환 Clang으로 가리키세요. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1`은 빠진 Windows 런타임 입력을 실패로 바꿉니다. [소스 및 네이티브 객체 패치](source-patching.md)를 보세요.

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### CPU, 프로세스, 드라이버 검사

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests`는 사용 가능한 x64 KVM 호스트가 필요합니다. `NeverDThreadPointerTests`는 x64와 ARM64에서 스레드 포인터 접근을 확인합니다. 드라이버는 `NEVERD_ENABLE_DRIVER_EMULATION=ON`으로 구성하세요.

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp`는 각 검사된 백엔드를 Unicorn과 비교합니다. [CPU 실행](../architecture.md#cpu-execution), [게스트 프로세스 에뮬레이션](process-emulation.md), [Windows 드라이버 에뮬레이션](driver-emulation.md)을 보세요.

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### 검증된 ARM64 CPU 측정 재현

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

다시 빌드하기 전에 기준 실행 파일을 저장한 뒤 둘을 비교하세요.

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

이것은 마이크로벤치마크이며 전체 OS 처리량을 측정하지 않습니다. [macOS HVF](macos-hvf.md)를 보세요.

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### 런타임 모듈 리소스와 지속 버퍼

[명시적 런타임 모듈과 지속 실행](../runtime-modules.md#verification)이 스위트를 나열합니다. 위의 CPU 전용 빌드와 실행이 꺼진 빌드도 시험하세요. 후자에서는 `NeverDExecutionSDKDisabledTests`가 SDK를 확인합니다.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Android 클래스 인벤토리 성능

측정하기 전에 `check-neverd-mobile`을 실행하세요. 실행마다 새 출력 디렉터리를 사용하세요.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## 할당자 검증

할당자 테스트는 LLVM 없이 실행할 수 있습니다.

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

전체 빌드에서는 `NeverDAllocatorTests`가 SDK 할당도 확인합니다.

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

시스템 할당자를 다루려면 `-DNEVERD_ENABLE_MIMALLOC=OFF`로 독립 실행을 반복하세요. 성능을 비교하려면 옵션을 끄고 켠 같은 리비전을 빌드하고, 동일한 입력에서 `neverd-bench` 실행을 번갈아 한 뒤, 두 빌드가 같은 결과를 내는지 확인하세요.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## 가속 라이브러리

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

기준선에는 네 `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` 옵션을 모두 `OFF`로 두고 반복하세요. Unix에서는 `NEVERD_ENABLE_MIMALLOC=OFF`, Debug, ASan/UBSan도 확인하세요. oneTBB 스케줄러는 첫 사용 이후의 fork와 SDK의 동적 해제를 지원하지 않습니다. 그런 호스트는 `NEVERD_ENABLE_TBB=OFF`가 필요합니다. `neverd-acceleration-bench` 또는 `neverd-sorted-search-bench`로 측정하고 모든 출력을 비교하세요.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## CI와의 관계

- `CI`는 Linux, macOS, Windows에서 테스트를 켠 Release를 빌드합니다. `Repository and script checks` 작업이 먼저 실행되고, `Source provenance`가 나란히 실행됩니다.
- `scripts/audit_ci_test_inventory.py`는 발견된 테스트를 확인하고, `scripts/audit_ci_test_results.py`는 선택된 각 테스트를 그 결과와 대조합니다.
- `LLVM Style`는 문서 검사를 실행합니다. `EVM Upstream Audit`는 EVM 감사를 실행합니다. `Desktop GUI`는 `tools/neverd-qt/`를 소유합니다.
- 어떤 단일 CI 샤드도 비싼 스위트를 모두 실행하지 않으므로, 모든 교차 도구가 있는 로컬 `check-neverd`가 가장 완전한 신호입니다.

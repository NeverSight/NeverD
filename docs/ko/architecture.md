**언어**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← 문서 인덱스](README.md)

# NeverD 아키텍처

이 가이드는 NeverD가 소유한 코드를 안내합니다. 바이너리가 엔진을 어떻게 흐르는지, 각 결정을 어느 구성 요소가 맡는지, 어디를 고쳐야 하는지를 보여 줍니다. LLVM, Capstone, Unicorn은 각자 고유한 아키텍처를 유지합니다. 개별 명령, 형식, 백엔드의 상세 계약은 [아키텍처 세부 사항](architecture-details.md)에 있습니다.

<a id="contents"></a>
<!-- i18n-section: contents -->
## 목차

- [시스템 경계](#system-boundary)
- [IR 표현과 경로](#ir-representations-and-routes)
- [구성 요소 맵](#component-map)
- [엄격 리프트 계약](#strict-lifting-contract)
- [형식과 ISA 소유권](#format-and-isa-ownership)
- [지원 범위와 테스트 깊이](#support-and-test-depth)
- [수정 위치](#where-to-edit)
- [디렉터리 레이아웃](#directory-layout)
- [소스 및 객체 치환](#source-and-object-replacement)
- [CPU 실행](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## 시스템 경계

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

모든 클라이언트는 `include/neverd/sdk/NeverDCAPI.h`의 공개 C API를 통해 엔진을 사용합니다. `tools/neverd`의 CLI는 명령을 해석하고 `neverd_session_t`를 만듭니다. 엔진 상태는 `lib/sdk/capi/SessionImpl.h`에 있습니다. `neverd_session_load`는 로더를 선택하고 `BinaryImage`를 만들며, IR 연산은 필요할 때 `lib/pipeline/Pipeline.cpp`를 실행합니다. `neverd` 실행 파일은 `neverd_shared`에 링크되며, 이 라이브러리는 구성 요소 아카이브와 그 LLVM 및 Capstone 의존성을 비공개로 유지합니다.

Qt 워크벤치는 프로젝트 쓰기와 탐색을 하나의 `neverd-worker`에 보내고, 소스, IR, 그래프 읽기는 최대 두 개의 일회용 읽기 전용 워커에서 실행합니다. 모든 워커가 같은 C API를 쓰므로, 이 분리는 별도의 엔진 의미론을 추가하지 않습니다. [데스크톱 워크벤치](gui.md)를 보세요.

빌드 시점 정책은 실행 파일 경계에 있습니다.

- `cmake/NeverDMimalloc.cmake`가 프로세스 할당자를 선택합니다. `libneverd`, 플러그인, 구성 요소 아카이브는 호스트의 할당자를 쓰고, SDK를 임베드하는 애플리케이션은 자체 할당자를 유지합니다.
- `cmake/NeverDPerformance.cmake`가 가속 공급자를 소유합니다. 구성 요소는 `neverd_task_scheduler`를 통해 공유 oneTBB 스케줄러에 도달합니다.
- `cmake/NeverDForks.cmake`는 각 빌드 전에 `scripts/build.py`를 통해 NeverSight 의존성 브랜치를 해석하고, 컴파일을 위한 소스 스냅샷 하나를 고정합니다.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## IR 표현과 경로

| 단계 | 목적 | 소유자 |
|-------|---------|-------|
| **LowIR** | 아키텍처 중립 `NdOp` 연산, 기본 블록, CFG와 점프 테이블 | `lib/ir/low` |
| **MedIR** | 타입, 호출 규약, 메모리와 스택 모델, 플래그와 SSA에 가까운 데이터 흐름 | `lib/ir/med` |
| **HighIR** | 읽기 쉬운 C를 위한 구조화된 식과 제어 흐름 | `lib/ir/high` |
| **LLVM IR** | 최적화, LLVM에서 유도한 C, 코드 생성과 바이너리 재작성 | `lib/backend/llvm` |

`LowIR -> MedIR`은 공유됩니다. 그 이후 경로는 실행하는 명령에 따라 달라집니다.

- 기본 디컴파일은 `MedIR -> HighIR -> C`를 사용하며, `lib/backend/c/HighC`가 C를 출력합니다.
- `lift`, `decompile --llvm`, `patch`는 `MedIR -> LLVM IR`을 사용하고 HighIR을 건너뜁니다. `lib/backend/c/LLVMC`는 LLVM IR에서 C를 출력합니다.
- `neverd fast-decompile`은 `lib/fast`의 별도 경로입니다. 로더, 디코더, 리프터를 재사용하지만 MedIR이나 HighIR을 만들지 않습니다. 출력은 읽기 전용입니다.
- 실험적 [인터프리터 소스 복원](interpreter-recovery.md) 단계는 MedIR 전에 엄격하게 리프트된 LowIR을 특화합니다. 그 증거는 네이티브 명령 및 패치 인증서와 분리되어 유지됩니다.

번역 조회 함수는 전달받은 문자열을 가변 인자 호출의 서식 문자열로 넘길 수 있습니다. 소스 매개변수를 복원할 때는 가져온 함수에서 메시지를 나타내는 인자의 역할을 이 문자열에 적용합니다. 직접 호출자가 제공한 읽기 전용 서식이 일치하고 용도가 서로 충돌하지 않을 때만 해당 호출 지점에서 치환 인자의 형식을 별도로 추론합니다. 전용 스택 슬롯에 임시 저장한 값의 용도는 원래 매개변수에 귀속되지만 저장 공간의 소유권은 이전되지 않습니다. 이런 관찰만으로는 네이티브 ABI를 확정하지 않으며 가변 인자 선언도 변경하지 않습니다.

호출자가 하위 바이트를 확장하지 않았을 가능성이 있으면 HighIR은 보통 함수 진입 시 정수 승격 후의 타입을 유지합니다. 내보내지 않은 x86-64 ELF 함수에서 하위 바이트만 같은지 비교하고 직접 호출 지점에서 서로 다른 인수를 일관된 방식으로 확장해 전달한다면 소스 매개변수의 타입을 더 구체화할 수 있습니다. 바이트 지역 변수가 부호 확장 또는 0 확장한 로드 결과를 담은 더 넓은 지역 변수의 값을 복사할 수도 있습니다. 생존성 검사를 모두 통과한 경우에만 비교 시 더 넓은 지역 변수를 대신 읽습니다. 원래 메모리 읽기는 유지하며 새 읽기를 추가하지 않습니다.

`PipelineOptions::allowsAnalysisRecovery`는 표시용 복원과 바이너리 출력을 분리합니다. 표시 경로는 잠정 본문을 유지할 수 있으며, LowIR, MedIR, HighIR은 이를 `AnalysisOnly`로 표시합니다. 패치, LLVM 리프트, 인터프리터 특화는 엄격하게 유지되므로, 표시가 성공해도 그 함수가 패치나 네이티브 예외 처리 자격을 얻지는 않습니다.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## 구성 요소 맵

각 구성 요소는 `add_neverd_component_library`가 만드는 정적 아카이브입니다. 공개 헤더는 이 디렉터리를 `include/neverd` 아래에 그대로 반영합니다.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### 핵심 파이프라인

| 디렉터리 | 책임 |
|-----------|----------------|
| `lib/loader` | 형식 탐지, PE/COFF, ELF, Mach-O 로딩, `BinaryImage`와 함수 발견 |
| `lib/decode` | Capstone과 네이티브 디코딩, 리프터로의 디스패치 |
| `lib/lift` | 각 ISA에 대해 직접 작성한 명령 의미론 |
| `lib/ir` | 공통 타입, LowIR, MedIR, HighIR과 내장 연산 |
| `lib/pipeline` | 함수 탐지와 모든 IR 경로의 조율 |
| `lib/backend/c` | HighC와 LLVMC 렌더링, 그리고 C++, Rust, Go 표기 |
| `lib/backend/llvm` | MedIR에서 LLVM으로의 하향 변환 |
| `lib/backend/codegen` | 코드 생성, PE/ELF/Mach-O 패치와 제자리 재작성 |
| `lib/pass` | LLVM IR 변환, 단순화, 난독화 패스 |
| `lib/fast` | 빠른 디컴파일 값 모델과 프린터 |
| `lib/sdk` | 공개 C ABI, 세션, 질의, 영속성과 플러그인. 엔진을 `libneverd`로 모읍니다 |
| `lib/support` | 공유 헬퍼와 SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### 타입, 심볼, 라이브러리

| 디렉터리 | 책임 |
|-----------|----------------|
| `lib/debug` | DWARF, PDB, 링커 맵 디버그 정보 |
| `lib/types` | 로컬 타입 라이브러리, PDB 타입 가져오기와 타입 렌더링 |
| `lib/sigs` | 시그니처 파싱, 데이터베이스와 매칭 |
| `lib/libc` | C 라이브러리 루틴의 호출 모델 |

[로컬 타입 경계](../architecture-details.md#local-types-boundary), [Microsoft Windows 타입 라이브러리](../microsoft-windows-types.md), [재현 가능한 타입 라이브러리 날짜](../type-generation-reproducibility.md)를 보세요.

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### 분석과 증명

| 디렉터리 | 책임 |
|-----------|----------------|
| `lib/analysis/core` | 공유 분석, 유한 도메인과 증명 조율 |
| `lib/analysis/llvm` | LLVM 가져오기, 스칼라 동등성과 루프 복원 |
| `lib/analysis/arch` | ISA별 복원 어댑터. 네이티브 인터프리터 복원은 x64에만 구현되어 있습니다 |
| `lib/analysis/bytecode` | 외부 바이트코드 검증과 하향 변환. JVM, Lua, Python을 포함합니다 |
| `lib/symbolic` | 기호 실행, 제한된 경로 탐색과 MBA 단순화 |
| `lib/solver` | 비트벡터 인코딩과 SAT 풀이. 선택적 Z3 백엔드를 포함합니다 |
| `lib/concolic` | 재생을 동반한 콘콜릭 분기 뒤집기 |
| `lib/safety` | 힙 수명 감사와 복사 오버플로 탐지 |
| `lib/diff` | 구조적 바이너리 비교 |

결론이 나지 않은 솔버 결과는 재작성을 허가하지 않습니다. [비트벡터 증명 백엔드](solver.md)를 보세요.

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### 실행과 기타 입력

| 디렉터리 | 책임 |
|-----------|----------------|
| `lib/emulation` | 선택적 CPU 실행과 게스트 OS 모델 |
| `lib/translate` | 실험적 x86-64에서 AArch64로의 번역 |
| `lib/modules` | 호출자가 선언한 런타임 모듈 |
| `lib/unpack` | 패킹된 실행 파일의 복원 |
| `lib/patch` | 대화형 바이트 패치, 어셈블과 내보내기 |
| `lib/evm` | EVM 분석과 방출 |
| `lib/sbf` | Solana SBF 분석과 방출 |
| `lib/dalvik` | 공유 DEX 디코딩과 제한된 실행 |
| `lib/model` | 오프라인 모델 스캔 |
| `lib/web` | 오프라인 웹 산출물 분석 |
| `lib/plugin` | 프로세스 플러그인 호스트 |
| `lib/tools` | 플러그인 호스트 위의 도구 호출 |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## 엄격 리프트 계약

디코더와 리프터는 엄격 모드에서 시작합니다. 명령이 디코드되었지만 리프터가 없으면 리프터는 주소, 니모닉, 피연산자와 함께 `UnliftedInstruction`을 던집니다. 그런 명령을 건너뛰거나 추측하거나 `NOP`으로 바꾸지 말고, 계속 진행하려고 예외를 잡지도 마세요. 잘못된 인코딩은 엄격 리프트를 꺼도 디코딩에 실패합니다.

검사 목적으로 `decompile --func`와 워크벤치는 거부된 명령 주변의 부분 C 보기를 유지하고 그 주소를 표시합니다. 알 수 없는 길이는 그 경로만 멈춥니다. 이 보기는 재컴파일할 수 없으며, `--check-all`, 전체 단위 출력, 네이티브 리프트는 여전히 거부를 보고합니다.

함수를 받아들이려면 디코드된 명령과 제어 흐름 증거가 필요합니다. 언와인드 메타데이터가 없어도 엔트리를 배제하지 않으며, 코드를 받아들였다고 예외를 재작성할 권한이 생기지는 않습니다.

거부를 고치려면:

1. 해당 아키텍처의 가장 작은 픽스처로 재현합니다.
2. `lib/lift/<ISA>`에 의미론을 추가합니다.
3. `unittests/lift`에서 LowIR 형태를 확인합니다.
4. 명령에 관측 가능한 동작이 있으면 `unittests/semantic`에 Unicorn 왕복을 추가합니다.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## 형식과 ISA 소유권

로딩과 재작성은 서로 떨어져 있습니다.

| 형식 | 로딩과 입력 재배치 | 패치와 출력 재배치 |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

리프터는 X86, AArch64, ARM, MIPS, RISCV, PowerPC, SPARC, Xtensa, AVR, M68K, SPU에 대해 `lib/lift/<ISA>`에 있으며, 선언은 `include/neverd/lift`에 있습니다. 대상별 LLVM 방출은 `lib/backend/llvm/<ISA>`에, 코드 생성은 `lib/backend/codegen/<ISA>`에 있습니다.

공유 패스의 새 대상별 규칙은 인라인 아키텍처 검사 대신 대상별 표에 두세요.

- ISA 사실은 `TargetRegInfo` 특성이며 `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`에 있습니다.
- 호출 규약 규칙은 `CallArgumentConvention` 항목이며 `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`에 있고, `MedCallConvention.cpp`에 등록됩니다.
- 반환하지 않는 함수는 `include/neverd/libc` 아래에서 런타임별로 나열됩니다.

다른 대상에는 전용 가이드가 있습니다. [MIPS 분석](mips.md), [RISC-V와 PowerPC](riscv-powerpc.md), [SPARC](../sparc.md), [Xtensa](../xtensa.md), [AVR](../avr.md), [Game Boy Advance](../game-boy-advance.md), [16비트 NE](../ne.md), [EVM 디컴파일](evm.md), [Solana SBF 디컴파일](sbf.md). 관리 입력과 바이트코드 입력에도 전용 가이드가 있습니다. [Java 산출물 복원](jvm-recovery.md), [Python 산출물 복원](python-recovery.md), [Lua 소스 복원](lua-recovery.md), [WebAssembly](../wasm.md), [.NET 어셈블리](../cil.md). Motorola 68000 계약과 나머지 명령 규칙은 [아키텍처 세부 사항](architecture-details.md#motorola-68000)에 있습니다. [Cell SPU](architecture-details.md#cell-spu)도 보세요. 사용자를 위한 명령과 IR 설명은 [명령 참조](../instruction-reference.md)와 [IR 참조](../ir-reference.md)에 있습니다. 조회 소유와 현재 제한은 [x87 의미 계약](../x87-semantics.md)을 보세요.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## 지원 범위와 테스트 깊이

README 지원 행렬의 모든 칸은 구현되어 있지만, 어떤 칸도 모든 옵코드, ABI 경계 사례, 툴체인을 빠짐없이 다루지는 않습니다. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp`는 12개 칸 모두에 대해 재작성 백엔드를 다룹니다. 통합 깊이는 다릅니다.

| 형식 | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | 링크된 픽스처 | 백엔드 그리드 | 링크된 픽스처 | 링크된 Thumb 픽스처 |
| ELF | 링크된 픽스처 + 왕복 | 객체 파이프라인 + 왕복 | 링크된 픽스처 + 왕복 | 링크된 픽스처 + 왕복 |
| Mach-O | 링크된 픽스처\* | PIC/no-PIC 객체 파이프라인\* | 링크된 픽스처\* | 백엔드 그리드 |

- **링크된 픽스처**: 링크된 실행 파일이 로더, 파이프라인, 패치를 거칩니다.
- **객체 파이프라인**: 재배치 가능한 객체가 로딩, 모든 IR 단계, 디컴파일을 거치며, 링크하거나 패치된 바이너리를 실행하지는 않습니다.
- **백엔드 그리드**: 대표 IR이 재작성 코드 생성기를 거치고 Unicorn에서 비교되며, 해당 형식의 로더는 거치지 않습니다.
- `*`: Mach-O 픽스처는 대상용 호스트 툴체인이 필요합니다. 최신 macOS는 i386 실행 파일을 링크할 수 없으므로 i386은 thin 객체를 사용합니다.

실행 명령은 [테스트 가이드](testing.md)를 보세요.

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## 수정 위치

| 변경 | 여기서 시작 | 검증 |
|--------|------------|-------------|
| 명령 추가 또는 수정 | `lib/lift/<ISA>`. 디스패치가 바뀌면 공개 리프터 헤더 | `unittests/lift`와 `unittests/semantic`의 왕복 |
| `NdOp` 추가 | `include/neverd/ir/NdOps.h`, 그다음 해당 연산의 모든 소비자 | `NeverDLiftTests`와 관련 `NeverDSemanticTests` 사례 |
| CFG 또는 함수 발견 변경 | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | CFG와 점프 테이블 리프트 테스트, 집중 변환 스위트 |
| PE 입력 재배치 또는 언와인드 규칙 추가 | `lib/loader/COFF` | `COFFARMFormatTests` 또는 새 로더 픽스처 |
| PE 출력 재배치 또는 패치 규칙 추가 | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests`와 PE 백엔드 그리드 |
| ELF 또는 Mach-O 동작 변경 | `lib/loader/<Format>` 또는 `lib/backend/codegen/<Format>` | 일치하는 형식 테스트와 재작성 그리드 |
| MedIR 또는 ABI 복원 변경 | `lib/ir/med` | 호출 규약 리프트 테스트와 ISA 간 왕복 |
| 구조화된 제어 흐름 변경 | `lib/ir/high` | `NeverDCFGLoopXformTests`와 구조화 C 테스트 |
| LLVM 변환 추가 | `lib/pass/ir`와 `include/neverd/pass/ir` | 집중 변환 스위트. 패치 출력이 바뀌면 `NeverDPatchFullTests`도 |
| C API 연산 추가 | `include/neverd/sdk/NeverDCAPI.h`와 `lib/sdk/capi/NeverDCAPI*.cpp`. 상태만 바꿀 때는 `SessionImpl.h` | SDK와 CLI 테스트. `neverd_last_error`와 할당 관례를 유지 |
| CLI 명령 추가 | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp`와 `neverd.cpp`의 디스패치 | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| 메모리 안전 분석 변경 | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests`와 `NeverDSafetyIntegrationTests` |
| 의미론 회귀 추가 | `unittests/semantic`의 집중 파일. `unittests/semantic/CMakeLists.txt`에 등록 | 해당 테스트 바이너리를 빌드한 뒤 `ctest -R` 실행 |

수정은 좁게 유지하세요. 균일성만을 위해 관련 없는 로더, 리프터, 백엔드를 건드리지 마세요.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## 디렉터리 레이아웃

- 아키텍처별 구현은 해당 구성 요소의 `X86/`, `ARM/`, `AArch64/` 아래에 둡니다. `X86/`는 i386, x64, x87을 포함합니다. 공유 디스패처와 인터페이스는 구성 요소 수준에 둡니다.
- C 렌더러는 아키텍처 헬퍼를 `render/<architecture>/`에, 공유 인터페이스를 `render/HighC/`와 `render/LLVMC/`에 둡니다.
- 실행, 분석, 언패킹 코드는 `arch/<target>/`를 사용합니다.
- 형식 코드는 ELF, COFF, Mach-O별로 묶으며, 형식이 소유한 인코딩과 언와인드 기록도 포함합니다.
- 아키텍처별 테스트는 `x86/`, `x86_64/`, `x86_32/`, `arm32/`, `aarch64/`에 둡니다.

파일을 옮겨도 구성 요소 대상, 내보낸 심볼, 명령 의미론은 바뀌지 않습니다.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## 소스 및 객체 치환

`SourcePatchCompiler`는 컴파일러 신원과 산출물 선택을 소유합니다. `validateSourcePatchTarget`는 소스와 제공된 IR을 수락하고, `bindSourcePatch`는 IR 엔트리 매핑을 인증합니다. `PatchObject`는 네이티브 섹션, 재배치, FDE 범위를 소유합니다. `COFFSourceImage`는 컴파일러가 만든 PE 출력을 설치합니다. 두 경로 모두 `publishSourcePatch` 트랜잭션으로 게시합니다. [소스 및 네이티브 객체 패치](source-patching.md)를 보고, SEH와 C++ 언와인드는 [Windows 예외 재구성](windows-exception-reconstruction.md)을 보세요.

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## CPU 실행

`lib/emulation`은 게스트 OS와 독립적으로 게스트 코드를 실행합니다. `NEVERD_ENABLE_CPU_EMULATION`으로 단독 빌드하거나, x64 Windows 드라이버 환경을 더하려면 `NEVERD_ENABLE_DRIVER_EMULATION`과 함께 빌드합니다.

| 디렉터리 | 책임 |
|-----------|----------------|
| `core/` | 메모리, 폴트, 레지스터와 공유 실행 규칙 |
| `arch/` | x64와 ARM64 상태, 명령 수락과 페이지 테이블 |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows), HVF (macOS) |
| `abi/` | 게스트 호출 규약 |
| `runtime/` | CPU 세션과 작업량 예산 |
| `os/` | Windows, Linux, Android, Darwin 모델 |

검사된 계약에서는 `auto`가 ISA가 맞으면 호스트의 하드웨어 백엔드를, 그렇지 않으면 Unicorn을 고릅니다. 사용할 수 없는 하드웨어는 오류이며, 실행은 효과가 발생한 뒤에 백엔드를 바꾸지 않습니다. Linux ARM64 KVM과 Windows ARM64 WHP에는 아직 검증 공백이 있습니다.

[CPU 실행](cpu-execution.md), [CPU 실행과 게스트 환경](emulation.md), [게스트 프로세스 에뮬레이션](process-emulation.md), [macOS/iOS 프로세스 환경](darwin-emulation.md), [macOS HVF](macos-hvf.md), [Windows 드라이버 에뮬레이션](driver-emulation.md)을 보세요. 또한 [원격 디버깅](../remote-debugging.md), [Android 네이티브 에뮬레이션](../android-native-emulation.md), [배포된 Android GKI 커널](android-gki-kernels.md), [Linux 및 Android 커널 이미지와 모듈](../linux-kernel.md), [런타임 모듈](runtime-modules.md), [언패킹](unpack.md), [드라이버 스케줄링](driver-scheduling.md), [오프라인 QEMU 저장 검사](../qemu-save-snapshot.md)를 보세요.

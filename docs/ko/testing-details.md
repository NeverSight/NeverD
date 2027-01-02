**언어**: [English](../testing-details.md) | [简体中文](../zh-CN/testing-details.md) | [繁體中文](../zh-TW/testing-details.md) | [日本語](../ja/testing-details.md) | [한국어](testing-details.md) | [Français](../fr/testing-details.md) | [Deutsch](../de/testing-details.md) | [Español](../es/testing-details.md) | [Italiano](../it/testing-details.md) | [Русский](../ru/testing-details.md) | [العربية](../ar/testing-details.md)

# 테스트 세부 사항

이 참조 문서는 [테스트 가이드](testing.md) 뒤의 상세한 스위트 범위, fixture, 검증 기록을 담습니다. 테스트, 대상, 옵션으로 검색하세요. 전체 영어판은 [영어 참조 문서](../testing-details.md)에 있습니다.

**목차**

- [추가 설명](#추가-설명)
- [Cell SPU](#cell-spu)
- [Motorola 68000](#motorola-68000)
- [진입 스택 값의 소스 복원](#진입-스택-값의-소스-복원)
- [레거시 GS 복원 테스트](#레거시-gs-복원-테스트)
- [MXCSR 복원 검사](#mxcsr-복원-검사)
- [세그먼트 쓰기 복원 검사](#세그먼트-쓰기-복원-검사)
- [구체적 진입 메모리 시드](#구체적-진입-메모리-시드)
- [테스트 빌드 구성](#테스트-빌드-구성)
- [인터프리터 복원 검사](#인터프리터-복원-검사)
- [x64 x87 컨텍스트 소유권](#x64-x87-컨텍스트-소유권)
- [구조화된 C 제어 흐름 및 호출 검사](#구조화된-c-제어-흐름-및-호출-검사)
- [LLVM C 객체 저장 공간](#llvm-c-객체-저장-공간)
- [CPU 실행 테스트](#cpu-실행-테스트)
- [Linux 프로세스 프로필 테스트](#linux-프로세스-프로필-테스트)
- [드라이버 에뮬레이션 검사](#드라이버-에뮬레이션-검사)
- [테스트 배치](#테스트-배치)
- [fixture 생성 방식](#fixture-생성-방식)
- [일회성 target](#일회성-target)
- [증분 CTest 워크플로](#증분-ctest-워크플로)
- [코드와 함께 바뀌어야 하는 테스트](#코드와-함께-바뀌어야-하는-테스트)
- [CI 관계](#ci-관계)
- [현재 Solana SBF conformance 및 sanitizer profile](#현재-solana-sbf-conformance-및-sanitizer-profile)
- [Android 클래스 목록 성능](#android-클래스-목록-성능)
- [Android 코드 참조 성능](#android-코드-참조-성능)
- [모바일 SDK 내보내기 증거](#모바일-sdk-내보내기-증거)
- [모바일 Swift String ABI 증거](#모바일-swift-string-abi-증거)
- [모듈식 MBA 단순화](#모듈식-mba-단순화)
- [ARM32 및 프레임 전달 테스트 행렬](#arm32-및-프레임-전달-테스트-행렬)
- [x64 네이티브 동기 예외](#x64-네이티브-동기-예외)
- [단계적으로 보관하는 RAM 효과](#단계적으로-보관하는-ram-효과)
- [전체 x87 상태](#전체-x87-상태)
- [ARM64 CPU 성능 측정](#arm64-cpu-성능-측정)
- [출시된 Android GKI 커널 계약](#출시된-android-gki-커널-계약)
- [제한된 디렉터리 일괄 속성](#제한된-디렉터리-일괄-속성)
- [범위가 제한된 Darwin 하드 링크](#범위가-제한된-darwin-하드-링크)
- [불투명 상태 검사](#불투명-상태-검사)
- [소스 및 네이티브 오브젝트 패치](#소스-및-네이티브-오브젝트-패치)
- [네이티브 Lift 검증](#네이티브-lift-검증)
- [Darwin dylib 가져오기 오프셋](#darwin-dylib-가져오기-오프셋)
- [Darwin 일반 파일 전체 잠금 검증](#darwin-일반-파일-전체-잠금-검증)
- [Darwin 일반 파일 동기화 검증](#darwin-일반-파일-동기화-검증)
- [Darwin 일반 파일 데이터 동기화 검증](#darwin-일반-파일-데이터-동기화-검증)
- [Darwin 새 일반 파일 완료 검증](#darwin-새-일반-파일-완료-검증)
- [Darwin 새 일반 파일 권고 잠금 검증](#darwin-새-일반-파일-권고-잠금-검증)
- [Darwin 새 일반 파일 속성 검증](#darwin-새-일반-파일-속성-검증)
- [Darwin 일반 파일 전체 동기화와 배리어 완료 검증](#darwin-일반-파일-전체-동기화와-배리어-완료-검증)
- [명시적 일반 파일 타임스탬프 변경](#명시적-일반-파일-타임스탬프-변경)
- [명시적 파일 시스템 관측](#명시적-파일-시스템-관측)
- [선언된 마운트 열거](#선언된-마운트-열거)
- [Swift 스칼라 명령 완성](#swift-스칼라-명령-완성)
- [명시적 일반 디렉터리 모드](#명시적-일반-디렉터리-모드)
- [명시적 일반 디렉터리 타임스탬프](#명시적-일반-디렉터리-타임스탬프)
- [명시적 일반 디렉터리 소유권](#명시적-일반-디렉터리-소유권)
- [심볼릭 소유권 회귀 검증](#심볼릭-소유권-회귀-검증)
- [새 디렉터리의 파일 시스템 스냅샷](#새-디렉터리의-파일-시스템-스냅샷)
- [심볼릭 vnode의 파일 시스템 스냅샷](#심볼릭-vnode의-파일-시스템-스냅샷)
- [통합 후 소스 패치 검증](#통합-후-소스-패치-검증)
- [기존 정렬 벡터 이동](#기존-정렬-벡터-이동)
- [유한 일반 RAM 읽기 회귀 테스트](#유한-일반-ram-읽기-회귀-테스트)
- [네이티브 스칼라 질의 회귀 테스트](#네이티브-스칼라-질의-회귀-테스트)
- [Windows, Linux, macOS 데스크톱 검증](#windows-linux-macos-데스크톱-검증)
- [대화형 패치의 책임](#대화형-패치의-책임)
- [선택한 함수 선언 검사](#선택한-함수-선언-검사)
- [스칼라 분기 검증](#스칼라-분기-검증)
- [반환 슬롯의 중립 원자 연산](#반환-슬롯의-중립-원자-연산)
- [표준 감독 모드 읽기 감사](#표준-감독-모드-읽기-감사)
- [OR/XOR 식의 상수 비트 포함](#orxor-식의-상수-비트-포함)
- [이동하는 커서가 참조하는 이미지 저장소](#이동하는-커서가-참조하는-이미지-저장소)

## 추가 설명

`PEFixedImageTest.MachineExitDiscoversBoundedCopyDestination` 는 내부 호출과 유한 복사의 포인터 및 카운트 정밀화를 검사합니다. 독립 예상값은 0회, 조기 종료, 버퍼 중첩, 높은 프레임 주소를 포함합니다. 반환 셀의 전체 또는 일부 손상을 거부하고 정확한 한도와 한 단위 부족한 연산 및 질의 한도를 검사합니다.
`InterpreterMachineRegionSourceTest.BoundedCopyDiscoversPointerAndCountContexts` 는 두 C 출력을 O0/O2와 ASan/UBSan으로 실행해 전체 상태와 메모리를 검사합니다. 일반 ABI 복원 인증은 제공하지 않습니다.

유한한 `REP MOVS/STOS` 기계 상태 소스 테스트는 사용자 및 커널 선택 모델, 네 가지 요소 너비, 양방향, 겹치는 메모리, 횟수 0에서의 잘못된 포인터를 검사합니다. `X86NativeStateAudit.RepTransfers*`는 워드 접두사의 두 순서, 정확한 인코딩과 피연산자, 전체 상태와 각 바이트를 확인합니다. 추가 접두사, 주소 재정의, 세그먼트, REPNE, 증명되지 않은 횟수는 거부하며 메모리 접근, 무결함 실행, 다른 상태 보존 또는 일반 ABI를 가정하지 않습니다.

`HighSwiftEmitter.StackScalarBindingsDoNotInventPhysicalStackWrites`는 소스 파이프라인에서 x64/ARM64 Mach-O의 정수, 부동소수점 및 혼합 스택 인자를 검사합니다. `IncomingHomeSource.StackInitializationRequiresAbsenceOfAllObservers`는 메모리 읽기, 호출, 스택 주소 유출, 불투명하거나 메모리를 사용하는 intrinsic에 필요한 진입 저장소를 유지합니다. 값만 사용하는 경로는 선언된 인자를 사용하여 물리 SP 쓰기를 추가하지 않으며 레지스터 부동소수점 상태 효과를 유지합니다. macOS 모바일 행렬은 복원된 Swift를 독립적으로 컴파일하고 실행합니다. 생성 성공만으로 실행 검증을 의미하지는 않습니다.

`NeverDLLVMCValueTests`는 별도의 Windows x64 ABI 함수에 대한 가변 호출을 O0/O2와 두 형식 보존 설정으로 컴파일하고 실행합니다. 네이티브 x64에서 va_arg 값을 확인하며 다른 아키텍처는 명시적으로 건너뜁니다.

[← 문서 인덱스](README.md)

## Cell SPU

주소 0의 진입점, 잘못된 세그먼트, 예약된 인코딩과 네 워드의 순서를 검사합니다. 호출 대상이 스택을 읽을 수 있을 때 저장한 값이 직접 전달되지 않는지, Fast가 지원하지 않는 입력을 명시하는지 확인합니다.

0을 포함한 로컬 저장소 변위가 장치에 남고 호스트 포인터가 아닌지 확인합니다(`SPUImage.LocalStoreOffsetsAreNotHostPointers`). 헤더 읽기에는 진입 스택 변위가 필요합니다(`SPUImage.HeaderReadNeedsTheEntryStackOffset`). Fast는 그것을 호스트 역참조로 출력해서는 안 됩니다(`FastSPU.AHeaderReadIsNotAHostDereference`). 진입 저장과 함께 있는 로컬 저장소 읽기는 물리 레지스터 저장 영역을 유지합니다(`FastSPU.LocalStoreReadKeepsThePhysicalRegisterSaveArea`). 사용할 수 없는 피연산자는 거부된 전달을 그대로 남겨야 합니다.

호출자가 소유한 슬롯과 백 체인이 모든 워드를 유지하는지 확인합니다(`SPUImage.CallerSlotsAndBackChainsKeepEveryWord`). 진입 레지스터 읽기에는 아키텍처 순서의 알려진 워드가 필요합니다(`SPUInstruction.EntryRegisterNeedsKnownWordsInArchitecturalOrder`).

피호출 함수는 조정된 스택을 보고 호출자는 자신의 스택을 복구합니다(`SPUImage.TheCalleeSeesTheAdjustedStackAndTheCallerRecoversItsOwn`). 전달된 링크 저장은 데이터로도 사용할 수 있습니다(`SPUImage.AForwardedLinkSaveCanStillBeUsedAsData`). 호출 문맥에는 장치 PC와 스택 워드 네 개가 필요합니다(`SPUInstructionShape.CallContextRequiresADevicePCAndFourStackWords`). Fast는 피호출 함수가 읽을 수 있는 프레임을 숨기면 안 됩니다(`FastSPU.DoesNotHideAFrameThatCanBeReadByTheCallee`). 메모리 접근이 없어도 링크 읽기는 관찰됩니다(`FastSPU.ALinkReadIsObservableEvenWithoutMemoryAccesses`). 보호된 호출은 명령 전체의 링크를 사용합니다(`FastSPU.AGuardedCallUsesTheLinkOfTheWholeInstruction`). 사적 링크와 백 체인은 자유 변수가 되면 안 됩니다(`FastSPU.PrivateLinkAndBackChainDoNotBecomeFreeVariables`).

이벤트를 검사해도 샘플링한 호출 대상은 유지됩니다(`SPUImage.TestingAnEventPreservesTheSampledCallTarget`). 데이터로 사용하는 로컬 링크는 로컬 저장소 변위로 남습니다(`SPUImage.ALocalLinkUsedAsDataIsAnOffset`). 이벤트 호출을 건너뛰면 들어온 결과 워드가 유지됩니다(`SPUImage.SkippingAnEventCallKeepsTheIncomingResultWord`). 들어온 워드와 준비된 워드는 프레임을 읽는 피호출 함수에 도달합니다(`SPUImage.IncomingAndPreparedWordsReachAFrameReadingCallee`). 유효한 인터럽트 모드 갱신은 샘플링한 호출 대상을 유지합니다(`SPUInstruction.InterruptModeChangeKeepsTheSampledCallTarget`).

관찰 가능한 보존 레지스터 저장은 장치 입력이며 호출 매개변수가 아닙니다(`SPUImage.PreservedWordsAreDeviceInputsAndNotCallParameters`). 간접 호출은 로컬 PC와 레지스터 워드를 장치에 전달합니다(`SPUImage.IndirectCallsPassLocalPCAndRegisterWordsToTheDevice`). 루프 백 에지는 들어온 콜백 인수를 만들어 내지 않습니다(`SPUImage.LoopBackEdgeDoesNotInventAnIncomingCallbackArgument`). 콜백 워드에는 인수 슬롯과 로컬 PC가 필요합니다(`SPUInstructionShape.CallbackWordsRequireArgumentSlotsAndALocalPC`).

조건 콜백은 앞선 스칼라 인수를 유지합니다(`SPUImage.ConditionalCallbackKeepsTheEarlierScalarArgument`). Fast는 콜백 워드를 저장하고 장치 로컬 간접 호출을 출력합니다(`FastSPU.IndirectCallbacksUseADevicePCAndPreparedArgumentWords`). 이벤트 콜백은 바뀌지 않은 우선 입력을 전달합니다(`FastSPU.EventCallbacksForwardTheUnchangedPreferredInput`). 루프 콜백은 첫 인수를 진입 파일에서 한 번만 읽습니다(`FastSPU.LoopCallbackReadsItsFirstArgumentFromTheEntryFileOnce`). 연속 콜백은 스칼라 반환값만 전달합니다(`FastSPU.ConsecutiveCallbacksForwardOnlyTheScalarReturn`). 콜백 복사는 관찰 가능한 진입 레인만 읽습니다(`FastSPU.CallbackCopyReadsOnlyObservableEntryLanes`).

반올림 모드, 예외 플래그와 메일박스의 비트 폭을 확인합니다. 조건 분기의 두 경로를 모두 테스트합니다. 분기 대상과 링크가 같은 레지스터를 사용해도 링크를 쓰기 전의 대상이 유지되어야 합니다. `iret`가 장치 상태를 통해 실행을 재개하는지 확인합니다.

```sh
cmake --build build-release --target NeverDELFIntegerTargetTests NeverDFastDecompileTests
ctest --test-dir build-release -R '^(SPUDecoder|SPUImage|SPUInstruction|SPUInstructionShape|FastSPU)\.' --output-on-failure
```

## Motorola 68000

`NeverDELFIntegerTargetTests`와 `NeverDMedStackAlignmentTests`를 실행합니다. 플랫 이미지 매핑을 바꿀 때는 `NeverDObjectInspectorTests`와 `NeverDSessionCAPITests`도 실행합니다. 이어서 `NeverDFastDecompileTests`의 `FastM68K.*`를 실행합니다. 같은 바이트를 `m68k`, `m68010`, `m68020`으로 디코드하고, 시스템 벡터, 68020 메모리 비트 필드, TAS, CAS, 압축 십진 연산을 확인합니다.

## 진입 스택 값의 소스 복원

`NeverDSourceEntryBindingTests`는 x64/ARM64, PE/ELF, HighC/LLVMC의 진입 스택 인수를 컴파일하고 실행합니다. 전체 모듈, 호출자만 선택, 명시적 부동소수점 비트 전달, 캐시 재사용과 초기화를 검증합니다. 부분 쓰기, 정렬되지 않은 인수, 프레임 주소 유출 및 정의되지 않은 입력을 거부하는 대조군과 독립 피호출 함수 정의를 통한 고정 선언 검증을 포함합니다. 호스트 실행은 네이티브 Windows ARM64 드라이버 검증이 아닙니다. RBP와 x29/x30 프레임 복원도 검증합니다. 저장 바이트 덮어쓰기, SP만 복원하고 RBP를 변경한 경우, 반환 주소를 매개변수로 사용하는 경우를 거부하며 ELF와 Windows의 보존 레지스터 차이도 확인합니다.

추가 행렬은 부호 있는 값과 없는 값의 1/2/4바이트 읽기를 두 C 경로, 전체 출력과 호출자만 선택한 출력에서 O0/O2 및 UBSan으로 실행합니다. 호출자는 읽는 바이트만 쓰며 선언 폭을 넘는 읽기는 거부합니다.

혼합 폭 행렬은 같은 슬롯의 접두부 읽기와 전체 읽기를 O0/O2 및 UBSan으로 실행합니다. 네이티브 프레임 대조군은 두 순서를 검사하고 좁은 읽기만 있거나 전체 읽기가 다른 슬롯에 속한 증거를 거부합니다.

알려진 레지스터 호출은 x64/ARM64 PE/ELF의 두 C 경로에서 전체 모듈과 호출자 선택으로 실행합니다. 원래 LowIR 간접 호출은 유지합니다. 부분 쓰기, 불투명 효과, 임시 값 재사용, 메모리 슬롯, 작업 한도 초과를 거부하는 검사도 포함합니다.

`PEFunctionAddresses.*`는 스택 프레임 없는 x64 PE 리프, 소유 관계와 명령 경계, 거부되는 접두사와 좁은 피연산자, 종료 증명, 취소 및 1/2/4/16 작업자의 결과 일치를 검사합니다. 시그니처 테스트는 16개 조건부 rel32 형식의 양방향 변위, 명시적 진입점 범위와 원본 재배치 제약을 확인합니다. Python 테스트는 각 단일 위치 조건이 모든 원본 충돌 선언을 구별하며 대체 이름과 함께 필요한 위치를 보존하고 기존 선언을 중복하지 않는지 검사합니다.

`DriverKernelSEH.V2*`, `COFFExceptionParser.*V2*`, `DriverSEHV2Execution.*`는 정규화된 V2 테이블, 부분 복원, 잘못된 메타데이터, 원본 링크된 드라이버 예외를 다룹니다. `NeverDNativeDriverTests`, `NeverDDriverEmulationTests`, `NeverDWindowsProcessTests`, `NeverDCOFFExceptionV2Tests`를 실행하며, 사용할 수 없는 호스트 백엔드는 계속 명시적으로 건너뜁니다.

`DriverMSRExecution.*`와 `DriverMSRDeclaration.*`는 가용 백엔드에서 명시적 MSR 값, 전체 너비 분할, 상태 보존, 반복 읽기, 정확한 명령 예산, 누락·잘못된 선언과 메모리 권한 부재를 검사합니다. `KernelMSRRead.*`는 미사용 선언의 의존성을 유지합니다. 원시 드라이버, 드라이버 에뮬레이션 및 커널 스냅샷 테스트를 실행합니다. 사용할 수 없는 WHP/HVF는 검증 통과가 아닌 건너뛰기입니다.

NeverD 테스트는 표현 모양이 예상과 같은지, 바이너리 fixture의 전체 pipeline 경로가
동작하는지, 생성 코드가 동작을 보존하는지라는 세 가지 질문에 답합니다. 변경의 질문에
답하는 가장 작은 스위트를 고른 뒤 위험이 큰 풀 리퀘스트에서는 더 넓은 집계를 실행하세요.

`PipelineOutcome.ResolvedCalls*`는 레지스터 그룹, call/invoke 식별, 스택 바이트 결합·분할, 좁은 값의 자기 슬롯 배치, 누락 바이트 거부를 검사합니다. `MedCallABI.AnIndirectCallRecordsTheSlotOfEachNarrowStackValue`는 기록된 오프셋을 검사합니다. `MedCallABI.CallbackTableAddressDoesNotReplaceTheActualFirstArgument`는 x64, ARM32, AArch64의 ELF, PE, Mach-O를 다룹니다. `LowInstructionBoundary.AArch64ImportedCopyNeedsExactLengthSourceOwnerAndAllPaths`는 세 형식에서 변경된 길이, 쓰기 가능·범위 초과 데이터, 같은 이름의 로컬 함수, 잘못된 원본 레지스터, 대체 진입점 및 재배치 가능 이미지를 거부합니다. 호스트 C 차등 테스트는 참조 C를 별도 번역 단위에서 O0로, 생성 C를 O2로 컴파일하여 호스트 최적화기의 순환식 오컴파일이 기준값을 오염시키지 않도록 합니다. AArch64 FMA 검사는 x86 호스트에서만 `-mfma`를 요청합니다.

## 레거시 GS 복원 테스트

`NeverDX86LegacyGSRecoveryTests`는 교환/이중 교환의 보편적 후조건, 전체 폭 세그먼트 메모리 주소, 별칭, FS/메모리/플래그 유지, MXCSR 공존, 잘못된 상태와 임시 슬롯, 원자적 거부, 효과 유지와 예산 경계를 검사합니다. `PEFixedImageTest.RawLegacyGS*`는 네이티브 인코딩 허용과 증거 결합을 검사합니다. 기계 상태 및 네이티브/LLVM 정제 테스트는 미사용 선언을 포함하여 지원하지 않는 소스 계약을 거부합니다. `LegacyGSExecutionPolicy.RemainsUnmodeled`은 구체 실행 거부를 유지합니다. 이는 기호 및 정책 테스트이며 네이티브 특권 명령 실행이 아닙니다.

## MXCSR 복원 검사

`InterpreterSpecialization.MXCSR*`는 임의 초기 상태, 정확한 메모리 값, 예약 비트, DAZ, 별칭, 잘못된 형식, 노드 투영과 예산 경계를 검사합니다. `PEFixedImageTest.RawMXCSR*`는 legacy/VEX 바이트와 마스크가 결합된 기록을 검사합니다. 기계 상태와 네이티브/LLVM 정제 테스트는 사용하지 않은 기능도 인터페이스를 확장할 수 없음을 확인합니다.

`InterpreterSpecialization.ProducerHintProvesFiniteFrameWordAtJoin`는 두 진입 영역의 합집합과 분리가 증명된 쓰기 이후 저장된 프레임 포인터의 보존을 검사합니다. 부분 힌트, 부족한 한도, 무한 입력은 부분 그래프를 공개하지 않습니다.

## 세그먼트 쓰기 복원 검사

`InterpreterSpecialization.SegmentedWrite*`는 독립 바이트 메모리 결과, 모든 스칼라 폭, 베이스 덧셈 순환, 프레임 별칭, 덮어쓴 포인터 출처, 노드 간 무효화 및 정확하거나 부족한 예산을 검사합니다. `SegmentedWritesAndReadsShareLinearMemory`는 같거나 다른 베이스를 다룹니다. `PEFixedImageTest.RawSegmented*`는 네이티브 바이트, 반환 슬롯 별칭 거부 및 기능 변경 증빙을 검사합니다. 기존 호환성 값은 유지됩니다. 특수화, PE 고정 이미지, 머신 상태, 네이티브/LLVM 정제 테스트를 빌드하세요. 소스 및 증명 거부 검사는 사용하지 않는 쓰기 기능도 포함합니다.

## 구체적 진입 메모리 시드

`NeverDSymbolicTests`, `NeverDConcolicTests`, `NeverDConcolicIntegrationTests`를 실행합니다. `LowIRConcolicMemory.*`와 기호 계층 테스트는 두 바이트 순서, 별칭 저장, 독립 뱅크, 누락/잘못된 범위, 초기화와 늦은 시드, 예산 경계, epoch, 모델 폭, 메모리 후보 재실행과 중복 제거를 검증합니다. 기존 네이티브 형식/아키텍처 행렬도 회귀 검사합니다.

## 테스트 빌드 구성

`BUILD_TESTING`을 활성화하지 않으면 테스트가 비활성화됩니다. 전체 스위트에는 보통
Release를 사용합니다. Debug는 assertion과 단계 실행을 보존하지만 의도적으로
최적화하지 않으므로 디코드 벤치마크를 대표하지 않습니다.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
cmake --build build-release --parallel 4
```

전체 fixture 세트에는 교차 대상 컴파일용 `clang`과 `PATH`에 있는 LLVM
linker(`ld.lld`, `lld-link`)가 필요합니다. CMake는 많은 재배치 가능 fixture를
항상 만들고 해당 linker가 있으면 링크된 ELF/PE fixture도 만듭니다. host가 fixture를
컴파일하거나 링크할 수 없어 건너뛴 테스트는 실행되지 않은 coverage이지 해당 대상의
통과가 아닙니다.

복제, 빌드 프로필, macOS 사전 빌드 LLVM은
[CONTRIBUTING.md](CONTRIBUTING.md)를 참고하세요.

## 인터프리터 복원 검사

```sh
cmake --build build-release --target NeverDInterpreterSpecializationTests \
  NeverDDevirtualizationSourceTests --parallel 4
ctest --test-dir build-release -L '^NeverD(InterpreterSpecialization|DevirtualizationSource)Tests$' \
  --output-on-failure
```

```sh
cmake --build build-release --target NeverDLowIRUndefinedIndependenceTests \
  NeverDOriginalBinaryUndefinedIndependenceTests \
  NeverDX86UndefinedEffectsTests NeverDX86CarryArithmeticFlagTests \
  NeverDX86LogicIdentityTests NeverDX86NoIndexAddressTests --parallel 4
build-release/bin/NeverDLowIRUndefinedIndependenceTests
build-release/bin/NeverDOriginalBinaryUndefinedIndependenceTests \
  --gtest_filter='OriginalBinaryUndefinedIndependence.*'
build-release/bin/NeverDX86UndefinedEffectsTests
build-release/bin/NeverDX86CarryArithmeticFlagTests
build-release/bin/NeverDX86LogicIdentityTests
build-release/bin/NeverDX86NoIndexAddressTests
```

복구 API 테스트는 v1/v2/v3 기본값, 명시적 예산, 잘린 구조체, 모든 reserved 필드 및 미래 꼬리 호환성을 검사합니다. CLI 테스트는 두 ABI와 두 백엔드에서 필드／질의 예산 소진 및 복구 성공을 확인하고 잘못된 십진 한도와 `--devirtualize` 누락을 거부합니다. 예산 소진 시 소스나 부분 잔여 그래프를 게시하면 안 됩니다.

v4 테스트는 접두 구조의 크기와 패딩, 잘린 구조와 알 수 없는 플래그의 거부, 이전 API/미래 확장 호환성과 보고서 없이도 C에 남는 부호 있는 범위를 검사합니다. 독립 CLI 예제는 상관관계 보존에 연결을, 부호 없는 스택 비교 증명에 범위를 요구하며 두 C 백엔드를 O0/O2 및 미정의 동작 트랩으로 실행합니다. 탐색 비활성화는 탐색 의존 예제의 결과를 바꿔야 합니다. 파싱은 0 연결, 정수 극값, 오버플로, 잘못된 범위와 전제 누락을 검사하고 Python은 레이아웃, 플래그, 시그니처 및 소유권이 있는 실패 보고서를 검사합니다.

`NeverDByteMemoryForwardingTests`는 겹치는 마지막 쓰기, 양쪽 바이트 순서, i128까지의 바이트 배수 폭, 정의된 값, 상관관계를 보존하는 undef/poison 스냅샷과 부분 덮어쓰기를 검증합니다. 알 수 없는 별칭, 주소 공간 변환, 호출, 순서 접근, 수명 변경, 누락 바이트, 동적 또는 잘못된 오프셋, 분기와 루프에서는 로드를 보존합니다. 입력이 많은 PHI, 0·정확·소진 예산, 기본 스냅샷 거부도 검사합니다. 원래 LLVM과 변환된 LLVM을 O0/O2에서 독립 산술 기준과 비교하며 기존 MBA, LLVMC, 인터프리터 소스 테스트로 호환성을 검증합니다.

추가 회귀는 두 메모리 방식과 양쪽 바이트 순서에서 순수 비트 연산 intrinsic을 유지하고 일반 호출, operand bundle, convergent, 수명 변경, 메모리 효과와 트랩의 경계를 확인합니다. 원본과 변환 코드를 O0/O2 및 미정의 동작 트랩으로 실행하여 반환값의 수치 주소와 버퍼의 모든 바이트를 독립 기준과 비교합니다.

바이트 생존성 회귀는 겹치지 않는 읽기, 일부가 관찰된 쓰기와 여러 후속 쓰기의 결합을 검사합니다. 조건부 주소는 AND/OR/XOR, 32/64비트, 두 바이트 순서, 잘못된 루트, 불완전한 마스크, 우회 합류와 모든 주소 예산 경계를 검사합니다. O0/O2 독립 oracle은 두 분기 결과, 16가지 주소 나머지와 출력 버퍼의 모든 바이트를 확인합니다.

주소 관계 회귀 검사는 정수·포인터 PHI/select, 두 바이트 순서와 포인터 폭, 일정하거나 변하는 역방향 간선, 미정의/freeze 간선, 진입 기준 없는 순환, 인접한 주소·출력 예산, 주소만 변경된 경우의 분석 무효화를 포함합니다. O0/O2 루프는 반복별 독립 기준과 반환값 및 버퍼 전체를 비교하며 상수로 취급하면 안 되는 이동 주소도 검증합니다.

수치 주소 테스트는 단일 쓰기의 전체·부분 전달, 스냅샷 없는 undef/poison, 양쪽 바이트 순서, 32/64비트 표현, 모듈러 음수 오프셋, 부분 겹침, 다른 루트 및 alloca의 별칭, 예외 호출, 루프, 인접 예산 경계와 쓰기만 삭제할 때의 분석 무효화를 검사합니다. O0/O2에서 원본·변환 IR의 반환값과 별칭 버퍼의 모든 바이트를 독립 기준과 비교합니다.

`NeverDMedMutableSourceTests`와 `NeverDLLVMCValueTests`는 독립적으로 작성한 루프, 블록 재배열, 진입 역방향 간선, 런타임 스택 연산, 앞선 읽기, 분기 합류, 부분 별칭, 불리언 참값 및 0을 포함한 비트 개수를 O0/O2로 실행합니다. 부정 사례는 잘못된 입력, 잘린 대상, 모호한 전달 위치와 예산 소진을 출력 전에 거부합니다. SSA 한도를 넘는 CLI 사례는 HighC와 LLVMC를 모두 실행합니다. 변수가 적은 대형 그래프로 이전 블록 한도 이상의 실행을 확인하고 저장소 예산의 경계와 초과를 별도로 검증합니다. 반복 갱신과 여러 블록에 걸친 저장 표현식 체인도 생성된 C의 크기와 실행 결과를 검증합니다.

추가 회귀 검사는 LLVM 승격 전의 비공개 읽기·쓰기 수와 C 출력 크기를 제한합니다. 긴 혼합 연산 체인, 재정렬된 SSA 블록, 겹치는 대상 메모리 쓰기와 0 반환값을 O0/O2로 실행하고 핵심 사례는 실제 LLVM 최적화 파이프라인도 거칩니다. 모듈 생성 거부 후 이미터 재사용도 검사합니다.

복합 조건 회귀 테스트는 O0/O2에서 0이 아닌 상수와의 동등 비교, 부호 없는 비교, 양쪽 피연산자 순서의 부호 있는 비교, 확장된 불리언 입력과 모든 부정 조합의 논리곱·논리합을 실행합니다. C 출력은 전체 진리표를 보존하고 없는 0 비교 피연산자를 역참조하지 않아야 합니다. 정수 주소 저장은 정렬 및 비정렬 32/64/128비트 값을 검사합니다. 바이트 저장 배열은 명시적 정렬과 시작·부분 접근을 정확히 보존하며 배열에 대한 스칼라 대입이나 호환되지 않는 타입의 별칭 접근을 생성하지 않습니다.

`NeverDLowIRRefinementTests`는 실제 복원 그래프, 구조가 다른 유한 루프, 0회 반복, 동적 생성자, 조건부 선택, 겹치는 입력 뷰, 복사 및 스필 상관관계, 양쪽 불변 읽기 증거, 시스템 플래그와 반환 슬롯 보존을 검사합니다. 잘못된 후보, 추가 쓰기, 불완전하거나 무한한 경로, 오래된 증거, 임시 영역 충돌과 공유 예산 소진은 인증서를 거부해야 합니다. 기존 독립성 테스트도 관찰 가능한 임의 값을 계속 거부합니다.

`NeverDLowIRRefinementTests`의 `CompleteModel`, `CompletedTargetFacts`, `ConditionalImplication`, `PartitionedCoverage`는 작은 입력 영역의 독립적 전수 검증과 잘못된 입력, 오래된 캐시, 불완전한 열거, 정확한 한도 및 부족한 한도 검사를 사용합니다. 실제 LowIR 및 바이너리 정제 테스트는 고정 게이트 한도에서 조건부 곱과 원본/복원 그래프의 모든 종료 분기를 확인하며, 변경된 최종 관측값, 무관한 영역 및 누락된 대상을 거부합니다. `FiniteValues`는 인코딩 실패를 검색, 값 개수 및 전역 예산에 따른 거부와 구분합니다.

같은 대상의 `LowIRLoopRefinement.*`와 `BinaryLowIRLoopRefinement.*`는 임의 64비트 반복 횟수, 중첩 사전식 순위, 실제 네이티브 잔여 코드, 진입 접두 템플릿, 겹치는 뷰와 상관된 스필을 검사합니다. 부정 사례는 잘못된 본문, 진입 영역 축소, 감소하지 않는 순위, 부호 없는 순환, 이전 쓰기 누락, 절단점 누락, 잘못된 템플릿과 공유 예산 소진을 거부합니다. 유한한 형제 경로의 성공은 불완전한 귀납 증명을 승인하지 않습니다.

`LowIRLoopInference.*`와 `BinaryLowIRLoopInference.*`는 독립적으로 작성한 카운터, 스택 저장, 조기 반환, 네이티브 호출 및 패킹된 플래그를 사용합니다. 좁은 비트 폭의 산술 확장과 표현식이 달라도 의미가 같은 플래그를 검사합니다. 잘못된 그래프, 누락되거나 위조된 원본, 종료하지 않거나 래핑하는 루프, 추론 또는 증명 예산 소진에서는 인증서를 생성하면 안 됩니다.

0 접두부 회귀는 연결 그룹, 특수 비트 폭과 모든 바이트 쌍을 검사하고 알 수 없는 비트와 0이 아닌 비트를 보존합니다. 독립적으로 작성한 프레임 루프는 양쪽 바이트 순서의 하위 값/상위 0 분리 저장, 좁은 폭, 잘못된 산술과 패딩, 정확한 예산과 부족한 추론 예산, 별도의 전체 증명 질의 예산을 검사합니다.

공유 헤더와 공유 래치 회귀 검사는 0 확장된 32비트 및 전체 64비트 카운터, 비단위 증감 스칼라 순위, 잘못된 결과, 진행하지 않거나 래핑되는 경로, 스칼라 및 튜플 탐색 사이에 누적되는 정확한 예산과 예산 소진을 다룹니다. `LowIRLoopInference.SharedHeaderAndLatchNeedLexicographicRanks`. 추가 증가·초기화 회귀 검사는 반복마다 카운터 비트 하나씩 펼치지 않고 수렴하도록 요구하며, 진행 누락과 부호 없는 래핑을 거부합니다. 스케줄링 회귀는 비단위 증감 누산기, 유효한 비단위 스칼라 순위 옆에서 래핑될 수 있는 단위 카운터, 성공 튜플이 초기 구간 뒤에 나오는 세 카운터를 다룹니다. 정확히 충분한 순위 예산과 한 번 부족한 예산으로 후보 중복 없는 결정적 탐색 재개를 확인합니다.

같은 대상의 `LowIRLoopPlanPairing.*`는 레지스터 이름 변경, 서로 다른 산술 본문, 각 측의 접두 스냅샷, 술어 보존, 공유 프레임 입력, 중첩 절단점 포괄 및 독립적인 증명 예산을 검사합니다. 관계 누락, 잘못된 쓰기, 잘못된 임시 값 바인딩, 불완전한 대응 또는 메타데이터 한도 초과 시 인증서를 생성해서는 안 됩니다.

`LowIRLoopAlignment.*`는 독립적으로 작성한 일반 및 회전형 프레임 카운터 루프를 검사합니다. 두 기본 자기 관계 계획은 각각 증명되지만 첫 짝짓기는 실패하고 다른 후보 절단점에서 관계가 증명됩니다. 여러 절단점의 순열, 잘못된 결과와 프레임 쓰기, 누락되거나 오래된 원본 기록, 명시적 미정의 값 witness, 감소하지 않거나 래핑되는 카운터, 잘못된 그래프, 실패 시도의 누적 쿼리, 정확히 충분한 총예산과 탐색 한도 소진을 회귀 검사합니다. 거부 결과에는 인증서가 없어야 합니다. 추가 사례는 분리된 초기화·진행 단계, 종료 조건을 옮겨 후보군 간 짝짓기가 필요한 동등한 루프, 재추론 없는 캐시, 메타데이터 합계 초과를 검증합니다. 뒤따르는 독립 루프는 명시적인 16384회 질의 한도로 전체 순환 포괄을 확인합니다. 비거나 중복된 후보군은 기호 질의를 쓰지 않고 절단점 부족은 거부합니다. 정확히 충분하거나 한 번 부족한 전체 예산, 잘못된 결과, 진행 누락, 원본 증거와 미정의 값 witness도 검사합니다. 필터 회귀는 결과를 유지하는 산술 다이아몬드, 로컬 합류와 경계에서만의 합류, 도달 가능한 합류점을 우회해 종료하거나 순환 경계로 돌아가는 경로를 검사합니다. 원본 필터 후보군이 중복이어도 후보 필터를 시도하는지, 먼저 성공한 필터 계획을 뒤늦은 전체 분기 시도가 재사용하는지, 정확히 충분한 값·한 단위 부족·0의 `MaxCutSelectionWork`, 실패한 `CutSelectionWork` 누적, 전역 그래프 작업 소진 후 기호 추론 중단을 검증합니다. 두 분기 후보군 모두 완전한 순환 포괄을 검사하며 다이아몬드 관계에는 명시적인 추론·증명 질의 한도를 사용합니다.

`LowIRLoopAlignment.DirectRanks*`는 레지스터/프레임 저장 위치 변경, 호환되는 프레임 합집합, 양 끝점의 충돌, 상수·식 순위 및 실제 8바이트/4바이트 프레임 입력의 보수적 거부를 검사해야 합니다. 계수 oracle은 공개 자기 관계 계획에서 선택 경로의 스캔·비교·메타데이터 비용을 독립적으로 도출한 뒤 정확한 한도와 한 단위 부족한 한도를 검사해야 하며, 성공한 탐색의 합계를 기대값으로 복사해서는 안 됩니다. 중복 제안은 시도와 작업을 소비하지만 검사기 질의를 추가하지 않아야 하고, 선택 한도 소진 후에도 후속 일반 짝짓기가 증명할 수 있어야 합니다. 잘못된 결과, 프레임·보존 상태 변경, 진행 누락 및 오래된 원본 증거는 완전한 관측과 선택 witness를 유지한 채 거부해야 합니다. `InterpreterLLVMRefinement.PreservationRestoresEntryAcrossLoopCutpoints`는 절단점 주소나 순위 바인딩을 수동 지정하지 않고 공개 탐색으로 소스 관계 계획을 얻은 뒤 새 모델을 준비하여 합성 검사기에서 native와 LLVM 양쪽 전제를 다시 검사해야 합니다. 이는 테스트 실행의 통과나 일반 ABI 인증을 선언하지 않습니다.

`LowIRLoopAlignment.PlanCutCap*`는 0·부족·정확한 계획 한도, 과대 후보군의 기호 질의 0회, 완전한 순환 커버리지, 잘못된 그래프, 양방향의 후속 필터 후보 증명을 검사합니다. 독립 추론의 호환성도 유지합니다. `LLVMModel.RejectedBodyTemplateDoesNotHideAValidGuardedHeader`는 단일 절단점 정렬 한도에서도 여러 추론 시도가 허용되는지 검사합니다. 잘못된 결과에는 계속 인증서를 발급하지 않아야 합니다.

부분 카운터 회귀는 프레임과 레지스터, 증가·감소, 하위·중간·상위 위치, 특수 너비, 두 바이트 순서와 3바이트 프레임 워드를 다룹니다. 늦게 발견되는 레인, 보존 비트 변조, 진행 없음과 보호 없는 래핑, 잘못된 추가 진입, 정확하거나 부족한 추론 예산, 기존 단일 절단점 탐색을 검사합니다.

선행 단계 회귀는 같은 카운트다운 워드를 재사용하는 두 개와 세 개의 순차 루프, 기존 중첩 루프 단계와의 결합, 정확히 충분하거나 한 번 부족한 순위·질의 예산, 진행하지 않는 루프와 이전 단계로 되돌아가는 초기화를 검사합니다. 같은 너비의 잘못된 단계 상수, 잘못된 결과와 프레임 쓰기는 완전한 검사기가 인증서 없이 거부해야 하며 원본 증거 누락은 계속 미지원입니다.

`NeverDLowIRRefinementTests`의 `InterpreterMachineStateModel.*`는 독립적인 LowIR 예제로 원시 진입 플래그, 상태와 게스트 RAX의 구분, 17개 상태 워드 전체, 부분 레지스터, 플래그 패킹, 동적 거부 상태의 유지, 게스트 프레임 쓰기, 양쪽 분기와 순환 추론 후의 새 증명을 검사합니다. 잘못된 출력, 누락된 상태, 메모리 변경, 오래된 명령 기록, 잘못된 입력, 생성 예산 소진은 실패해야 합니다. 기존 머신 소스 테스트는 두 C 경로를 O0/O2에서 실행하며 모델 테스트만으로 컴파일된 C를 인증하지 않습니다.

`NeverDLLVMInterpreterModelTests`는 독립 LLVM을 전체 상태 LowIR 기준과 비교하여 비트 폭, 병렬 PHI, switch, 게스트 메모리, 별도 상태, poison 조건, 내장 함수 범위, 거부 계약과 네 가지 구성 예산을 검사합니다. 임의 워드 카운트다운의 완전한 증명을 검사하고 변조된 상태를 거부합니다. 독립 C의 O1/O2 컴파일 결과도 같은 관찰 계약을 만족해야 합니다. 지원 모델을 검증하는 테스트이며 자동 불변식 발견과 컴파일러 정확성은 별도 의무입니다. 가변 시프트 사례는 네 가지 비트 폭, 마스크나 분기로 제한한 시프트 양, 경계값과 범위 초과 값, 오버플로 금지 및 정확성 플래그, 엄격한 poison 거부, O1/O2로 컴파일한 C를 검증합니다.

`LLVMGuestAlignment.*`는 로드와 스토어를 독립적인 바이트 메모리 기준과 비교하여 정렬 및 비정렬 도메인, 자유로운 주소 상위 비트, 파싱된 기본 정렬, 부분 폭, 미사용 또는 덮어쓴 접근, 도달 불가능한 분기와 정확한/한 단위 부족 구성 예산을 검사합니다. `InterpreterLLVMRefinement.GuestAlignmentRequiresBothFreshPremises`는 두 관계를 새로 검사하여 네이티브 스택 저장, 일치하는 진입 합동 조건과 변경된 소스 효과를 검증합니다.

`LLVMByteSwap*`, `LLVMScalarByteSwap.*`, `InterpreterLLVMRefinement.ByteSwapRequiresBothFreshPremises`는 독립적인 바이트 복사 및 시프트/마스크 기준으로 상위 바이트 보존, 블록 간 값, poison, 호출 계약과 독립 계산한 정확/한 단위 부족 예산을 확인합니다. Clang O1/O2 예제는 실제 교환 intrinsic을 요구합니다. 작은 네이티브 교환/BSWAP 예제는 양쪽을 새로 증명하고 잘못된 값이나 상위 워드 초기화 누락을 거부합니다.

`NeverDLLVMScalarEquivalenceTests`는 전체 루프 입력 영역, 0회 반복, PHI 동시 교환, switch, 상위 입력 비트, 마지막 분할의 반례, poison을 만드는 추가 갱신, 반환 범위, 미지원 계약 및 정확한·한 단위 부족·0 예산을 검사합니다. 독립적인 두 배 폭·오버플로 기준 구현이 지원하는 각 폭의 funnel 끝점과 제약된 곱셈을 검사하며 독립 중첩 루프 C의 O1/O2 출력이 컴파일러 입력 형태를 확인합니다. 상태 모델 테스트도 끝점을 검사합니다. `SymExpr.ConstantWindowSharesActualWorkWithoutRelaxingQueryCeilings`는 누적 계산과 기존 개별 한도를 검사합니다.

`LLVMScalarDecision.*`는 깊은 exact 시프트·확장 조건, 상수 분기, 두 루프 역방향 간선, 보존된 상위 데이터 비트, 마지막 미정의 연산, 비종료, 검사한 함수의 수정, 정확한 예산·한 단위 부족·지역 한도를 검사합니다. `LLVMScalarDecisionCompiled.DeepOneAndTwoBackedgeOracles`는 독립적으로 작성한 역방향 간선 하나와 두 개의 점화식을 부호 없는 C 오라클과 O0/O2에서 총 32,768회 비교합니다. 이는 스칼라 모델 검사이며 네이티브 ABI나 전체 바이너리 복원 범위를 뜻하지 않습니다.

`LLVMScalarDemand.*`는 고정 작업 예산으로 서로 다른 비선형 루프 본문을 증명하고 16개 제어 분할과 자유로운 상위 입력 비트를 유지합니다. 마지막 분할의 출력·정의성 오류, 정확하거나 부족한 작업 예산과 노드 한도를 검사합니다. `LLVMScalarDemandCompiled.*`는 O0/O2에서 독립 부호 없는 산술 오라클과 262,144회 호출을 비교합니다. 원본 연산이나 입력 영역을 줄이지 않고 질의 일정을 검증합니다.

`SymKnownBitsTests`는 모든 바이트 입력 쌍과 임의 정밀도 경계값으로 확장 항등 관계, 래핑 없는 합, 다른 입력 출처, 전역적으로 정의된 시프트 의미를 확인합니다. 정확한/한 단위 부족 예산, 캐시 적중 비용, 저장 한도, 별도 컨텍스트, 깊이, 피연산자 수, 지원하지 않는 폭도 검사합니다. `SymExprExtensionTests`는 상수 상위 비트와 전체 시프트 횟수를 확인합니다. 스칼라 동등성 회귀는 데이터의 기호 상태를 유지하며 범위 제약을 증명하고, 마지막 분할 차이와 실행된 poison을 거부하며, 전체 증명의 예산 경계를 검사합니다. `SymMBAExtensionTests`는 샘플 검증을 끄고 유도 근거를 요구하며, 모든 바이트 입력 쌍으로 부호, 좁은 캐리, 비트 반전 및 작업 예산 소진 경계를 확인합니다.

`NeverDLLVMScalarLoopRecoveryTests`는 접두 계산과 이전 블록 상태 복원, 0회 반복 분기, 자체 역방향 간선의 머리 조건, 아핀 상태, 래핑 시 동등 비교, 추가 갱신의 poison, 상위 데이터 비트 차이와 미지원 입력 계약을 검사합니다. 정확한 누적 예산과 한 단위 부족한 예산으로 원자적 거부를 확인합니다. 독립 산술 오라클은 모든 바이트 제어 입력에 대해 원본과 복원 LLVM을 O0/O2에서 실행합니다. 네이티브 ABI 복원이나 기본 C 출력의 증거는 아닙니다.

루프 술어 회귀는 8/16/32/64비트 PHI, 비교 순서와 분기 극성, 부호 유무 확장, 다른 외부 초기값, 충돌하는 진입 관측, 다중 역방향 간선, 기호 데이터 반례, 절단 거부, 원본 poison·비종료, 구성·증명·후보·변환 한도의 원자적 거부를 검사합니다. 독립 부호 없는 오라클이 미정의 동작 트랩을 켠 O0/O2에서 원본과 복구된 LLVM을 458,752회 비교합니다. 원본 함수와 부모 모듈은 유지됩니다.

종료 경계 회귀는 8/16/32/64비트 모듈러 가드, 감소 간격, 양 극성, 0회 실행, 공유 출구, 0 데이터에서만 일치하는 잘못된 경계, 도달 불가 경계, 초과 슬라이스, poison, 같은 폭 말단 부재와 원자적 예산 거부를 검사합니다. 유효 초기값 앞의 미사용 인수 40개가 후보를 밀어내지 않아야 합니다. 독립 부호 없는 오라클이 미정의 동작 트랩을 켠 O0/O2에서 원본과 복구된 LLVM을 458,752회 실행합니다.

같은 대상은 `recoverLLVMScalarSource`도 검사합니다. 탐색 전 준비, 루프 변경 없는 정리, 사용하지 않는 전체 비트 폭 상태, 죽은 코드의 오버플로·exact 시프트·나눗셈·assume 의무, 지원하지 않는 부작용, 정확한 누적 예산과 한 단위 부족한 예산, 제한된 후속 처리를 다룹니다. 독립 산술 오라클이 모든 바이트 제어값과 결정적 전체 비트 폭 상태에 대해 원본 및 준비된 LLVM을 O0/O2로 실행합니다. 성공과 거부 모두 원본 함수와 상위 모듈을 보존해야 합니다.

준비 가드 테스트는 주석이 있는 모듈러 항등식, 서로 다른 선행 블록의 동등 표현식, 다른 분기 값 유지, 원본 오버플로·exact 시프트·절단·확장 거부와 정확하거나 부족한 누적 예산을 검사합니다. 독립 부호 없는 오라클이 미정의 동작 트랩을 켠 O0/O2에서 원본과 준비된 본문을 131,072회 비교합니다. 독립 술어의 거부 규칙은 기존 의미론 패스 테스트로도 확인합니다.

마스크 회귀는 교환된 피연산자, 0 필드, 입력 상위 비트 보존, 전체 데이터 증명 실패 후 대안, 모든 역방향 간선, 래핑/오버플로 거부, 32개를 넘는 배치와 정확한/하나 부족한 예산의 원자적 거부를 다룹니다. 독립 LLVM 및 생성 C 산술 오라클을 O0/O2로 실행하여 비트 폭 복원과의 조합을 검사합니다. 자기 동등성 회귀는 전체 제어 영역, poison/undef 및 미지원 계약 거부, 비종료, 지역 상한과 정확한 작업량 계산을 유지하며 같은 함수를 수정하면 이전 결과를 재사용하지 않습니다. 이 검사는 스칼라 LLVM 범위이며 네이티브 ABI 인증은 아닙니다.

공유 마스크 포함 관계 테스트는 모든 바이트 입력 쌍, 비연속 마스크, 최대 128비트 폭, 미지/상위 비트 보존과 항 수·폭 상한 밖의 노드 증가 제한을 검사합니다. 역방향 간선 두 개를 가진 기호 루프의 마스크 XOR 점화식은 독립 폐쇄형 식과 증명되어야 합니다. 제어 의존성 테스트는 정규화된 시프트 양의 저장 폭을 계산하면서 정확한/하나 부족한 예산 및 넓은 값의 보수적 처리를 유지합니다.

폭 회귀는 0이 아닌 리터럴, 유지된 시그니처, 더 넓은 입력과 intrinsic, 관찰 가능한 상위 비트, 부호 있는 순서, 새 오버플로 및 정확/부족 예산을 검사합니다. 같은 스칼라 후보를 x86-64, AArch64, 빅 엔디언 AArch64, ARM32 target triple에서 검사하며 LLVM 수준 범위이지 네이티브 ABI 인증이 아닙니다. 독립 산술 오라클은 원본/복원 LLVM과 생성 C를 O0/O2에서 실행하며 C 미정의 동작 트랩을 사용합니다.

시드 회귀는 모든 외부 진입의 일치, 여러 역방향 간선, 숨은 상위 데이터, poison, 동시 교환, 배치 분할, 32개 초과 상태 변수 및 원자적 예산을 다룹니다. 스칼라 증명은 완료된 미확정 질의와 전역 작업 소진을 구분하고 데이터 비트 열거 없이 안전한 시프트를 증명합니다. 기호 테스트는 바이트 값, 마스크와 카운트를 전수 검사하며 관측 가능한 상위 비트, 입력 식별과 큰 카운트 의미를 보존합니다. 비트 너비가 다른 시프트 표현은 전체 수치 카운트를 공유해야 합니다. 이 검사는 네이티브 ABI 복원을 인증하지 않습니다.

추가 루프 회귀는 좁은 마지막 인덱스의 순환, 분리된 body/latch, 가드의 두 극성, 등식 피연산자 교환, 단위 간격 변수의 순서 변경과 감소, 0회 경로의 상위 데이터 차이, 새로 실행되는 poison 및 잘못된 경계를 검사합니다. 정확한 예산과 한 단위 부족한 구성·증명 예산, 후보 소진에서도 전체 거부를 유지합니다. 원래 LLVM과 생성 C를 O0/O2에서 독립적인 산술 oracle과 비교합니다.

`NeverDLLVMCScalarLoopRecoveryTests`는 기본 전체 모듈·단일 함수 출력, 반환 경로 정리 후 추가 복원, 함수 정체성과 속성, 호출 연결, 기존·신규 내장 함수와 기호 충돌, 공유 예산, 부작용 호출, 입력 정의성 누락, 메타데이터, 이미지 투영, 외부 블록 주소와 외부 모듈 함수 선택을 검사합니다. 독립 산술·회전 오라클로 생성 C를 O0/O2 및 미정의 동작 트랩과 함께 실행합니다. 산술은 모든 바이트 제어값, 경계값과 결정적 전체 비트폭 데이터에서 독립 컴파일한 원본 LLVM과도 비교합니다.

`SymSimplifyPredicates.*`는 독립 단계와 전체 pass의 정책, 보고된 작업량, 정확한 예산과 한 단위 부족한 예산, 비활성 단계 및 난독화 표시 함수도 비교합니다. 스칼라 소스 회귀 검사는 8/32/64비트 산술 인코딩 루프 종료 조건, 부호 있는 오버플로 거부, 반복과 함수 간에 공유되는 구성 제한을 다룹니다. 결과 반영이 실패하면 원래 IR을 유지합니다. 생성된 C는 O0/O2에서 독립적으로 컴파일한 원래 LLVM 및 산술 oracle과 비교 실행합니다.

`SymKnownBits.*`는 모든 바이트 쌍 산술로 무손실 마스크와 부호 있는 시프트 왕복을 검사하며 음수, 다른 원본, 버려지는 미지 비트, 인수나 횟수 불일치, 넓은 과도한 시프트를 포함합니다. 128비트까지 정확한 쿼리 예산과 한 단위 부족한 예산 및 DAG 노드 비증가를 검사합니다. 스칼라 결정 테스트는 별도 역방향 간선의 양수·음수 갱신, 변경 후 오래된 사실과 오버플로 거부, 심볼릭 상위 데이터 비트, 독립적인 부호 없는 oracle과 비교하는 O0/O2 호출 16,384회를 추가합니다.

`SymKnownBits.*`는 모든 바이트 쌍으로 배수 순서와 서로 다른 폭의 곱도 검사하며 래핑, 잘못된 계수나 인수 중복 횟수, 좁은 오버플로를 넓은 워드로 옮기는 변환을 거부합니다. 128비트까지 정확한 예산과 한 단위 부족한 예산을 유지하고 DAG 노드를 늘리지 않습니다. 스칼라 테스트는 데이터 비트를 열거하지 않고 반복 덧셈과 곱셈을 증명하며 모든 루프 오버플로 의무를 유지하고 독립 oracle과 비교하는 O0/O2 호출 16,384회를 실행합니다.

`LLVMScalarAssume*`는 전체 루프 영역, 마지막 분할 실패, 도달 불가능한 거짓 조건과 실제 도달한 거짓 조건, 모든 바이트 입력에서 누적되는 정의성, 정확한 예산과 한 단위 부족한 예산, IR 변경 및 지원하지 않는 호출 계약을 검사합니다. 네 가지 대상 triple로 공유 모델을 확인하고, 8,192회의 O0/O2 호출을 독립적인 부호 없는 oracle과 비교합니다. 상태 모델 테스트도 동일한 의무와 피연산자 번들 거부를 별도로 확인합니다.

`LLVMScalarProjection.*`는 중첩 필드, 비트 구간, 미사용 인수 보존, 여러 반환, 역방향 간선, 미선택 연산의 overflow/shift/assume 의무, 마지막 분할 실패, 비종료, 알 수 없는 계약, 입력 변경 및 정확/하나 부족 예산을 검사합니다. 네 대상 트리플에서 공유 의미를 확인합니다. `LLVMScalarProjectionCompiled.*`는 LLVM 배열 브리지를 통한 원본 집계와 투영 결과를 O0/O2에서 독립적인 부호 없는 산술과 비교합니다. `SymExpr.RightShift*`는 바이트 쌍을 전수 검사하고 부호 확장, 올림, 보존 상위 비트, 전체 카운트 및 탐색 한도를 확인합니다.

`LLVMScalarInputs.*`는 혼합 폭의 순서 있는 매핑, 인수가 없거나 이름 없는 인터페이스, 죽은 산술과 assume의 입력 요구, 변경된 출력, 알 수 없는 계약, 패키징 거부, 정확하거나 부족한 누적 예산을 검사합니다. 증명 테스트는 생략 입력을 고정하지 않고 전체 원래 시그니처를 복원합니다. `LLVMScalarInputsCompiled.*`는 생략된 모든 인수를 바꾸면서 원래 루프와 축소된 루프를 독립 부호 없는 오라클과 O0/O2에서 비교합니다.

`NeverDLLVMScalarStateProjectionTests`는 중첩·비정렬 창, 8/16/32/64비트 셀, 루프, 진입 마스크, 소스 변경, 상태 범위, poison 유지, 외부 메모리 거부와 정확/부족 예산을 검사합니다. 원본 메모리 함수와 LLVM 집계 브리지를 O0/O2에서 독립 바이트/산술 oracle과 172,032회 비교하며 스칼라 증명은 별도로 확인합니다. `SymKnownBits.*`는 모든 바이트 쌍과 128비트, 다른 인자, 확대 마스크, 순환 합, 예산 경계를 검사합니다. `LLVMCIntrinsicSemantics.AssumeEvaluatesItsConditionAndRefusesBundles`는 O0/O2 조건 단일 평가와 bundle 거부를 검사합니다.

루프 메타데이터 회귀 테스트는 모든 제어 분할과 정확한 예산 및 한 단위 부족한 예산에서 카운트 루프를 독립적인 수식과 비교합니다. 크거나 0인 박리 이력 값으로 잘못된 결과, 비종료 또는 poison을 숨길 수 없습니다. API로 잘못된 메타데이터를 구성하여 LLVM 어셈블리 파싱과 별도로 가져오기 거부를 검사하며, 머신 상태 테스트는 상태 효과와 입력 제한을 유지합니다.

초기화 계약 회귀는 부분 및 분리된 바이트 범위, 고정 별칭, 양쪽 분기, 모든 반환, 첫 반복의 읽기와 반복 안의 저장 후 읽기를 검사합니다. 저장 전 읽기, 누락된 저장, 게스트 저장, 알 수 없는 별칭, 특수 메모리 접근, 객체 밖 범위와 입력/작업 예산 소진은 실패해야 합니다. 출력 전용 상태 워드를 쓰는 독립 C 예제를 O1/O2로 컴파일해 정확한 LLVM 속성을 유지한 채 새로운 네이티브→LLVM 조합 증명을 통과하는지 확인합니다.

조건부 카운트다운 검증은 본문 템플릿 거부 후 재시도, 임의 워드 입력에 대한 완전한 헤더 증명, 절단점 및 쿼리 예산의 누적, 실제 진입 계약 위반의 즉시 거부를 검사합니다.

`NeverDInterpreterLLVMRefinementTests`는 새로운 조합 증명, 정확한 텍스트/함수 바인딩, 독립 예산, 전체 관찰과 더 넓은 소스 영역을 검사합니다. 바이트, 잔여 코드, 결과, 플래그, 상태 코드, 프레임 쓰기, poison 및 잘못되거나 오래된 루프 계획은 조합 기록을 거부해야 합니다. 임의 워드 카운트다운에는 두 귀납 전제가 필요하며, 독립 C 예제의 O1/O2 컴파일은 실제 직렬화 LLVM 입력을 검증합니다. 상태 모델 회귀는 숨겨진 진입 역방향 간선을 거부하고 부수적인 출처 정보를 복사하지 않으면서 루트 예산을 검사합니다.

`InterpreterLLVMRefinement.Preservation*`는 부분 및 겹침 범위, 잘못된 요청, 독립 계산한 준비 비용, 양쪽의 동일한 최종 손상, 루프를 통한 진입값 저장과 복원, 새로운 불투명 상태 증거 및 후반 거부를 검사합니다. API 사용자인 `NeverDPEFixedImageTests`도 다시 빌드합니다. 요청 생략 시 결과, 카운터 및 다이제스트는 별도로 기준선과 비교합니다.

`InterpreterLLVMRefinement.Collection*`는 유한 및 귀납 증명에 필요한 유지와 지연, 도달 가능한 잘못된 분기, 후반 소스 거부, 진입값 보존, 네 가지 네이티브 설정의 식별을 검사합니다. 조합 계층에서 전달을 누락한 결함 버전을 컴파일해 필요한 설정이 네이티브 검사기에 전달되는지 확인합니다.

```sh
cmake --build build-release --target NeverDLLVMCScalarLoopRecoveryTests --parallel 4
build-release/bin/NeverDLLVMCScalarLoopRecoveryTests
cmake --build build-release --target NeverDLLVMScalarLoopRecoveryTests --parallel 4
build-release/bin/NeverDLLVMScalarLoopRecoveryTests
cmake --build build-release --target NeverDLLVMScalarEquivalenceTests --parallel 4
build-release/bin/NeverDLLVMScalarEquivalenceTests
cmake --build build-release --target NeverDLLVMScalarResultProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarResultProjectionTests
cmake --build build-release --target NeverDLLVMScalarStateProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarStateProjectionTests
cmake --build build-release --target NeverDLLVMScalarInputProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarInputProjectionTests
cmake --build build-release --target NeverDLLVMInterpreterModelTests --parallel 4
build-release/bin/NeverDLLVMInterpreterModelTests
cmake --build build-release --target NeverDInterpreterLLVMRefinementTests --parallel 4
build-release/bin/NeverDInterpreterLLVMRefinementTests
```

2중 및 3중 루프의 캐시된 동등 종료 조건은 피연산자 상관관계, 변하는 경계, 카운터 재설정 및 손상된 복사를 검사합니다.

비교 캐시 회귀는 같음과 다름, 가드와 상수 접기된 초기화, 확장 후 처음 나타나는 필드, 1/4/8바이트 캐시의 비트 7/31/63을 검증합니다. 검사 대상 비트를 유지하며 인접 비트만 바꾸어도 전체 상태 비교가 거부해야 합니다. 0 증분, 이동 경계, 카운터 초기화와 공통 예산 소진도 거부합니다.

일반화 접두 회귀는 합류 진입, 첫 무반복 증거, 숨겨진 레지스터/프레임 차이, 비정규 불리언 술어, 네이티브 트랩 조건, 상관된 스필 및 잘못되거나 예산이 소진된 계획을 검사합니다. 독립적인 2중/3중 등식 종료 카운터와 네이티브 바이트는 부호 없는 입력 경계, 0/최댓값 영역, 비단위 증가 및 잘못된 원본 명령을 확인합니다. 추론과 최종 증명 모두 불완전한 결과를 거부해야 합니다.

독립적으로 작성한 분기 루프 회귀 테스트는 두 분기 방향, 잘못된 루프 본문, 종료하지 않는 형제 분기와 공유 탐색／증명 예산 소진을 검사합니다. `LowIRLoopInference.AlternativeLoopsReachBothPrefixesWithinSharedBudgets`.

중첩 추론 회귀는 2중·3중 루프, 증가·감소 카운터, 자동 단계 상수 및 실제 네이티브 본문 절단점을 다룹니다. 도달 불가능하거나 서로 배타적인 접두 영역, 잘못된 본문, 무한 또는 래핑 전이, 공유 탐색/증명 예산 소진은 거부해야 합니다. 접두 증거가 전체 구간 검증을 대체하지 않습니다.

```sh
cmake --build build-release --target NeverDLowIRRefinementTests --parallel 4
build-release/bin/NeverDLowIRRefinementTests
```

`NeverDLowIRUndefinedIndependenceTests`는 완전한 비순환 LowIR 그래프에서 두 실행의 독립성을 검사합니다. 일반 진입 입력은 공유하며, 아키텍처에서 정의하지 않은 값을 새로 생성할 때마다 복사, 겹치는 쓰기, 스필과 재로드에 걸쳐 해당 값의 상관관계를 유지합니다. 제어 조건은 경로 가정을 추가하기 전에 검사합니다. 인증서는 `Complete` 효과 메타데이터와 각 명령의 전체 경계 및 정확한 연산 다이제스트와의 결합을 요구합니다. 증거 누락, 도달 가능한 루프, 호출, 알 수 없는 별칭, 예산 소진 시 인증서를 거부합니다. 결과는 명시적인 관찰 항목과 오류 없는 프레임 계약으로 제한되며, 네이티브 코드에서 C로의 완전한 동등성 증명이 아닙니다.

`FreshChoiceProjection.*`은 `NeverDInterpreterSpecializationTests`에 속합니다. 독립된 심볼릭 컨텍스트에서 기존 치환과 정확한 노드 순서를 비교하고, 바이트 입력 오라클로 투영 값과 유지된 선택을 검사합니다. 컨텍스트와 리프 허용 조건, 0 및 정확한 경계 용량, 폴백, 공유 증분 체인의 총 순회 작업량을 검증하며 시간 임계값은 사용하지 않습니다.

다음 동작에는 기본 엄격 감사 계약이 적용됩니다. `NeverDOriginalBinaryUndefinedIndependenceTests`는 독립적인 고정 매핑 x64 바이트로 실제 CALL/RET, 변경된 반환 대상, 유한 간접 대상의 완전 열거와 불변 메모리 읽기를 검사합니다. 같은 테스트 대상에서 직접 분기 전체 수집, 정확한 바이트·효과·매핑·읽기 증거 결합, 외부 반환 시 진입 RSP와 반환 슬롯 보존, 프레임과 이미지 분리 전제의 충족 가능성을 확인합니다. 누락되거나 겹치는 명령, 정확한 트랩 및 명시적 프로파일 투영 규칙 밖의 미감사 분기, 종료하지 않거나 예산을 초과하는 루프, 불완전한 대상 열거, 설정·계약 불일치 및 예산 소진 시 인증서나 잔여 코드를 반환하지 않습니다. 성공하려면 모든 실행 가능 경로가 완료되어야 합니다. 이 선택적 게이트는 루프 불변식, 예외 디스패치, CET 활성 실행이나 네이티브 코드에서 C로의 동등성을 인증하지 않으며 일반 복원은 별도로 유지됩니다. 이 대상은 엄격하게 리프트한 `INT3`/`UD2`의 종단 경계와 전체 바이트 및 연산 다이제스트 결합도 검사합니다. 미정의 출력 사이드카의 `Missing`은 그대로 유지되어야 합니다. 기호 실행으로 도달 불가능함이 증명된 트랩만 인증서에 포함될 수 있으며, 실행 가능한 트랩 경로는 인증서나 잔여 코드 없이 `ContractViolation`을 반환해야 합니다. 트랩 이후의 순차 실행과 예외 복귀는 모델링하지 않고, `codeFollowsTrap`을 사용하지 않으며, 정적 LowIR API의 지원 범위는 그대로 유지합니다.

물리적 반환 회귀는 잘못된 인라인 바이트를 건너뛰는 직접 및 간접 호출, 도달 가능한 잘못된 반환 위치, 완전한 대상 열거와 정확하거나 부족한 예산을 검사합니다. 전체 상태 관계는 변경된 결과를 거부합니다. 독립 C의 O1/O2 컴파일 결과도 전체 프레임 쓰기를 보존해야 하며 같은 반환값으로 반환 슬롯 바이트 변경을 숨길 수 없습니다.

명시적 네이티브 중첩 테스트는 실제 x64 즉시값 내부로의 분기, 실행 가능한 두 분기의 결과, 이전 명령어 내부의 간접 반환 진입점을 검사합니다. 합성 제공자 테스트는 두 수집 순서의 포함 중첩, 실행되지 않는 직접 분기의 바이트 충돌, 두 순서의 코드와 읽기 일치성 및 후보 읽기를 검사합니다. 정확히 충분한 예산과 부족한 예산은 간접 전송에 걸쳐 중복 바이트까지 누적 계산합니다. 분기 결과 변경, 정적 또는 루프 API 사용, 모순된 증거는 인증서를 거부해야 하며 옵션이나 한도 변경은 다이제스트를 바꿉니다.

경계 옵션 테스트는 도달 불가능한 RCL, LOCK 메모리 XADD, REP MOVS, 기호 경로 모순, 임의 값이 제어하는 분기와 진입점·간접 분기·CALL·RET 도달 시 정확한 거부를 검사합니다. 도달 가능한 후속 영역의 별도 진입, 후보와 네이티브 주소 충돌, 잘못되거나 부분적인 증거, 자원 소진, 정적/루프 API 거부, 정제 증명의 세 다이제스트 계층도 검사합니다. 도달 불가능한 명령을 변경하거나 경계가 없는 경우 옵션을 전환해도 인증서 다이제스트가 바뀝니다. 이 테스트는 선언된 유한 증명 범위를 검증하며 미감사 명령의 의미를 증명하지 않습니다.

패킹 플래그 테스트는 모든 스칼라 진입 플래그 조합, 권한 마스크, 두 실행의 TF/AC 조건, 별개 미정의 생성자, 상관된 복사, 네이티브 호출, 형제 경로 상태, 필수 최종 시스템 상태 관찰, 잘못된 증거와 자원 제한을 검사합니다. 유한 루프의 모든 실행 가능한 입력 경로가 종료해야 하며 안전한 분기로 무한 또는 잘린 경로를 숨길 수 없습니다. RDSSPD/RDSSPQ는 16개 범용 레지스터와 두 폭, 상위 비트 보존, `Missing` 증거 유지, 위조 투영 거부를 검사합니다. 기계 상태 테스트는 두 C 경로의 O0/O2와 미정의 동작 트랩으로 독립적인 사용자 모드 플래그 오라클과 비교하고 프로파일 실패가 나중에 지워지지 않음을 확인합니다. INCSSPD/INCSSPQ 테스트는 두 폭과 모든 범용 레지스터, 도달 불가능 경계 보존, 안전한 형제 경로 완료 후의 실행 가능한 트랩, 0 피연산자, 위조 트랩 증거를 확인합니다.

`NeverDX86DecodeDetailTests`는 세 디코딩 경로, 두 x64 주소 너비, 부호 있는 변위 경계, 필수 접두사, 실제 i386 disp16, moffs, 잘린 입력과 상세 정보 없는 재사용을 검사합니다. 정확한 재배치 필드만 연결되며 잘못된 너비, 위치, 값은 연결되지 않습니다. 네이티브 독립성 및 관계 증명 테스트는 전체 프레임 쓰기를 유지하고 관찰되는 임의 플래그와 변경된 시프트 후보를 거부합니다.

`NeverDLowUndefinedDigestTests`는 독립 SHA-256 벡터, 모든 저장 필드, 부호 있는 순번 비트, 순서, 패딩 제외와 입력 불변성을 검사합니다. 인라인 버퍼 확장, 199/200개 연산 경계와 더 큰 증분 범위를 포함합니다. `LowIRRefinement.StaleUnusedInputRefusesAcrossDigestStorageBoundaries`는 두 경로에서 실제 오래된 증거의 거부와 재결합을 검사합니다. `NeverDLiftTests`의 `InputDigest.*`를 유지하고 독립 구현을 바꾸면 영향받는 호출자를 다시 빌드합니다. 실제 sanitizer, 이식 가능 경로 및 호스트 검증 범위를 기록합니다. 해시 마이크로벤치마크만으로 네이티브 등가성을 인증할 수 없습니다.

```bash
cmake --build build-release --target NeverDLowUndefinedDigestTests --parallel 4
build-release/bin/NeverDLowUndefinedDigestTests
```

`NeverDX86UndefinedEffectsTests`는 미정의 비트 메타데이터, 정의되거나 보존되는 플래그, 오래된 인증서 거부를 검사합니다. `NeverDX86CarryArithmeticFlagTests`는 산술 오라클을 기준으로 레지스터 및 메모리 형태 ADC/SBB의 보조 캐리를 검사합니다. `NeverDX86LogicIdentityTests`는 동일 피연산자 AND가 64비트 모드에서 32비트 대상에 쓸 때 해당 64비트 레지스터의 비트 63:32를 0으로 만들면서 더 좁은 쓰기의 미기록 비트는 보존하는지 검사합니다.

`X86RotateUndefinedEffects.*`는 모든 원시 횟수, 피연산자 폭, CL 중첩, 상위 바이트 별칭 및 메모리 대상을 스칼라 산술 기준과 비교합니다. `X86BitTestUndefinedEffects.*`는 레지스터/즉시값 인덱스, 원본/대상 중첩, 확장 레지스터, 정의된 플래그와 레지스터 상위 쓰기를 검사합니다. 메타데이터 반례는 변경된 피연산자, 인코딩 및 미지원 형식을 거부합니다. 네이티브 증명은 상관된 읽기와 독립적인 임의 플래그를 구별하고 생성자 예산의 정확한 경계 및 부족을 검사하며 관찰 가능한 미정의 OF를 거부합니다. 전체 상태 정제는 선택한 증인을 허용하고 0비트 증인이나 변경된 후보는 거부합니다.

`X86XaddAudit.*`는 부호 없는 산술 기준으로 65,536개의 모든 바이트 입력 쌍, 넓은 비트 폭의 플래그 경계, 레지스터/상위 바이트 중첩, 두 쓰기 결과, REX 바이트 폭 제한과 전체 레지스터 보존을 검사합니다. 네이티브 검사는 이전 의존성을 유지하면서 새로운 임의 비트가 없음을 요구합니다. 두 증인은 변경되지 않은 XADD를 허용하고 합, 교환 원본 또는 정의된 플래그의 변조를 거부합니다. `/6` 별칭은 전체 시프트 횟수 행렬로 검사하며 그룹/디코딩 ID 변경 반례가 의미 불일치를 거부합니다. 메모리 검사도 모든 바이트 입력 쌍, 주소 크기 변경, 확장, IP 상대 및 i386 16비트 주소, 부호 있는 변위, 인접 바이트와 오래된 세부 정보의 거부를 다룹니다. 전체 프레임 네이티브 검사는 이전 임의 값 의존성과 정확한/부족한 예산을 유지하며, 저장 주소 변조는 반환 슬롯 계약을 위반합니다.

`X86DoubleShiftUndefinedEffects.*`는 독립적인 단일 비트 전송으로 16/32/64비트 폭의 모든 원시 바이트 횟수, 소스/대상/CL 중첩과 정확한 생성 조건을 검사합니다. 네이티브 검사는 RAX를 버려 플래그를 분리하고 횟수 16과 17, 이전 의존성과 정확한/부족한 예산을 확인합니다. 전체 상태 관계는 정의된 부분의 변경과 0비트 증인을 거부하며, 미정의 하위 워드가 정의된 상위 비트 삭제를 허용하지 않습니다. 잘못된 형식은 부분 증거를 게시하지 않습니다.

`*Deferred*` 사례는 도달 불가 분기와 폴스루, 누락/잘못된 코드, 모순된 기호 조건, 임의 제어, 선택 증인과 전체 상태 변이를 검사합니다. 합성 제공자는 죽은 후속을 가져오지 않고 도달한 잘못된 메타데이터를 거부함을 확인합니다. 정확한/부족한 명령·연산·방문·질의 예산, 실행 가능한 잘못된 대안과 무한 루프는 접두 경로를 인증하지 않습니다. 정책 변경은 인증서 다이제스트를 바꾸며 정적/루프 API는 옵션을 거부합니다.

`NeverDPEFixedImageTests`는 독립적으로 구성한 PE 파일로 재배치된 명령과 불변 데이터, 가져오기 쓰기 범위, 잘못된 헤더／테이블, 별칭과 출처 정보 변경을 검사합니다. 네이티브에서 LowIR 및 정확한 LLVM으로 이어지는 증명은 일치하는 후보를 허용하고 결과, 상태 또는 원본 바이트가 변경된 후보를 거부합니다. 준비 예산 소진은 별도로 분류하며 한도를 명시적으로 늘려 재시도할 수 있습니다. 일반 로드는 기본 분석 예산을 넘는 40000개의 유효한 재배치 레코드도 허용합니다.

`FrameOffsets.*`, `NativeStackSpecialization.*`, `OriginalBinaryUndefinedIndependence.*`는 정렬 2/4/8/16/32의 모든 나머지, 자유로운 상위 비트, 호출 간 스필, 카운트다운 루프, 별칭 손상, 잘못된 분기, 무관한 큰 마스크, 필요한 분할 확대와 정확한 한도/한 번 부족한 예산을 검사합니다. 별도 네이티브 대조 사례는 경로 조건이 있는 정렬, 내부 부호 없는 반환 정리, 잘못된 정리량 및 접두사 반환을 검사합니다. 이 테스트는 분할 루프의 자동 native-to-LLVM 증명 범위를 확립하지 않습니다.

네이티브 회귀는 한 번 로드의 질의 예산으로 64회 정렬 로드, 하나 부족한 예산, 경계 밖 주소와 한 경로가 반환한 뒤 다른 술어의 같은 주소를 검사합니다. 전체 상태 변조와 기존 캐시 키/용량 테스트도 유지합니다.

반복 실행 가능성 회귀는 두 명령 직선 실행과 같은 질의 예산으로 원래 130개 명령을 모두 보존합니다. 질의 또는 명령 예산이 하나 부족한 경우, 분기와 진입 영역 변경 후 도달 가능한 트랩, 솔버 게이트 소진, 후보 상태 변경을 거부합니다.

프레임 오프셋 회귀는 전체 루트 뺄셈에 부족한 게이트 예산에서 분할 폭/정렬/나머지/바이어스 558개 조합을 검사합니다. 다른 소스와 바이어스, 제약 없는 희소 마스크, 모듈러 올림과 순환, 중첩 마스크와 노드/질의 고갈도 다룹니다. 네이티브 검사는 부분 정렬 포인터의 저장을 확인하고 정렬 누락, 프레임 밖 접근과 전체 상태 정제의 저장값 변조를 거부합니다.

진입 합동 증명 테스트는 정렬 1/2/4/16의 모든 나머지, 두 루트 레지스터, 자유로운 상위 비트, 잘못된 영역, 모순 상수, 비순환 경계, 제외 구간, 보존과 정확/하나 부족한 쿼리 예산을 검사합니다. 귀납 템플릿은 원래 진입 조건을 유지합니다. 새 네이티브 독립성·관계·LLVM 증명은 불일치 영역과 바뀐 상태 코드를 거부하며 다이제스트는 두 영역을 묶습니다. 독립 작성된 사례이며 ABI나 실행에서 조건을 추측하지 않습니다. 독립 진입 가드 C를 그대로 O1/O2로 컴파일하여 두 나머지에서 실제 네이티브 명령열과의 일치를 증명하며 같은 결과물은 다른 나머지에서 거부되어야 합니다.

레지스터 경우 회귀는 양쪽 바이트 순서, 높은 프레임 기준 주소, 덮어쓰기와 중첩 필드, 후속 간선, 확장된 선행 노드, 네이티브 CALL/RET 및 정확한 예산과 하나 부족한 예산을 검사합니다. 두 C 경로는 O0/O2에서 네 가지 메모리 경우를 모두 실행합니다. 네이티브 정밀화는 두 선택자 값을 각각 고정하여 검사하므로 무제약 입력 증명이 아닙니다. 별도 LLVM 예제는 공유 합류점 앞으로 이동한 거짓 분기가 참 분기 뒤에 실행되지 않음을 PHI 복사와 저장을 포함해 검사합니다.

진입 정렬 회귀는 세부 분할, 모든 허용 나머지, 서로 다른 주소 상위 비트, 마지막 사례 실패 및 정확한 예산과 1 부족을 검사합니다. 두 C 백엔드의 O0/O2 실행에서 접근 불가능한 거부 대상 게스트 주소와 잘못된 플래그로 상태 2 및 모든 상태 바이트 보존을 확인합니다. 모델 의미와 C/Python v5 레이아웃·소유권·이전 및 미래 후행 필드도 검사하며, 바인딩되지 않은 정렬 영역의 네이티브 증명을 거부합니다.

`StringTransfer.*`와 반복 복사 회귀는 겹침, 횟수 0, 임시 변수 격리, 용량·예산 제한 및 포인터 무효화를 검사합니다. `MachineStringSourceTests.cpp`는 네 가지 폭과 양방향에 대해 네이티브 실행 및 두 C 경로의 O0/O2 결과를 독립적인 전체 레지스터·플래그·스택 참조 결과와 비교합니다.

`ControlDiscovery.*`와 `NativeStackSpecialization.*`는 루트 하위 비트 조건, 상위 비트 및 전체 루트 의존성, 불완전한 순회, 정확히 충분하거나 부족한 순회 예산, 유한한 불변 주소 증거의 보존을 검증합니다.

미해결 대상 가드 테스트는 도달 불가능한 잘못된 단계, 진입 또는 역방향 간선 이후 도달 가능한 미지의 대상, 정확한 정밀도 개선 횟수 한도, 성공과 소진이 인접한 탐색 예산을 검사합니다. 거부 시 잔여 코드, 출처 기록, 읽기 증거를 공개하지 않습니다. 완전한 복구 후의 선택적 탐색 비용은 필수 예산의 하한이 아닙니다.

요구에 따른 프레임 투영 회귀 테스트는 자동 및 기존 레지스터, 높은 기준 주소와 모듈러 래핑, 하위 바이트만 제한하는 조건, 형제 간선 사실의 충돌 또는 누락, 인접한 질의 예산의 결과와 솔버 unknown을 다룹니다. 좁은 비트 요구로 부분 포인터 증명을 전체 폭 증명으로 간주하지 않으며, 복구 거부 시 잔여 코드나 증거를 게시하지 않습니다.

유한 하위 필드 회귀 검사는 상위와 하위 절반의 선택 값, 관찰 가능한 임의 페이로드, 레지스터와 프레임, 두 바이트 순서, 좁은 저장 영역, 이후 값 범위 확장, 겹치지 않는 마스크와 누락된 사실을 다룹니다. 도달 가능한 대상 누락, 무제약 선택 값, 공유 질의 예산 소진 및 솔버 unknown에서는 잔여 코드나 증거를 게시하면 안 됩니다. 전체 워드 요구에 대한 자동 탐색, 사용하지 않는 수동 힌트, 루트에서 파생된 데이터와 앞쪽 상수 구간도 검증합니다.

공개 작업 예산 테스트는 기본값과 32비트 최대값, 평가와 의존성 탐색의 개별 소진, 두 소스 ABI 및 C 백엔드, 잘못된 CLI 값을 검증합니다. C/Python 레이아웃 검사는 v7, 상속된 검증, v1–v6가 향후 꼬리 확장을 무시하는 동작을 다룹니다. 예산 거부 시 소스나 복원 증거를 공개하면 안 되며, 평가 카운터는 최대값에서 순환하면 안 됩니다.

선택적 체인 절단 테스트는 같은 고정 연산 예산에서 일반 루프와 중첩 루프를 비교하고 잔여 루프를 실행하며 디코드 모드를 구분하고 체인 길이 0의 동작이 유지되는지 확인합니다. 상관관계 반례는 기본 설정에서 성공하고 옵션 활성화 시 출력을 거부해야 합니다. 반복 네이티브 호출과 반환 슬롯, 의존성 재생, 늦게 도착한 선행 노드를 두 설정으로 실행합니다. 공개 플래그 테스트는 두 소스 ABI와 백엔드, 기본값 및 알 수 없는 플래그, 확장을 무시하는 이전 API, 보고되는 불리언 값을 확인합니다.

`NativeStackSpecialization.NarrowAddressDemandRetainsCompletePointer`는 조건부 레지스터 및 프레임 슬롯 포인터 병합, 두 바이트 순서, 모듈러 래핑과 높은 루트 주소, 스택 복원 및 프레임 120바이트를 검사합니다. 관련 반례는 손상된 포인터를 거부하며, 쿼리·연산·평가·정밀화 예산이 정확히 충분하거나 한 번 부족한 경우와 의존성 탐색 및 문맥 한도 소진을 검사합니다.

유한 값 관찰자 테스트는 조기 거부, 상수, 빈 투영 및 마지막 UNSAT 쿼리를 검사합니다. 불변 읽기 회귀는 반례 이후 런타임 로드를 유지하고, 다른 읽기 범위에 대해 캐시된 주소 도메인을 재검증하며, 잘못된 인증서에서 부분 증거를 게시하지 않습니다.

아핀 제어 테스트는 8회 질의 예산에서의 하위 비트 조건, 두 바이트 순서의 레지스터 및 프레임 슬롯, 모듈러 래핑, 프레임 바이트 관측 및 스택 복원을 다룹니다. 리터럴 상수가 아닌 모순 조건은 지원하지 않는 분기를 제거해야 하며, 하위 32비트가 같고 상위 비트가 다른 두 루트 값은 두 간접 분기 대상을 모두 보존해야 합니다.

`FiniteQueryCache.*`는 정확히 충분한 저장 한도와 한 단위 부족한 한도, 적중에 따른 사용 순서 갱신, 크기가 다른 여러 기록의 교체, 반복 제거, 변수 이름을 바꾼 질의를 검사합니다. 중복 저장, 미스, 잘못된 결과, 지나치게 큰 후보는 사용 순서를 유지합니다. 반환된 증명 사본은 해당 캐시 항목이 제거된 뒤에도 유효합니다.

`ControlStateRecovery.*Marginal*`은 독립적인 대상 및 업무 영역의 곱이 결합 한도를 초과하는 경우, 잔여 코드의 구체적 출력, 결합 관계 확장 후 늦은 선행 노드가 추가하는 대상, 도달 가능한 대상의 누락, 초과 또는 불완전한 열거 시 전체 영역 제거를 다룹니다. 독자적으로 작성한 픽스처는 영역 변경에 따른 재분석과 실패 시 부분 그래프를 공개하지 않는 동작을 검증합니다. 프레임 슬롯 변형은 결합 관계 확장 후 두 바이트 순서에서 별칭 쓰기에 따른 무효화를 검증합니다.

`InterpreterTransferChain.*`는 상관값, 유일 및 동적 분기, 뒤늦은 선행 노드, 프레임 경계, 별칭 거부와 예산을 검사합니다. 추가 네이티브 CALL/RET 테스트는 반복 출현, 반환 슬롯 바이트와 스택 복원을 검사합니다. 생성자 재생 및 네이티브에서 LLVM으로의 검증은 계약 불일치, 증거 변경, 잘못된 결과와 누락된 스택 쓰기를 다룹니다.

`NeverDX86NoIndexAddressTests`는 32/64비트 주소 폭에서 인덱스 없는 x86 SIB 주소 지정을 검사합니다. 무시되는 배율 비트, 대상 폭, 로드/스토어, 완전한 미정의 출력 메타데이터, 세그먼트 오프셋과 주소 출처를 확인합니다. 의사 레지스터를 베이스 또는 잘못된 폭의 인덱스로 사용하면 거부하며, REX.X가 선택하는 실제 R12 인덱스는 유지합니다. EVEX 브로드캐스트 및 마스크 이동 테스트도 이러한 형식, 비활성 메모리 접근 억제와 모순된 SIB 메타데이터를 검사합니다.

시프트 회귀는 모든 8비트 원시 횟수, 0회 플래그 조합, 두 x86 모드, 모든 스칼라 폭, CL 대상 별칭, AH/CH/DH/BH, 확장 레지스터와 메모리를 다룹니다. 바이트 단위 기호 실행을 반복 1비트 산술과 비교하여 정의된 결과와 가드를 검증합니다. 관계 테스트는 복사와 새 플래그, 스필, 루프 재방문, 미정의 값에서 나온 횟수, 분기 거부, 잘못된 인코딩, 다이제스트와 예산 실패를 확인합니다. 유한 불변 읽기 테스트는 1/2/4/8바이트, 입력별 선택, 경로별 단일 주소, 전체 읽기 증거와 한도 결합을 확인하고 의존·누락·쓰기 가능·파일 바이트 없음·재배치·무한 후보를 거부합니다.

코어 테스트는 컨텍스트 분리, 고정점 합류, 동적 루프, 겹치는 레지스터, 별칭 무효화, 유한 대상 디스패치 및 거부 시 부분 교체를 내보내지 않는지 확인합니다. 소스 테스트는 직접 작성한 레지스터형·스택형·유한 주소 x64 머신을 어셈블하고 두 C 경로를 복원하여 정의되지 않은 동작 트랩을 켠 O0/O2로 컴파일한 뒤 독립적인 부호 없는 산술과 메모리 참조 구현과 실행을 비교합니다. 유한 주소 fixture는 입력으로 선택한 레코드와 커서／키 상관관계를 검증하며 네이티브 검사는 SysV/Win64를 다룹니다. 공개 CLI, 복원 예산과 지원하지 않는 입력의 보고서도 확인합니다. 교차 대상 Clang과 LLD가 필요하며 원래 ELF 실행에는 x64 Linux 호스트도 필요합니다. 도구 누락이나 호스트 불일치로 건너뛴 범위는 통과한 검증이 아닙니다.

`ControlStateRecovery.LongTransparentLoop*`는 독립적으로 작성한 20단계 루프, 동적 산술 참조 구현, 알 수 없는 선택자 거부 및 예산 소진을 검증합니다. `LongTransparentPhasesKeepExactBitDemands`는 선택자와 같은 바이트의 무관한 비트가 제어 요구가 되지 않고 관찰 가능한 런타임 데이터로 남는지 확인합니다. `ProducerClosureChargesWorkBeforeAnotherRestart`는 새 그래프가 시작되기 전의 역방향 탐색과 재실행에도 공유 예산을 적용하며 부분 결과를 게시하지 않는지 검증합니다.

`X86ShiftCarry.*`는 반복적인 1비트 시프트를 기준으로 좁은 정수의 산술 오른쪽 시프트 캐리, 마스킹된 횟수, APX 대상 레지스터 및 플래그 억제 동작을 검사합니다.
`NarrowArithmeticShiftCarrySurvivesBothSourceBackends`는 정의되지 않은 동작 트랩을 활성화하여 O0/O2에서 두 복원 C 경로를 실행하며 모든 바이트 값과 원시 시프트 횟수를 다룹니다.
`NeverDLLVMCIntrinsicSemanticTests`는 i1/8/16/32/64/128 부호 있는/없는 정수 min/max도 O0/O2에서 실행하여 대입 및 인라인 결과, 피연산자 생성 순서와 단일 평가를 검사합니다. 지원하지 않는 스칼라 너비와 잘못된 피연산자는 명시적으로 실패해야 합니다.

## x64 x87 컨텍스트 소유권

`NeverDX86X87ConvertStateTests`는 원래 바이트와 LLVM, HighC, LLVMC의 실행을 default/NoOpt 및 C O0/O2에서 비교합니다. 이 픽스처는 `BinaryImage::X87ContextOverride`로 모든 호스트에서 소유 컨텍스트를 고정하며, 정수 로드, 부호, x87 FPU 스위트는 System V의 타입 있는 투영도 검사합니다. 변환, 여덟 산술 형식, 플래그, MMX/EMMS, 가득 찬/빈 스택, 호출, 래퍼, 진입 루프와 독립 진입점을 검사합니다. 네 FLDENV/FRSTOR 형식은 대기 예외, 태그와 보존 값을 다루며 해당되는 경우 네 RC, 세 유효 PC와 64 예외 마스크를 검사합니다. Low/Med/High 계약은 잘못된 형식, 위조 핸들과 잘린 선택자를 거부합니다. 좁은 반환은 호출 효과를 유지하며 실제 필요한 미지 비트를 거부합니다. 네이티브 대조에는 x64와 Clang이 필요하며 모든 명령, 플랫폼, CPU, 오류 우선순위 또는 형식화된 부동소수점 가져오기 ABI의 검증을 주장하지 않습니다.

## 구조화된 C 제어 흐름 및 호출 검사

`HighControlFlowSemantics.*`는 루프의 종료 지점이나 뒷부분을 이동할 때 다른 점프가 참조하는 레이블을 보존하는지 검사합니다. 루프 앞뒤 종료 지점으로 직접 진입하는 경우와 break 교체를 다루며, 생성된 C를 O0/O2로 실행해 독립적인 반환값 기준과 비교합니다.

`HighCPointerAddresses.Required*` / `UnknownConditionsFailOnlyWhenRead`는 추론된 필수 레지스터 인수의 끝에 있는 알 수 없는 슬롯이 유지되는지 검사합니다. 알 수 없는 필수 인수나 조건을 평가하면 명시적으로 트랩해야 하며, 생략된 피연산자, null 피연산자 및 중첩 피연산자를 조용히 0으로 바꾸면 안 됩니다. 알려진 값과 읽히지 않음이 입증된 추가 피연산자는 계속 실행할 수 있습니다. 트랩은 진단 경계이며 복원된 동작의 동등성을 증명하지 않습니다.

## LLVM C 객체 저장 공간

`NeverDLLVMCAllocaTests`는 원래 LLVM과 생성 C를 O0/O2 및 정의되지 않은 동작 트랩으로 실행합니다. 전체 동적 범위, 패딩을 포함한 요소 간격, 16/32/64바이트 정렬, 동시·반복 할당의 독립성과 개수 생성 호출의 한 번 평가를 검증합니다. 일반 및 형식 보존 C 경로를 확인하며 지원하지 않거나 오버플로되는 할당과 명시적 stack save/restore는 DCE 전에 거부합니다. 원래 스택 주소나 예외 프레임의 동일성을 보증하지 않습니다.

같은 대상은 정적 스칼라, 포인터, 배열, 압축 레코드의 최대 128바이트 정렬, 전역 정렬, 0으로 채운 문자열의 전체 저장 공간과 초기화·반환·호출·선택·포인터 정수 변환의 전역 주소 동일성도 비교한다. 적용 가능한 일반/타입 보존 및 전체/선택 함수 출력을 검증한다.

## CPU 실행 테스트

`NeverDIntegerABITests`는 Windows x64, Linux x64, Linux ARM64용 원본 Clang fixture를 빌드합니다. 실제 10개 인자 함수로 레지스터/스택과 호출 프레임을 검사합니다. Unicorn/KVM/WHP 행렬에서 사용할 수 없는 호스트/ISA 조합은 명시적 skip이며 통과로 간주하지 않습니다. `NeverDExecutionBudgetTests`는 시간에 의존한 sleep 없이 공유 continuation 예산, reservation, 절대 deadline을 검사합니다.

`NeverDCPUEmulationTests`는 ARM64 명령, 제어, load, context, alias, 캐시 무효화, 유한 루프를 다룹니다. software 프로필은 FP/SIMD와 TLS도 실행합니다. `NeverDUserExecutionTests`는 CPL3/EL0 권한, alias, 보호 fault, context 및 공간 전환을 검증합니다. `NeverDServiceRequestTests`는 SYSCALL/SVC가 전송 전에 가로채지고 상태가 보존되며 요청이 한 번만 소비됨을 확인합니다. 이는 handoff protocol 테스트이지 OS 서비스를 완전히 구현했다는 뜻이 아닙니다. `NeverDExecutionConfigurationTests`는 공통 resolver, 빌드 지원과 실제 probe 구분, 미지원 설정의 fail-closed 동작을 검사합니다. 공개 SDK/CLI 테스트에는 Windows model이 필요하지 않습니다. `NeverDThreadPointerTests`는 FS base, `TPIDR_EL0`, context 복원, 권한을 검사합니다. `NeverDKvmCancellationTests`는 종료되지 않는 x64 guest로 활성 KVM 중단, 재개, 호출자 signal 상태 유지를 검증하고 KVM이 없으면 명시적으로 skip합니다.

```bash
cmake --build build-cpu --target NeverDKvmRunTests NeverDKvmCancellationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDKvm(Run|Cancellation)Tests$' --output-on-failure
```

```bash
cmake --build build-cpu --target NeverDIntegerABITests NeverDExecutionBudgetTests NeverDCPUEmulationTests NeverDUserExecutionTests NeverDServiceRequestTests NeverDExecutionConfigurationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(IntegerABI|ExecutionBudget|CPUEmulation|UserExecution|ServiceRequest|ExecutionConfiguration)Tests$' --output-on-failure
```

ARM64 하드웨어나 hypervisor가 없으면 native coverage skip이며 통과가 아닙니다. Unicorn과 교차 컴파일은 native KVM/WHP 실행 증거가 아닙니다.

`NeverDParallelExecutionTests`는 처리기 호출 중첩, 쓰기 대기 중 취소, 독립 CPU 상태, 물리 별칭 경쟁과 전용 전송 준비를 검사합니다. `NeverDRunControlTests`는 독립 WHP binding의 동시 자원 임대와 공유 binding의 직렬화를 검사합니다. `NeverDMMIOAtomicTests`는 원래 x64 원자/갱신 명령과 전체 ARM64 LSE 사례의 장치/RAM 결과, 넓은 쓰기 관찰 두 번, 오래된 미리보기, 제공자 실패와 commit/stop 경쟁을 비교합니다. `KernelMMIOFailure`는 별칭, 동일 값 쓰기, 중복 커밋, 전원, 매핑 해제와 소유자 소멸을 검사합니다. 사용 불가 플랫폼은 명시적으로 건너뜁니다. 래퍼의 합류는 동시 호출을 증명할 뿐 하드웨어의 동시 명령 완료를 증명하지 않습니다. ARM64 KVM/WHP에는 해당 호스트가 필요합니다.

```bash
cmake --build build-cpu --target NeverDParallelExecutionTests NeverDMMIOAtomicTests NeverDRunControlTests --parallel 4
ctest --test-dir build-cpu/unittests/emulation -L '^NeverD(ParallelExecution|MMIOAtomic|RunControl)Tests$' --output-on-failure
```

## Linux 프로세스 프로필 테스트

[독립 프로세스 테스트](process-emulation.md#검증)는 실제 x64/AArch64 ELF fixture를 빌드합니다. `NeverDLinuxProcessTests`는 시작, 프로그램 헤더 정책, 서비스 이어달리기, 바이너리 출력, 게스트 fault, 자원 중지를 확인합니다. `NeverDProcessPublicTests`는 분석 이미지를 바꾸지 않고 C API/CLI를 확인합니다. `NeverDExecutionSessionTests`는 메모리/예산을 공유하는 CPU 두 개와 요청/fault exactly-once 소비를 검사합니다. `NeverDX64MemoryUpdateTests`는 메모리 산술, SETcc, BT, XMM/MXCSR, 쓰기 observer, REP 경계, 준비된 장치 읽기를 검사합니다. `DriverBackendParityTests.cpp`는 원본/재배치 WDK fixture를 실행하고 관찰 가능한 전체 보고서를 Unicorn과 비교합니다. fixture/backend가 없으면 명시적으로 skip합니다.

`LinuxStartupTests.cpp`는 구성된 모든 전송에서 컴파일한 x64/AArch64 fixture의 C 라이브러리 시작을 실행합니다. 선언된 표준 입력 파이프와 그 상태, 리소스 제한, 난수 바이트, robust 목록, 부재로 선언된 rseq, 측정한 분기 모델을 따르는 CPUID 공급업체를 확인합니다. 파일 매핑 사례는 `linux_files`의 파일을 `pread64`로 읽고, 파일 끝을 넘는 범위를 private로 매핑하고, `MAP_FIXED`로 한 페이지를 대체하며, 파이프, 출력 스트림, 잘못된 설명자, 정렬되지 않은 오프셋, 최소 주소 미만과 사용자 범위 밖의 고정 주소, 최대 파일 오프셋을 넘는 오프셋의 오류를 검사합니다. 파일 끝 이후의 페이지에 접근하면 폴트가 나야 합니다. 호스트에 x86-64 glibc가 있으면, 그에 맞춰 빌드한 지연 바인딩 프로그램이 상태와 함께 `linux_files` 파일로 제공한 호스트 자체의 `ld.so`와 `libc.so.6`을 통해 실행되어 표준 입력을 읽고, `ptrace(PTRACE_TRACEME)`가 추적되지 않는 프로그램처럼 응답하는지 확인합니다. `LinuxMemory.Fixed*`는 고정 주소의 오류 순서와, 대체가 대체하는 페이지를 예산에서 빼고 거부될 때 그 페이지를 유지하는지 검사합니다. interpreter fixture는 독립 `ET_DYN` interpreter와 그것을 지정하는 프로그램을 짝지으며, 프로그램은 위치 독립과 고정 주소 두 방식으로 링크합니다. interpreter는 `AT_BASE`가 자신의 기준 주소이고 `AT_PHDR`와 `AT_ENTRY`가 프로그램을 가리키는지 확인한 뒤 기준 주소를 보고하고 프로그램으로 들어가며, 프로그램은 자신의 보조 벡터를 다시 확인합니다. interpreter가 없거나, 다른 아키텍처의 것이거나, 자체 `PT_INTERP`가 있거나, 고정 주소 실행 파일이면 거부됩니다. 원시 `ptrace` 모드는 `PTRACE_TRACEME`가 한 번만 성공하고, 다른 요청은 중지하며, 추적되는 태스크의 시그널은 중지하고, SIGKILL은 여전히 종료시키는지 확인합니다. 원시 `futex` 모드는 호스트 커널이 내는 wake와 wait 오류를 확인한 뒤, 아무것도 깨울 수 없는 wait가 중지하는지 확인합니다. 원시 `uname` 모드는 시스템 이름과 머신 이름으로 채운 선언된 식별 정보를 읽고, 선언이 없으면 중지합니다. 상대 이름 모드는 선언한 작업 디렉터리에서 `.`와 `..`를 포함한 이름을 열고, 단순한 이름의 상태와 링크를 읽으며, 작업 디렉터리가 없으면 중지합니다. 타이머 모드는 원시 `clock_nanosleep`, `getitimer`, `setitimer`와 x64 `alarm`을 선언된 monotonic 클록으로 확인하고, 중지 모드는 만료될 타이머, CPU 시간 타이머, 절대 시각 대기를 다룹니다.

checked x64는 마스크된 legacy `ADD`, `SUB`, `MUL`, `DIV`, `SQRT`, `MIN`, `MAX`의 `SS`, `SD`, `PS`, `PD` 형식도 허용합니다. `X64SSEInstructions.def`가 operand 너비, 정렬, 허용 규칙을 관리합니다. `MaskedSSEArithmeticMatchesIndependentHostExecution`은 독립 host CPU oracle로 register/RAM 형식, 네 반올림 모드, FTZ, signed zero, subnormal, NaN을 검증하며, `SSEMemoryObserverStopsBeforeResultAndStatusChanges`는 효과 반영 전 중단을 검증합니다. 마스크되지 않은 예외, x87, AVX는 허용하지 않습니다.

`X64PackedIntegerTests.cpp`는 `X64PackedIntegerCases.def`의 독립 인코딩과 180개 고정 벡터 결과를 네이티브 x64 컴파일러 intrinsic과 별도로 대조합니다. 레지스터 및 페이지 끝의 RAM 별칭 사례는 다른 XMM, 정수 센티널, FLAGS, MXCSR과 소스 바이트를 보존합니다. 관찰자 중지·실패와 복구 가능한 읽기 결함은 상태를 보존하며 복구 후 한 번 재시도합니다. 비정렬은 `#GP(0)`를 발생시키며 MMX, LOCK 및 MMIO는 계속 콜백 전에 거부합니다. 네이티브 CI에서 WHP의 두 권한 수준을 필수로 실행합니다.

`X64PackedShiftTests.cpp`와 독립 `X64PackedShiftCases.def`는 즉시 횟수 16개와 가변 횟수 21개에서 열 종류의 시프트를 독립 스칼라 계산 및 네이티브 SSE2 intrinsic과 대조합니다. 횟수/대상 별칭, 상위 비트 무시, 정렬, 관찰자, 복구 가능한 결함, 장치 거부를 검증합니다. `X64VectorTestSupport.h`는 패킹 산술 테스트와 레지스터 및 RAM 검증을 공유합니다. 네이티브 CI에서 WHP의 두 권한 모드를 필수로 실행합니다.

`X64VectorMaskTests.cpp`는 독립적인 원시 인코딩을 스칼라 비트 추출 및 네이티브 SSE intrinsic과 비교하며 모든 원본 비트와 16 GPR × 16 XMM 조합을 두 REX.W 값으로 검사합니다. 전체 공개 레지스터 스냅샷, RAM 및 데이터 관찰자로 0 확장과 상태 보존을 검증합니다. 명령 중지, 콜백 실패 및 미지원 형식은 부수 효과를 반영하지 않아야 합니다. KVM/WHP 네이티브 검증은 두 권한 모드를 모두 요구합니다.

`X64ShuffleTests.cpp`는 `X64ShuffleCases.def`의 독립 인코딩을 사용하고 스칼라 레인 선택을 네이티브 intrinsic과 비교합니다. 전체 256개 제어 값, 레지스터와 자기 원본, 페이지 끝의 별칭 메모리, 모든 XMM 레지스터 쌍, 전체 공개 CPU 상태와 RAM, 관찰 콜백 중지·예외, 권한, 정렬 오류와 재시도를 검사합니다. MMX, VEX/EVEX, LOCK, 장치 피연산자는 부작용 없이 거부해야 합니다. 네이티브 KVM/WHP 검증은 두 권한 수준의 모든 사례를 요구하며 사용할 수 없는 호스트/ISA 조합은 명시적으로 건너뜁니다. `UNPCKLPS`, `UNPCKHPS`, `UNPCKLPD`, `UNPCKHPD`는 같은 상태·오류 검사 및 독립 스칼라·네이티브 대조를 사용합니다. 메모리 원본과 모든 XMM 대상의 조합도 검사합니다.

`X64PartialMoveTests.cpp`와 `X64PartialMoveCases.def`는 독립적인 스칼라/네이티브 로드·스토어 기준값, XMM 16개, NaN·비정규 수의 원시 비트를 검증합니다. 비정렬 접근, 별칭, 페이지 경계 오류, 권한 복구, 관찰자 중단·실패와 재시도에서 전체 CPU 상태와 RAM 두 페이지를 비교합니다. 페이지 끝 피연산자는 8바이트만 필요하고 저장에는 읽기 권한이 필요 없습니다. 레지스터 별칭, 거부 형식, 장치 콜백도 따로 검사하며 양쪽 권한 수준의 네이티브 KVM/WHP 사례는 필수입니다.

`X64IntegerFloatTests.cpp`는 독립적인 `X64IntegerFloatCases.def` 인코딩, `APFloat` 기대값, FP 상태를 저장·복원하는 네이티브 명령을 사용합니다. 두 정수 너비, 네 반올림 모드, 누적 정밀도 상태, FTZ, 모든 GPR/XMM 쌍과 전체 CPU/RAM 보존을 검사합니다. 비정렬·페이지 경계·페이지 끝 소스, 권한 복구, 관찰자 중단·실패와 재시도에서 정확한 범위를 확인합니다. 양쪽 권한 수준의 네이티브 KVM/WHP 사례는 필수입니다.

`X64FloatIntegerTests.cpp`는 독립적인 `X64FloatIntegerCases.def` 인코딩, `APFloat`, 네이티브 레지스터·메모리 명령으로 반올림과 버림 변환을 검사합니다. 두 정수 너비에서 부호 경계, 중간값, NaN, 무한대, 비정규 수, 모든 반올림 모드, 누적 상태, FTZ를 다룹니다. 모든 GPR/XMM 쌍, 전체 CPU/RAM 상태, 정확한 페이지 끝 읽기, 복구 가능한 페이지 경계 오류, 관찰자 취소·재시도를 검사합니다. 두 권한 수준의 네이티브 KVM/WHP 결과는 필수입니다.

`X64SSEComparisonTests.cpp`는 독립적인 `X64SSEComparisonCases.def` 인코딩, `APFloat` 순서, 호스트 FLAGS와 FP 상태를 저장·복원하는 네이티브 명령을 사용합니다. 21개 원시 입력의 모든 쌍으로 NaN·비정규 우선순위, 0, 무한대, 인접값을 검사합니다. 모든 XMM 쌍과 별칭, 누적 MXCSR, 반올림 독립성, DF 보존, 전체 CPU/RAM 상태, 정확한 페이지 끝·경계 읽기, 관찰자 취소·재시도를 확인합니다. 두 권한 수준의 네이티브 KVM/WHP 결과는 필수입니다.

`X64SSEPredicateTests.cpp`는 `X64SSEPredicateCases.def`의 독립 조건, `X64SSEComparisonCases.def`의 공유 원시 입력, `APFloat` 순서와 원본 네이티브 명령을 사용합니다. 모든 입력 쌍, 혼합 레인의 예외 우선순위, 스칼라 상위 레인, XMM 별칭, 전체 CPU/RAM 상태, 페이지 끝·경계 읽기, 정렬 우선순위와 관찰자·결함 재시도를 검사합니다. 직접 Capstone 검사는 모든 제어 바이트, 두 구문, 두 디코딩 API와 32/64비트 모드를 다룹니다. 두 권한 수준의 네이티브 KVM/WHP 결과는 필수이며 예약 제어값, VEX/EVEX, 장치 피연산자는 제외됩니다. 값 행렬은 명령과 비교 조건별로, 반올림·제어 행렬은 명령별로 나눕니다. `NativeCPUTests.def`는 기존의 모든 조합을 필수로 유지하며 게스트 제한과 CTest의 15초 제한은 바뀌지 않습니다. 컴파일 시 각 명령·조건 조합이 정확히 한 번 나타나는지 검사합니다.

`X64SSEPrecisionTests.cpp`는 독립적인 `X64SSEPrecisionCases.def` 인코딩, `APFloat` 정밀도 반올림과 원본 네이티브 명령을 결합합니다. 범위 검사는 제한 없는 지수로 반올림하며, 유한값으로 향하는 오버플로와 정규값으로 반올림되는 작은 결과도 다룹니다. 양 부호, NaN 페이로드, 모든 반올림/FTZ/누적 상태, 패킹 레인 집계, XMM 별칭, 전체 CPU/RAM 상태, 정확한 소스 폭, 정렬 우선순위, 페이지 결함, 관찰자 취소·재시도를 검사합니다. 두 권한 수준의 KVM/WHP 사례는 필수입니다.

`X64PackedFloatTests.cpp`는 독립적인 `X64PackedFloatCases.def` 인코딩, 부호 있는 `APFloat` 기댓값과 원본 네이티브 명령을 사용합니다. 모든 입력 쌍, 정수 경계, 정밀도 중간값, 반올림, 누적 상태와 FTZ를 검사합니다. 두 권한 수준에서 별칭, 모든 XMM 쌍, 전체 CPU/RAM, m64의 모든 페이지 분할, 정확한 페이지 끝, 정렬 우선순위와 관찰자·결함 재시도를 확인합니다. 모든 KVM/WHP 사례가 필수입니다.

`X64PackedFloatIntegerTests.cpp`는 독립적인 `X64PackedFloatIntegerCases.def` 인코딩, 공유 `X64FloatIntegerCases.def` 입력, `APFloat`/`APSInt`와 원본 네이티브 명령을 결합합니다. 43개 원시 입력의 모든 쌍은 signed32 경계, 중간값의 인접 값, NaN, 무한대와 비정규 수를 다룹니다. 별도 행렬은 각 레인의 정확·비정확·무효·비정규 입력을 독립적으로 바꿉니다. 모든 반올림/FTZ/누적 설정, XMM 별칭, 전체 CPU/RAM, 정렬된 페이지 끝, 정렬 우선순위와 관찰자·결함 재시도를 검사합니다. 두 권한의 KVM/WHP는 필수입니다.

`DAZBackends`는 비교, 조건식, 스칼라 정수/부동소수점, 패킹된 정수/부동소수점 및 정밀도 변환 행렬에 DAZ 활성화 검증을 추가합니다. `X64DAZTestSupport.h`는 독립적인 `APFloat` 입력 정규화를 제공하고 네이티브 기준 명령 실행 전에 호스트의 `MXCSR_MASK`를 확인합니다. 부호 있는 0, 비정규 수, NaN, 혼합 레인, 모든 반올림 모드, FTZ 및 누적 상태를 비교하면서 원본 바이트, 관련 없는 레지스터, FLAGS와 전체 RAM의 보존을 확인합니다. 레지스터, 별칭 및 페이지 경계 피연산자는 기존 접근 관찰 검사를 유지합니다. KVM/WHP는 두 권한 수준의 모든 DAZ 사례와 17개 원본 호스트 명령 기준 사례를 필수로 요구하며, 이식 가능한 실행에서는 지원되지 않는 호스트를 명시적으로 건너뜁니다. 기존 DAZ 비활성화 사례와 시간 제한을 유지합니다.

`X64AlignmentTests.cpp`는 허용된 aligned SSE 명령의 비정렬 피연산자가 데이터 관찰자, 권한 검사 또는 장치 콜백 전에 복구 가능하거나 종료되는 `#GP(0)`를 보고하는지 검증합니다. 오류는 공개 x64 레지스터 전체, PC와 RAM을 보존합니다. 주소 폭에 따른 순환 후 FS/GS 기준 주소를 더하고, 주소를 고치면 원래 명령을 재시도합니다. 직접 KVM/WHP 머신 테스트가 하드웨어 경계를 독립적으로 검증합니다. Windows ring3는 분류된 `operand_alignment` 오류를 전달하며, 다른 원인의 `#GP`는 아직 지원하지 않습니다.

`X64SIMDExceptionTests.cpp`는 checked 허용 판정을 우회하여 두 권한 수준에서 KVM/WHP의 네이티브 `#XM` 전달을 검증합니다. `X64SIMDExceptionCases.def`의 원본 사례 여덟 개는 정확한 미소 결과와 지수를 제한하지 않을 때 정밀도가 정확한 오버플로를 포함해 여섯 예외 유형을 다룹니다. 레지스터 및 RAM 형식은 지정된 MXCSR 상태를 제외하고 오류 시 전체 GPR, XMM, x87, FLAGS, FS/GS와 게스트 메모리를 보존합니다. 예외를 마스킹한 뒤 원래 명령을 재시도하며, 누적 상태를 유지한 채 피연산자를 수정해 이전 플래그가 예외를 다시 일으키지 않는지 확인합니다. 공개 checked 및 드라이버 계약도 원래 오류와 재시도 사례를 실행합니다. `WindowsSIMDExecutionTests.cpp`는 실제 네이티브 오류, 게스트 VEH/VCH 명령과 건너뛰기·마스크 후 재시도·피연산자 수정 후 계속 실행을 검증하며, 진입 제어 상태와 저장 컨텍스트를 별도로 확인합니다. 시작 반례는 누락된 오류, 잘못된 벡터와 변경된 목적지를 거부하고 기능을 게시하지 않습니다.

`check_windows_simd.py`는 `WindowsSIMDCases.def`와 스칼라 사례 목록으로 독립적인 자체 Windows x64 실행 파일을 빌드합니다. 6,144개 관측은 레지스터/RAM 피연산자, 모든 예외 마스크 조합, 모두 지우거나 설정한 고정 상태 플래그와 세 경로(건너뛰기, 마스크 후 재시도, 마스크를 유지하며 피연산자 수정 후 재시도)를 다룹니다. 어셈블리 진입점은 저장된 `CONTEXT`와 별도로 실제 VEH/VCH MXCSR 및 x87 제어 상태를 기록합니다. 호스트 상태를 복원하기 전에 정확한 오류 PC, 상태 보존, 수정된 컨텍스트와 재시도 결과를 검증하고 CI는 원시 기록과 소스 해시를 보존합니다. `--build-only`는 컴파일 증거일 뿐입니다. 이 관측은 checked 실행의 마스킹되지 않은 SIMD를 활성화하거나 ARM64 네이티브 실행을 입증하지 않습니다.

`WindowsSIMDStatusCases.def`는 네이티브 Windows에서 관측한 63개 비어 있지 않은 활성 상태 조합을 고정합니다. `WindowsSIMDMappingTests.cpp`는 정확한 코드와 매개변수, 일관되지 않은 오류 및 잘못된 제어 값의 거부를 검증하며 오류 경계를 주입하여 예외 레코드, CONTEXT의 두 제어 값과 마스킹 후 계속 실행을 확인합니다. Windows CI의 자체 프로그램은 고정된 결과를 독립적으로 검증합니다. 주입 테스트는 Unicorn의 예외 전달을 입증하거나 checked 실행의 마스킹되지 않은 SIMD를 활성화하지 않습니다.

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
```

사용할 수 없는 백엔드는 명시적으로 skip합니다. 교차 컴파일과 Unicorn ARM64는 native KVM/WHP 증거가 아닙니다.

## 드라이버 에뮬레이션 검사

`NEVERD_ENABLE_DRIVER_EMULATION=ON`과 `BUILD_TESTING=ON`을 함께 활성화하면 전용 실행 스위트와 공유 C API/CLI 검사를 빌드할 수 있습니다.

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

fixture는 게스트 초기화, 성공/실패 반환, 미지원 동작, 메모리 오류, 엄격한 시나리오 파싱, 제한된 실행을 검증합니다. 또한 create, 전송, cleanup, close, unload를 거치며 동기 buffered/direct I/O, READ/WRITE, 독립적인 파일 수명, MDL 권한, 동적 export 해석, 게스트 가변 인수와 구조화된 CPU 오류를 검증합니다. JSON과 프로세스 종료 코드를 확인하려면 [`emulate-driver` CLI](driver-emulation.md)를 사용하세요. 프로덕션 빌드는 `BUILD_TESTING=OFF`에서도 이 기능을 활성화할 수 있으며, `libneverd`가 테스트 전용 Unicorn 구성에 의존해서는 안 됩니다.

추가 테스트는 드라이버 소유 비페이지 풀 MDL, 설명자와 버퍼의 독립적인 수명, 레지스트리 조회 레이아웃과 짧은 버퍼, 핸들 권한, 삭제와 누수, 출력 없는 IOCTL의 전체 64비트 `information_hex`를 검증합니다. 실제 샘플 검증에는 Zero의 동기 직접 읽기·쓰기와 통계 조회도 포함됩니다.

백엔드 테스트는 전체 CPU 컨텍스트(레지스터, 플래그, SIMD, FPU, CR8), 공유 메모리와 외부/장애 컨텍스트 거부를 검증합니다. 컴파일된 `driver_dispatcher.c`는 실제 DPC·작업 항목 콜백, 타이머 경계, 알림/동기화 이벤트와 타이머, 사유 `Executive`의 비경고 `KernelMode` 대기, 시간 초과/지연, 여러 차단 스택, 설정 직후 재설정해도 유지되는 깨우기, 콜백 인수와 잘못된 IRQL/수명을 검증합니다. 작업 항목의 보류/완료, 큐, 정체와 공유 예산 검증도 유지합니다. 이는 문서화된 부분집합의 증거이며 완전한 Windows 비동기 지원은 아닙니다.

`DriverThreadPriorityTests.cpp`는 원본 컴파일 드라이버 `driver_thread_priority.c`를 명시적 Unicorn/KVM/WHP의 driver 및 checked 계약으로 실행하여 대기/준비 스레드의 우선순위 변경, 할당량 내 이벤트/타이머 깨움, 동순위 순환, DISPATCH_LEVEL 차단과 낮은 우선순위 기아 중의 타이머 진행을 확인합니다. 두 카운터 루프 실행을 비교하여 남은 할당량이 정확히 유지됨을 검증합니다. 모델 테스트는 부호 있는 ABI, 실패 시 상태 유지, 종료된 객체 참조, 중첩 식별자 및 독립 콜백의 스택 재사용을 다룹니다. 네이티브 사례는 `NativeDriverTests.def`에서 필수이며 로컬에서 사용할 수 없는 백엔드는 명시적으로 건너뜁니다.

`DriverMutexThreadTests.cpp`는 `driver_seh_mutex.def`의 원본 WDK 모드 네 가지를 실행합니다. SEH 필터의 재귀 획득, 필터 또는 예외 finally가 획득한 소유권 유지, 다른 시스템 스레드의 mutex 해제 후 차단된 필터 재개를 검증합니다. Unicorn/KVM/WHP의 driver 및 checked 계약에서 일반/활성 CFG 이미지, 기본/재배치 주소, 협력식 및 1/17 명령 시간 할당량을 다룹니다. 모델 테스트는 중첩 스택 폐기 후 APC 비활성화, 다른 스레드의 해제 거부, 가장 바깥쪽 반환 검사도 확인합니다. KVM/WHP 사례는 `NativeDriverTests.def`의 필수 항목입니다.

`KernelWaitSetTests.cpp`는 Unicorn 없이 16개 모델 사례로 부분 `WaitAll`, 첫 준비 객체 `WaitAny`, 저장된 인덱스, 시간 초과 정리, 잘못된 후속 객체／저장소, 64개 경계, IRQL, 종료 스레드 보존과 동기화 타이머 두 개를 검증합니다. `DriverMultipleWaitTests.cpp`는 `driver_wdm_multiple_wait.c`와 `DriverMultipleWaitCases.def`의 독자적인 WDK 모드 7개를 Unicorn/KVM/WHP, 두 드라이버 계약, 일반／CFG 이미지, 재배치와 협력식／1／17 명령 퀀텀에서 실행합니다. 모델／네이티브 결과 30개는 `NativeDriverTests.def`의 필수 항목입니다. 회귀 테스트는 성공 또는 시간 초과 뒤의 중복 완료, 저장 상태 변경, 지연 대기의 중복 완료도 검증합니다.

`KernelMultipleWait.DispatcherScalarParametersIgnoreUpperRegisterBits`는 상위 비트 오염, 부호 경계, 오버플로와 객체 상태 보존을 검사합니다. `DriverMultipleWaitCases.def`의 naked 꼬리 호출 래퍼는 `driver_wdm_multiple_wait.c`의 실제 WDK 가져오기를 통해 같은 유효 ABI 호출을 실행하며 활성 CFG, 재배치와 명령 단위 선점을 포함합니다.

`driver_context_limits.c`: API IRQL 상한은 `KernelAPIIRQL.def`에 정의되며 인수별 제한은 담당 모델이 검사합니다. DPC는 레지스트리 API나 페이징 풀 할당·해제·접근을 사용할 수 없습니다. Unicode `DbgPrint` 변환은 `PASSIVE_LEVEL`이 필요하며 지원되는 ANSI 출력과 비페이징 작업은 `DISPATCH_LEVEL`에서 사용할 수 있습니다. 콜백 스택에는 경계가 있어 이탈한 스택 포인터가 다른 차단 작업자의 스택을 침범할 수 없습니다. 장치 확장의 활성 타이머는 조기 장치 회수를 막습니다. 일반 IRQL 전환을 제공하는 기능은 아닙니다.

`KernelDeviceStackTests.cpp`는 소유/연결 관계의 독립성, 최상단 선택, 실패 원자성, 스택 용량, 불투명 필드, 핸들 수, 분리·삭제를 넘는 작업 항목/요청 유지, 파일과 디스패치 대상의 차이를 검사합니다. 원본 `driver_wdm_stack.c`는 실제 WDK 헤더와 인라인 Copy/Skip/SetCompletion을 사용하며 일반/활성 CFG 이미지는 선택적 `NEVERD_WDM_STACK_FIXTURE`/`NEVERD_WDM_STACK_CFG_FIXTURE`로 지정합니다. `DriverWDMStackTests.cpp`는 재배치, 실제 하위 상태, 완료 순서/조건, 지연 pending 전달, 작업자/DPC, 대기, `STATUS_MORE_PROCESSING_REQUIRED`, 직접 MDL 유지, 중첩 완료, 잘못된 커서/제어를 검증합니다. `DriverScenarioPublicTests.cpp`는 구성된 CFG 이미지를 포함해 C API/CLI 전달과 C API 유지/중첩 완료를 검사합니다. 산출물이 없으면 명시적으로 건너뛰며 Linux 근거는 동일 드라이버 스택 범위만 입증합니다. PDO/PnP/전원 지원을 뜻하지 않습니다. `KernelIRPStackTests.cpp`는 개수 기반 커서, 전체 인라인 Copy 범위, 소비된 위치 지우기, 상태/pending 전달, MPR 및 중첩 완료, continuation 소유자, 보존 경로를 검사합니다. 실제 READ/WRITE와 파일 수명 주기도 인라인 Copy로 검증합니다.

`DriverPnpScenarioTests.cpp`는 JSON/네이티브 검증 일치, 필수 초기 사실, ID/개수 제한, 필드 조합, 최종 버스 상태, nullable 관측 보고서를 검증합니다. `KernelPnpDeviceTests.cpp`, `KernelPnpRequestTests.cpp`, `KernelPnpCompletionTests.cpp`는 제공자 소유권, AddDevice 성공/실패/누수, 초기 IRP, 파일 허용, 상태 롤백, 지연 완료, MPR/중첩/대기 continuation, 실패 원자성을 검증합니다. 원본 실제 WDK `driver_wdm_pnp.c`는 선택적 `NEVERD_WDM_PNP_FIXTURE`/`NEVERD_WDM_PNP_CFG_FIXTURE`를 사용합니다. `DriverWDMPnpTests.cpp`는 일반/활성 CFG 재배치 이미지에서 AddDevice, 파일 I/O, 순서 있는 제거, 지연 시작/제거, 시작/query 실패, 누수 유무에 따른 AddDevice 실패를 실행합니다. 산출물 누락은 명시적으로 건너뜁니다. 실행 근거는 Linux에 한정되며 문서화한 리소스 없는 PnP 부분집합만 입증합니다. `DriverScenarioPublicTests.cpp`는 일반/활성 CFG 이미지의 7개 요청 지연 PnP 보고서를 C API와 CLI로도 검증합니다.

V9 schema 테스트는 여덟 부 기능 이름의 왕복과 공유 최종 상태 검증을 확인하고 QueryStop 0x119를 이미지 로딩 전에 거부합니다. 확장 모델/실제 픽스처는 query-stop 롤백, cancel-stop, 중지/재시작, 갑작스러운 제거, 정확한 성공 상태, 중지/제거 대기 소프트웨어 I/O, 제거 후 게스트 거부, 장치 식별자와 혼합 AddDevice 결과를 검증합니다. `DriverScenarioPublicTests.cpp`는 일반/활성 CFG 픽스처에서 16개 요청을 C API 및 CLI로 실행해 소프트웨어 IOCTL 성공 바이트, 제거 후 게스트 실패, 최종 cleanup/close/remove를 보존합니다. 공개 실행은 순차적이므로 현재 생산자가 없는 보류 IRP를 나중 start/cleanup 요청으로 해제할 수 없습니다. Remove 종료 조건은 프로필 경계이며 일반 Windows I/O 허용 정책이 아닙니다. 근거는 Linux에 한정됩니다.

`KernelRemoveLocksTests.cpp`는 독립 소유권, NULL/중복 Tag, retail/DBG 크기, 즉시/지연 drain, 실패한 획득의 의무, 원자성, 용량 및 퇴역을 검증합니다. `KernelRemoveLockBridgeTests.cpp`는 연결 전 초기화, 확장부 범위, 불투명 영역, IRQL 및 위험한 Delete/Detach의 변경 전 거부를 검사합니다. 실제 `driver_wdm_remove_lock.c`의 retail/DBG와 일반/active-CFG4종은 `NEVERD_WDM_REMOVE_LOCK_FIXTURE`, `NEVERD_WDM_REMOVE_LOCK_CFG_FIXTURE`, `NEVERD_WDM_REMOVE_LOCK_DBG_FIXTURE`, `NEVERD_WDM_REMOVE_LOCK_DBG_CFG_FIXTURE`로 지정합니다. `DriverWDMRemoveLockTests.cpp`는 패킷 퇴역 후 release, drain 이후 버스 완료, 콜백 반환 전 준비, 워커 대기 및 깨끗한 AddDevice 실패를 확인합니다. C API/CLI는 기존 PnP 스키마로 수신/완료/최종 제거를 구분합니다. 산출물 부재는 명시적으로 건너뛰며 Linux 증거는 완전한 Driver Verifier나 일반 동시 drain을 의미하지 않습니다.

`DriverPowerScenarioTests.cpp`는 필수 전원 사실, JSON/네이티브 일치, 불투명32비트 context, FIFO 제한 및 독립 자식 보고를 검증합니다. `KernelPowerRequestTests.cpp`와 `KernelPowerCompletionTests.cpp`는 패킷 배치, 경로 플래그, 수명과 알림 상태 구분, FIFO 매칭, 최종 콜백 소유권, MPR, 대기 및 해제 경계를 검사합니다. 정품 WDK의 자체 `driver_wdm_power.c`는 선택적 `NEVERD_WDM_POWER_FIXTURE`/`NEVERD_WDM_POWER_CFG_FIXTURE`를 사용합니다. `DriverWDMPowerTests.cpp`는 일반/active-CFG 재배치, 직접/중첩 Query/Set, 독립 지연 완료, S0가 D0보다 먼저 완료되는 순서, 대기를 넘는5인수 스냅샷, 워커 출처 자식, null 콜백, query 거부, PDO별 초기값/FIFO 및 누락 사실 실패를 확인합니다. `DriverScenarioPublicTests.cpp`는 잘못된 입력 사전 검사와 C API/CLI의6시나리오/3자식 절전·복귀를 추가합니다. 산출물이 없으면 명시적으로 건너뛰며 Linux 실행 증거는 문서화된 페이지 가능·리소스 없는 전원 부분집합에 한정됩니다.

`KernelUsbIdleTests.cpp`는 소유권·D2·대여·첫 원인, `KernelUsbIdleBridgeTests.cpp`／`KernelUsbIdleReceiptTests.cpp`는 실제 IRP·취소·복합 용량·수신/완료 순서, `DriverUsbIdleScenarioTests.cpp`는 입력과 보고를 검증합니다. `DriverWdmUsbIdleTests.cpp`는 실제 `driver_wdm_usb_idle.c`와 `NEVERD_WDM_USB_IDLE_FIXTURE`／`NEVERD_WDM_USB_IDLE_CFG_FIXTURE`로 idle, D0/D3, 취소, 깨우기, 재등록/재시작, 독립/복합 기능 및 PDO/FDO 경로를 검사합니다. `DriverWdmUsbIdlePublicTests.cpp`의 [USB 시나리오](../examples/driver-wdm-usb-idle-scenario.json)는 C API/CLI, 일반/active-CFG, 선호/재배치를 다루며 아티팩트가 없으면 명시적으로 건너뜁니다. 실행 증거는 Linux만 해당하며 KMDF USB 지원을 뜻하지 않습니다.

`KernelFrameworkUsbIdleTests.cpp`, `KernelFrameworkUsbIdleStorageTests.cpp`, `KernelFrameworkUsbIdleBridgeTests.cpp`는 정책·실제 저장·형식화된 스케줄링을 검사합니다. 실제 `driver_kmdf_usb_idle.c`는 USB idle IRP를 직접 보내지 않습니다. `DriverKMDFUsbIdleTests.cpp`는 허가 없음, 관리 I/O와 지연 D2/D0, 콜백 전/중 StopIdle, arm 실패, Maximum 능력, 원격 깨우기와 복합 구성원을 검사합니다. `DriverKMDFUsbIdlePublicTests.cpp`는 [KMDF USB 시나리오](../examples/driver-kmdf-usb-idle-scenario.json)를 `NEVERD_KMDF_USB_IDLE_FIXTURE`／`NEVERD_KMDF_USB_IDLE_CFG_FIXTURE`로 C API/CLI, 일반/active-CFG, 선호/재배치 실행합니다. 누락은 명시적으로 건너뛰며 실행 증거는 Linux뿐입니다. 모델 테스트는 wake-arm 콜백 성공 후 할당이 고갈되어도 실제 disarm과 WAIT_WAKE 취소를 수행하고 D2 응답을 소비하지 않는지 확인합니다.

`DriverKMDFUsbPoFxTests.cpp`는 초기 SystemManaged／WithHint, 별도 PoFx／USB 허가, D0 취소, 지연 D2／D0와 실제 worker F0 응답, StopIdle, READ 이전 깨우기 복구, arm 실패, 제거와 재시작을 검사합니다. `DriverKMDFUsbPoFxPublicTests.cpp`는 [USB PoFx 시나리오](../examples/driver-kmdf-usb-pofx-scenario.json)를 C API／CLI, 두 모드, 일반／active-CFG, 기본／재배치에서 실행합니다. `DriverKMDFUsbIdleTests.cpp`는 전달 회귀를 보존하고 직접 READ의 D0Entry 이후 전달을 확인합니다. `KernelFrameworkRequestTests.cpp`는 매핑, caller-context 소유권, 수동／중지 큐와 IRQL을 검사합니다. 할당 고갈과 독립 게이트는 모델 브리지 테스트가 증명하며 실제 fixture는 arena를 고갈시키지 않습니다. 누락 fixture는 명시적으로 건너뛰고 실행 증거는 Linux뿐입니다. `KernelFrameworkUsbPoFxBridge.RemovalPowerUpFailureAcknowledgesRequiredWithoutReleasingIdleWait`는 RemovePending 중 실제 D0Entry 실패를 따로 검사합니다. 정확한 Required 응답과 quiesce로 F0／ActiveCondition 없이 정리하며 일반 SET_POWER 실패나 자체 surprise removal 지원을 뜻하지 않습니다.

`KernelPowerCompletionTests.cpp`, `KernelProviderWaitWakeTests.cpp`, `KernelWdmWakeEventTests.cpp`, `DriverWdmWaitWakeTests.cpp`: [네이티브 WAIT_WAKE 시나리오](../examples/driver-wdm-wait-wake-scenario.json)는 실제 WDK `driver_wdm_wait_wake.c`를 `NEVERD_WDM_WAIT_WAKE_FIXTURE`／`NEVERD_WDM_WAIT_WAKE_CFG_FIXTURE`로 실행합니다. START 발행, 인수, 자동 D0 없는 깨우기, 재발행, 취소, MPR, DPC 취소 후 작업자 D0, 정확한 이벤트 캡처 및 독립 공급자를 검사합니다. 일반／active-CFG 및 선호／재배치 주소 실행 증거는 Linux에 한정되고 파일 부재는 명시적으로 건너뜁니다.

`KernelPowerCompletionTests.cpp`는 APC／DPC 승인, 용량 실패의 원자적 재시도, 공급자만 있는 동기／지연 및 콜백 유무, 캡처 경로와 MPR을 검사합니다. 실제 `DriverWdmWaitWakeTests.cpp`는 DPC 취소 콜백의 직접 D0, APC／DPC Query/Set, IRQL／CR8 유지, 호출 반환 후 PASSIVE 실행, 상승 IRQL WAIT_WAKE 거부를 검사합니다. [상승 IRQL 시나리오](../examples/driver-wdm-elevated-power-scenario.json)는 `DriverWdmWaitWakePublicTests.cpp`에서 C API／CLI, 일반／active-CFG, 선호／재배치를 실행하며 증거는 Linux만 해당합니다.

`DriverResourceScenarioTests.cpp`는 JSON／네이티브 명시 사실, 정수 폭, 개수, 물리／레지스터 중첩, 정렬, ID, 빈 뱅크와 설정 직렬화를 검사합니다. `KernelMMIOTests.cpp`, `KernelMMIOFailureTests.cpp`, `KernelResourceBridgeTests.cpp`, `UnicornMMIOTests.cpp`는 뱅크／매핑 소유권, 별칭, 세대, packed 목록 수명, 제공자 시점, 재시작 값 보존, 갑작스러운 제거／전원 접근성, 정확한 CPU／API 트랜잭션과 실패 원자성을 검증합니다. 자체 정품 WDK `driver_wdm_resources.c`는 `NEVERD_WDM_RESOURCE_FIXTURE`／`NEVERD_WDM_RESOURCE_CFG_FIXTURE`를 사용합니다. `DriverWDMResourceTests.cpp`는 실제 스칼라／REP 접근자, 일반／active-CFG 재배치, 하위 구간 별칭, 페이지 끝 매핑, STOP／재시작과 잘못된 접근을 실행합니다. C API／CLI는 이미지 로드 전에 잘못된 사실을 거부하고 동일한14요청 재시작 시나리오에서 유지된 IOCTL 출력과 정확한 map／unmap 횟수를 확인합니다. 공통 [driver-register-bank-scenario.json](../examples/driver-register-bank-scenario.json)에는 이 fixture의 레지스터／IOCTL 프로토콜이 필요합니다. 산출물 누락은 명시적으로 건너뛰며 증거는 Linux에 한정됩니다. 호스트 물리 메모리나 일반 장치 백엔드는 실행하지 않습니다.

`DriverDMAScenarioTests.cpp`는 명시적 기능, 논리 도메인, 바이트／개수／시간 제한, 엄격한 이벤트 방향, 설정／관측 분리를 검증합니다. `KernelPhysicalMemoryTests.cpp`와 `BackendBackingTests.cpp`는 공유 페이지 할당 경계, 고정 참조, CPU 권한 불변, MMIO／재진입 배제, 전체 범위 검증 실패 원자성을 확인하며 `KernelRequestMDLTests.cpp`는 구성된 설명자 별칭이 같은 물리 식별자를 사용하는지 검사합니다. `KernelDMATests.cpp`, `KernelDMABridgeTests.cpp`, `SchedulerDMATests.cpp`는 실제 RAM 바이트, 어댑터 연결 테이블 호출, 인라인／대기 FIFO 소유권, 별개인 콜백／매핑 수명, 페이지 조각, 잘못된 방향, 해제 사전 검증, 독립 PDO 도메인, 세대／전원 실패를 실행합니다. 직접 작성한 실제 WDK fixture `driver_wdm_dma.c`는 `NEVERD_WDM_DMA_FIXTURE`／`NEVERD_WDM_DMA_CFG_FIXTURE`를 사용합니다. `DriverWDMDMATests.cpp`와 C API／CLI는 실제 어댑터 포인터, 공통／SG 저장소, 별도로 설정한 DMA／인터럽트 이벤트를 실행합니다. 공유 [driver-dma-scenario.json](../examples/driver-dma-scenario.json)은 이 fixture 프로토콜이 필요합니다. 산출물이 없으면 명시적으로 건너뜁니다. 실행 증거는 Linux에 한정되며 실제 호스트 DMA, PCI, 일반 장치 엔진을 보장하지 않습니다. `pluginsdk/python/tests/test_driver_dma_integration.py`는 `NEVERD_TEST_LIBNEVERD`, `NEVERD_TEST_WDM_DMA_FIXTURE`, `NEVERD_TEST_WDM_DMA_CFG_FIXTURE`로 기존 소유 JSON 바인딩을 실행하여 바이트, 콜백 순서, 보고된 실패를 검증합니다.

`KernelSEHTests.cpp`는 순수 스택 해제 계획, 범위 순서, 비휘발성 GPR 복원, 제한된 스택 및 명시적 미지원 메타데이터를 검사합니다. `KernelExceptionTests.cpp`는 정확한 API 인수 수, 하위 32비트 상태, 형식화된 예외, IRQL 상한과 변하지 않는 모델／CPU 상태를 확인합니다. 실제 WDK `/GS-` `driver_wdm_seh.c`는 선택적 `NEVERD_WDM_SEH_FIXTURE`／`NEVERD_WDM_SEH_CFG_FIXTURE`를 사용합니다. `DriverWDMSEHTests.cpp`는 일반／활성 CFG／재배치 이미지에서 직접 또는 헬퍼를 통한 예외, 중첩 처리기, 재발생, 실제 필터, 스택 해제 finally, 검색 순서, 안정적인 예외 레코드, 지원하는 CPU 오류의 후속 실행과 전체 CPU 상태 복원을 검사합니다. 중첩 필터와 충돌한 finally는 연결된 논리 스택을 사용하며 관련 없는 CPU 오류는 명시적으로 거부합니다. C API／CLI는 [driver-seh-scenario.json](../examples/driver-seh-scenario.json)을 실행해 null API 결과와 실제 게스트 처리기 메시지를 검증합니다. `pluginsdk/python/tests/test_driver_seh_integration.py`는 `NEVERD_TEST_LIBNEVERD`, `NEVERD_TEST_WDM_SEH_FIXTURE`, `NEVERD_TEST_WDM_SEH_CFG_FIXTURE`를 사용합니다. 외부 이미지가 없으면 명시적으로 건너뛰며 증거는 Linux에 한정되고 사용자 버퍼나 일반 SEH 지원을 입증하지 않습니다.

`KernelDMAChannelTests.cpp`, `KernelDMAChannelBridgeTests.cpp`, 공유 `SchedulerDMATests.cpp`는 혼합 할당 FIFO, 콜백 반환 폭, 순수 수용／해제 검증, 레지스터 재사용, 연속 페이지 조각, 작업 전체 플러시, CurrentIrp 스냅샷과 패킷／MDL／장치 수명을 확인합니다. 직접 작성하고 실제 WDK로 빌드한 `driver_wdm_dma_channel.c`는 선택적 `NEVERD_WDM_DMA_CHANNEL_FIXTURE`／`NEVERD_WDM_DMA_CHANNEL_CFG_FIXTURE`를 사용합니다. `DriverWDMDMAChannelTests.cpp`는 일반／활성 CFG／재배치 드라이버로 실제 MapTransfer 및 FlushAdapterBuffers 호출, 공통／SG／채널 공유 할당량, 명시적 장치 트랜잭션, IRQ/DPC 완료, 순차 작업, 두 PDO와 실패 사례를 실행합니다. C API／CLI는 두 매핑 조각 전체를 가로지르는 단일 트랜잭션을 포함하여 7개 요청의 [driver-dma-channel-scenario.json](../examples/driver-dma-channel-scenario.json)을 실행합니다. `pluginsdk/python/tests/test_driver_dma_channel_integration.py`는 `NEVERD_TEST_LIBNEVERD`, `NEVERD_TEST_WDM_DMA_CHANNEL_FIXTURE`, `NEVERD_TEST_WDM_DMA_CHANNEL_CFG_FIXTURE`로 같은 공개 JSON 인터페이스를 사용합니다. 산출물이 없으면 명시적으로 건너뛰며 Linux 증거는 시스템 DMA 컨트롤러나 임의 HAL 매핑／플러시 패턴의 지원을 입증하지 않습니다.

`DriverInterruptScenarioTests.cpp`는 명시적 raw／변환 설명자, 혼합 및 인터럽트 전용 할당, 엄격한 이벤트 필드／개수, 원본 식별자와 독립 BOOLEAN 관측을 검증합니다. `KernelInterruptsTests.cpp`, `KernelInterruptBridgeTests.cpp`, `SchedulerInterruptTests.cpp`는 독점 튜플 일치, 불투명 토큰, 세대／연결 캡처, 이벤트 수명, 선택한 Ex 필드만 읽기, 같은 잠금과 IRQL 복원, 콜백 소유권, 같은 시각 ISR 우선순위와 변경 전 용량 실패를 검증합니다. `KernelFrameworkRequestTests.cpp`는 호출을 공개하거나 참조를 소비하지 않는 순수 취소 사전 검증 및 일괄 토큰 용량을 확인합니다. 실제 WDK로 빌드하는 자체 fixture `driver_wdm_interrupts.c`는 `NEVERD_WDM_INTERRUPT_FIXTURE` / `NEVERD_WDM_INTERRUPT_CFG_FIXTURE`를 사용합니다. `DriverWDMInterruptTests.cpp`는 일반／active-CFG 재배치, 기존 11인수 ABI, Ex 버전 1／2／4, 실제 ISR→DPC 완료, AL 하위의 FALSE, 동기화／수동 잠금, 독립 PDO, 재시작 세대와 잘못된 하드웨어 사실을 실행합니다. C API／CLI 테스트는 이미지 로드 전에 잘못된 선언을 거부하고 7개 요청의 [driver-interrupt-scenario.json](../examples/driver-interrupt-scenario.json)을 실행해 대기 IOCTL 바이트와 별도 전달 관측을 확인합니다. 이미지 누락은 명시적으로 건너뜁니다. 실행 증거는 Linux에 한정되며 공유／레벨／MSI 인터럽트나 명령어 단위 선점을 입증하지 않습니다.

`DriverGuardTests.cpp`와 네 가지 원본 `driver_guard.c` 변형은 활성/비활성 CFG, 기준 주소 재배치, check/dispatch ABI와 잘못된 대상을 검증합니다. `KernelFrameworkTests.cpp`, `KernelFrameworkControlTests.cpp`, `KernelFrameworkQueueTests.cpp`, `KernelFrameworkRequestTests.cpp`는 바인딩, 실패 시 롤백되는 장치 생성, 큐 라우팅, 논리적 버퍼 길이와 정리 순서와 IRP/컨텍스트 수명을 검증합니다. 원본 `driver_kmdf_lifecycle.c`와 `driver_kmdf_control.c`는 실제 WDK 1.33 헤더로 선택적으로 컴파일하고 진짜 `FxDriverEntry` 라이브러리를 통해 링크합니다. CMake 캐시 경로에서 수명 주기 이미지에는 `NEVERD_KMDF_FIXTURE` / `NEVERD_KMDF_CFG_FIXTURE`를, 일반 및 활성 CFG 제어 장치 이미지에는 `NEVERD_KMDF_CONTROL_FIXTURE` / `NEVERD_KMDF_CONTROL_CFG_FIXTURE`를 지정합니다. 외부 산출물이 없으면 명시적으로 건너뜁니다. `DriverKMDFLifecycleTests.cpp`, `DriverKMDFControlTests.cpp`와 `DriverScenarioPublicTests.cpp`의 C API/CLI 사례는 실제 콜백, 버퍼/직접 I/O, 작업 항목을 통한 대기 요청 완료, 실패 상태, 언로드와 재배치된 CFG 실행을 검증합니다. 실행 증거는 Linux에 한정되며 완전한 KMDF나 PnP/전원 관리 지원을 입증하지 않습니다.

이전 취소 API 테스트는 취소, 중첩 정리와 최종 파괴까지 API 연속 실행을 유지합니다. 이미 취소된 요청에서 Ex는 계속 콜백 없이 취소 상태를 반환합니다. `KernelFrameworkRequestAccessorTests.cpp`와 `KernelRequestMDLTests.cpp`는 공유 64비트 Information, 완료 시 길이 검증, 원래 큐/IRP 식별, NULL WDF 파일 핸들, 유지된 핸들의 getter 결과, 버퍼 MDL 캐시와 첫 방향 ByteCount, 직접 설명자 식별과 지연 매핑, 완료 시 무효화 및 WDM 완료 우회 거부를 검증합니다. 실제 제어 장치 fixture의 L, M, D, C 모드는 일반/활성 CFG 이미지에서 이전 API를 통한 취소, 버퍼 MDL/정보, 직접 READ/WRITE MDL과 완료 후 접근을 실행합니다.

취소 테스트는 전송 요청에만 허용되는 가상 기한과 보고서 필드, 완료 우선 및 이미 취소된 경로, 표시/해제 결과, 큐 등록과 전달 완료 상태의 완료 권한, 콜백 대기와 내부 참조 수명을 검증합니다. 스케줄러 테스트는 DPC/취소/작업 항목 순서, 용량, 식별자 분리와 중단/복원을 독립적으로 검증합니다. WDM 취소는 여전히 명시적 모델 오류입니다.


## 테스트 배치

[오브젝트 검사기 테스트](object-inspector.md#qualification)는 디스크 좌표, 검증된 사본 내보내기, CLI·C API·워커·Qt의 결과 일치를 검증합니다.

`findAndEditInWorkbench`는 필드 찾기, 인라인 편집, 입력 취소를 확인하고, `rightClickEditsThePointedRow`는 마우스 오른쪽 버튼으로 클릭한 행이 편집되는지 확인합니다. `objectInspectorRestoresTheCurrentProject`는 파일을 열기 전이나 여는 도중에 레이아웃을 복원해도 현재 프로젝트가 표시되는지 확인합니다. `objectInspectorFollowsScriptReplacement`는 스크립트를 전환하면 표시 내용이 갱신되고 닫으면 지워지는지 확인합니다.

`add_neverd_unittest`는 GoogleTest 실행 파일 하나를 만들고 발견한 각 사례에 실행
target 이름과 같은 CTest label을 지정합니다.

| 소스 영역 | Target 및 CTest label | 범위 |
|-----------|------------------------|------|
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | 교차 플랫폼 하위 프로세스 호출, quoting, redirect, 종료 코드 |
| `unittests/libc` | `NeverDLibCTests` | 알려진 libc 이름과 분류 |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | 싱크 카탈로그, 신원 우선순위, 인수 사전 필터, 복사 오버플로 헌트, 힙 수명 감사, 필수 PE/ELF/Mach-O × x86-64/AArch64 6셀 매트릭스 |
| `unittests/loader` | `NeverDRawISATests` | 바이너리 파일: 바이트로부터의 명령어 집합 식별(데이터, 테스트 자신의 코드, 2바이트 어긋난 코드, 패밀리별 32비트와 64비트 인코딩, 0으로 시작하는 파일)과 Cortex-M 벡터 테이블. `scripts/validate_isa_model.py --engine build/bin/libneverd.so`는 모델이 본 적 없는 실제 프로그램과 라이브러리 180개를 해시로 내려받아 검사합니다. 네트워크가 필요하며 CTest에 포함되지 않습니다 |
| `unittests/loader/CortexMLoadTests.cpp` | `NeverDCortexMLoadTests` | Cortex-M 이미지: M 프로파일 ELF 이미지는 빌드 속성에 따라 모든 명령어가 Thumb이 된다. 벡터 테이블로 시작하는 바이너리 파일은 옵션 없이 로드되며, 자신의 주소가 가리키는 문자열과 호출 대상이 맞는 위치에 배치되고, 각 핸들러에 이름이 붙으며, 리터럴과 테이블에 담긴 코드 주소가 함수 탐색에 제안된다 |
| `unittests/loader/PEDispatchTableTests.cpp` | `NeverDPEDispatchTableTests` | 최적화되지 않은 i386 코드가 거치는 점프 테이블: 분기 대상을 레지스터에 읽고 다음 명령어가 그 레지스터로 점프하면(인덱스 읽기 또는 테이블 기준 주소를 더한 뒤 읽기) 테이블 슬롯은 디스패치의 분기로 표시되어 함수가 되지 않는다 |
| `unittests/lift` | `NeverDLiftTests` | Decoder/lifter LowIR 모양, IR 단계, loader, relocation, 포맷 fixture, 디컴파일, 대표 patch 흐름 |
| `unittests/lift/core/MedConstantDivisionTests.cpp` | `NeverDMedConstantDivisionTests` | 상수 나눗셈: 역수 곱셈과 시프트, 부호 보정이 모든 피제수에 대해 C의 몫 또는 나머지와 같다는 증명. 모든 8비트·16비트 제수에 대한 LLVM 생성 순서로 검증하고, 근접하지만 틀린 상수는 전수 검사로 확인한다. 또한 이 증명이 다시 쓰거나 그대로 두어야 하는 x86-64 및 RISC-V 코드의 MedIR 형태 |
| `unittests/semantic`의 대부분 파일 | `NeverDSemanticTests` | 명령어, ABI, 제어 흐름, C 표현식, lift/recompile 차등 의미론 |
| `unittests/evm` | `NeverDEVMOpcodeTests`, `NeverDEVMBytecodeTests`, `NeverDEVMLoaderTests`, `NeverDEVMABITests`, `NeverDEVMAnalyzerTests`, `NeverDEVMDecoderPropertyTests`, `NeverDEVMProxyTests`, `NeverDEVMCallTests`, `NeverDEVMSemanticTests`, `NeverDEVMEmitterTests`, `NeverDEVMIntegrationTests` | hardfork metadata, input normalization, ABI/signature ambiguity, CFG/SSA/recovery, decoder boundary 전수 검사와 hostile input, proxy/call fact, interpreter semantics, LLVM/C/Solidity differential execution, public API routing |
| `unittests/sbf` | `NeverDSBFMetadataTests`, `NeverDSBFProgramImageTests`, `NeverDSBFLoaderTests`, `NeverDSBFAnalyzerTests`, `NeverDSBFVerifierTests`, `NeverDSBFISAConformanceTests`, `NeverDSBFAgaveConformanceTests`, `NeverDSBFSemanticTests`, `NeverDSBFEmitterTests`, `NeverDSBFLLVMEmitterTests`, `NeverDSBFLLVMDifferentialTests`, `NeverDSBFSourceDifferentialTests`, `NeverDSBFMalformedCorpusTests`, `NeverDSBFUpstreamConformanceTests`, `NeverDSBFExternalOracleTests`, `NeverDSBFSolanaModelTests`, `NeverDSBFIntegrationTests` | v0-v4 메타데이터와 ELF 레이아웃, 엄격한 verifier/loader 동작, 고정된 ELF 아티팩트 23개, 독립 official oracle, 모든 opcode 가용성, 적대적 입력, CFG/복원, 실행된 LLVM/C/Rust 차분 |
| `PatchFullSubstRTTests.cpp` | `NeverDPatchFullTests` | 네 ISA×세 object 포맷 재작성/난독화 동등성 |
| `unittests/semantic`의 집중 변환 파일 | `NeverDSwitchXformTests`, `NeverDIndCallXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests`, `NeverDAvxUpperXformTests` | 큰 의미론 바이너리에서 분리한 빠른 재링크 probe |
| `unittests/corpus`(submodule) | `NeverDWindowsEHCorpusTests`, `NeverDRustEHCorpusTests`, `NeverDGoEHCorpusTests`, `NeverDCxxItaniumEHCorpusTests`, `NeverDObjCEHCorpusTests`, `NeverDAdaDEHCorpusTests` | pin 된 실제 바이너리 545개에서 읽어내는 예외 및 런타임 metadata. 각 바이너리는 manifest에 복원이 넘어야 할 하한을 선언한다 |

등록의 기준은
[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt),
[`unittests/lift/CMakeLists.txt`](../../unittests/lift/CMakeLists.txt),
[`unittests/semantic/CMakeLists.txt`](../../unittests/semantic/CMakeLists.txt),
[`unittests/evm/CMakeLists.txt`](../../unittests/evm/CMakeLists.txt),
[`unittests/sbf/CMakeLists.txt`](../../unittests/sbf/CMakeLists.txt),
[`unittests/safety/CMakeLists.txt`](../../unittests/safety/CMakeLists.txt)입니다.

### pin 된 바이너리 corpus

다른 모든 스위트는 테스트 대상을 직접 빌드하지만 corpus는 그렇지 않습니다. 이것은
실제 툴체인이 이 저장소가 닿을 수 없는 호스트에서, 닿을 수 없는 타깃을 대상으로
만들어낸 바이너리들의 submodule이며, 각 파일은 다이제스트로 pin 되고 옆의 manifest가
그 복원이 넘어야 할 하한을 선언합니다. "`-O2`로 strip 된 `armv7` 공유 오브젝트에서
NeverD가 무엇을 읽어내는가" 같은 물음에 논쟁이 아니라 답을 줄 수 있는 곳은 여기뿐
입니다.

이 스위트들은 configure가 그것들을 찾도록 지시받았을 때에만 빌드되므로, 이 플래그가
곧 그것들이 테스트되고 있는지의 전부입니다.

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

`check-neverd-corpus`는 모든 라인을, `check-neverd-windows-eh-corpus`,
`check-neverd-rust-eh-corpus`, `check-neverd-go-eh-corpus`,
`check-neverd-cxx-itanium-eh-corpus`, `check-neverd-objc-eh-corpus`, `check-neverd-ada-d-eh-corpus`는 각각 한 라인을
실행합니다. CI의 세 호스트 모두 이 플래그로 configure 하고 여섯 라인을 전부
실행합니다. 바이트는 어디서나 같지만 그것을 읽는 쪽은 같지 않으며, 한 호스트에서의
corpus 실행은 나머지 두 호스트에 대해 아무것도 증명하지 않습니다.
`scripts/audit_ci_test_inventory.py`는 여섯 label 중 하나라도 빠진 inventory를
거부합니다. corpus를 조용히 읽지 않게 된 빌드는 어떤 테스트도 잡을 수 없는
회귀이기 때문입니다. 사라진 것이 바로 그 테스트입니다.

live EVM opcode audit는 다음 명령으로 실행합니다.

```bash
python3 scripts/audit_evm_opcode_metadata.py
```

public CLI가 받는 유일한 option은 `--manifest-output`이며 remote/ref/toolchain override를 제공하지
않습니다. 출력 manifest의 closed contract는 `schema 3`입니다.

로컬과 CI의 표준 경로는 공식 `https://github.com/ethereum/go-ethereum.git`에
`git fetch --depth=1 --force`를 실행해 default
branch의 remote `HEAD`에서 방금 얻은 정확한 SHA만 detached worktree에서 검사합니다.
실행마다 예측할 수 없는 이름의 private temporary bare repository를 쓰고, official fetch의
authority ref와 exact SHA를 detached worktree 수명 동안 유지한 뒤 repository와 worktree를 함께
폐기합니다. shared persistent Git repository나 cache는 없습니다. `local_docs`,
기존 checkout, submodule은 감사 경로가 아니며, pin된 submodule은 live drift를 찾아야 할 때
낡습니다.

각 Git command는 상속된 `GIT_*`를 먼저 전부 지우고(`GIT_CONFIG_*` 포함), 검토한 값만
설정합니다. `GIT_CONFIG_NOSYSTEM`과 `GIT_CONFIG_GLOBAL`은 system/global config를,
`GIT_ATTR_NOSYSTEM`과 command scope의 `core.attributesFile`은 system/global attributes를,
`core.hooksPath`는 hooks를 끕니다. 예상 밖 private-repository config, graft,
`objects/info/alternates`, `refs/replace`는 검증을 실패시키고,
`GIT_NO_REPLACE_OBJECTS`도 replacement lookup을 비활성화합니다.

probe는 `params.Rules`가 export한 모든 bool field를 반사하고 각 fork에서
`LookupInstructionSet(params.Rules)`를 호출해 256 byte slot 전부를 스캔합니다.
`EVMUpstreamOpcodePolicy.def`는 typed historical/unscheduled-EOF exclusion과 alias를,
`EVMUpstreamSemanticsPolicy.def`는 closed Rules inventory, fork mapping, base-stack exception,
EIP-8024 dynamic opcode family 선언을 각각 소유합니다.

CI는 `dev` push, pull request, manual dispatch, daily schedule에서만 같은 live audit를
실행합니다. Go probe는 매핑된 각 fork에서 공개 `LookupInstructionSet(params.Rules)` API를
호출합니다. `EVMUpstreamOpcodePolicy.def`는 name alias와 검토된 historical/unscheduled-EOF
exclusion을, 직교하는 `EVMUpstreamSemanticsPolicy.def`는 fork rule, stack semantics 예외,
EIP-8024 dynamic opcode family의 membership/activation을 소유합니다. closed manifest는 정확한 revision, fork activation, byte/name,
`base_min_stack`, `net_stack_delta`를 검사하며 알 수 없거나 중복된 field, fork, name, byte를
거부합니다. allocation은 `operation.undefined`만으로 판정하고 `HasCost`는 defined zero-cost
operation에도 false이므로 cost cross-check로만 씁니다. 모든 `defined && !HasCost` slot은
선언된 fork부터 `EVM_GETH_ACTIVE_WITHOUT_COST`와 정확히 일치해야 합니다. cost가 있는 undefined
slot, 검토하지 않은 defined slot, marker 소실은 fail closed입니다.
CI 실패 시 정확한 revision, manifest, log가 artifact로 올라갑니다. parser와
drift diagnostic에는 독립적인 Python unit coverage가 있습니다.

`EVMUpstreamSemanticsPolicy.def`는 export된 boolean `params.Rules` field마다 정확히 하나의
`EVM_GETH_RULE_FIELD`를 두고 `MappedForkSelector`, `NoOpcodeAllocation`,
`ExcludedSelectorExpectedError`로 분류합니다. probe는 field 하나만 켜서 `LookupInstructionSet`을
호출합니다. 앞의 두 category는 nil error, 세 번째는 error여야 하며 반환된 전체 256-slot
opcode/stack fingerprint는 `ExpectedFork`와 일치해야 합니다. 현재 `IsEIP155`, `IsEIP2929`,
`IsEIP4762`, `IsPetersburg`는 Frontier fingerprint인 no-allocation fields이고, `IsUBT`는 error와
Cancun fingerprint가 기대값입니다.

`EVMEIP8024Immediates.def`는 계속해서 single/pair의 각 byte에 대한 immediate semantics의 유일한
authority이며, 각각 256개 byte 전부를 명시적으로 분류합니다. production은 직접 lookup합니다.
live audit는 `go -overlay`로 `core/vm`에 virtual wrapper를 주입해 실제 private
`operation.execute` handler를 얻고, active table/family마다 `DUPN`, `SWAPN`, `EXCHANGE`의
`3x256` candidates와 `3 missing-operand cases`를 실행합니다. acceptance, PC delta,
marker-derived operand/stack mutation, valid case의 정확한 underflow, operand 누락 시 `0x00`을
확인하며 Python은 formula를 다시 쓰지 않고 같은 `.def`와 비교합니다.

`EVM_HARDFORK_LATEST`의 canonical target은 하나뿐입니다. closed
`EVMUpstreamForkAliases.def`는 Prague→Pectra, Osaka와 BPO1~BPO5→Fusaka,
Paris/Shanghai/Cancun/Amsterdam/Bogota→자기 자신을 정의하며 알 수 없는 이름은 fail
closed입니다. 기록된 하나의 `audit_unix_time`으로 `MainnetChainConfig.LatestFork(time)`
(NeverD latest와 일치해야 함)와 `LatestFork(max uint64)`의 alias/probed canonical fork를
검사합니다. probe는 실제 `canonical fork jump tables`와 `mainnet active/scheduled jump tables`를
열거해 table별로 완전 비교하고 dynamic family 또는 fork의 `inactive` 상태도 명시적으로
기록합니다. table/family/probe의 일부만 얻은 `partial` result는 받지 않고 fail closed입니다.
manifest는 `authority=official-fresh-fetch`, 공식 URL,
요청한 `HEAD`, SHA를 고정합니다. public CLI에 remote/ref/toolchain bypass는 없고 probe는
`GOTOOLCHAIN=local`을 사용합니다.

Go request/response와 Python controller는 hostile metadata를 allocate하기 전에
`input/collection/string hard limits`를 적용하고 한도를 넘는 input, array, string을 fail
closed합니다. 별도로 `bounded diagnostic output`을 강제하여 너무 긴 display에 full-content
`digest`와 `explicit truncated marker`를 포함합니다. 모든 command에는 bounded child output과
공통 deadline이 적용되며 timeout 또는 output-limit 위반은 전체 `process group`과 하위
process tree를 kill하고 pipe를 drain합니다. 모든 `.def parser`는 unparsed, unknown, duplicate, missing,
out-of-range entry를 거부하고 fail closed합니다.

현재 schema-3 live receipt는 `schema_version=3`, `audit_unix_time=1787534659`,
`authority=official-fresh-fetch`, `remote=https://github.com/ethereum/go-ethereum.git`,
`ref=HEAD`, revision `02b73d4ea7181464175e0a6cbecc0a3a2655a562`, local `Go 1.24.0`,
`stack_limit=1024`, `diagnostics=[]`를 기록합니다. `21 fork tables`와 `20 Rules probes`를
다루며 분류는 `15 mapped/4 no-op/1 expected-error`입니다. 두 `mainnet active/scheduled`
record는 모두 `upstream BPO2`를 보고하며 closed map으로 `NeverD Fusaka`에 대응됩니다.
EIP-8024의 `23 table targets` 가운데 `Amsterdam/Bogota`만 active이며
`1536 candidate executions`와 `6 missing-operand cases`를 생성합니다. `three handler symbols`는
두 active target에서 일치합니다. Python audit는 `67/67`, `C++ Opcode 10/10`입니다. macOS 실제
run은 `sandbox-exec` 안에서 성공했고 마지막 `go run`은 offline이었습니다. Linux workflow는
`bubblewrap`을 강제합니다.

모든 Go stage인 `go env`, `go mod init`, `go mod edit`, `go mod tidy`, `go mod download`,
`go run`은 `capability-root` filesystem sandbox를 통과해야 합니다. read capability에는 private
probe, fresh geth, 검증된 `resolved GOROOT`, 필요한 system runtime root의 정확한 집합만 포함되고
isolated environment root만 쓸 수 있습니다. network는 필요한 dependency stage에만 허용되며 final
run은 offline입니다. test는 `host HOME/workspace`에 sentinel을 놓고 접근이 거부되며 어떤 output에도
그 내용이 나타나지 않음을 요구합니다. Linux는 `/` broad bind가 없는 동형의 `bubblewrap` policy를
검증합니다.

```bash
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

CMake에 등록된 EVM test target 11개는 다음과 같습니다.

```text
NeverDEVMOpcodeTests
NeverDEVMBytecodeTests
NeverDEVMLoaderTests
NeverDEVMABITests
NeverDEVMAnalyzerTests
NeverDEVMDecoderPropertyTests
NeverDEVMProxyTests
NeverDEVMCallTests
NeverDEVMSemanticTests
NeverDEVMEmitterTests
NeverDEVMIntegrationTests
```

`NeverDEVMDecoderPropertyTests`는 decoder가 달라지는 각 fork의 모든 2-byte input에 대해
완전한 decode와 정확한 `JUMPDEST` boundary를 비교하고, 길이가 제한된 결정적 hostile input을
모든 fork에 통과시킵니다.

EVM control-flow 변경에서는 fixed-point 및 height-domain contract를 먼저 실행합니다.

```bash
cmake --build build --target NeverDEVMAnalyzerTests --parallel 4
build/bin/NeverDEVMAnalyzerTests \
  --gtest_filter='EVMAnalyzer.StackHeightDomain*:EVMAnalyzer.WholeProgram*'
```

이 case들은 block을 가로지르는 internal return, finite multi-target merge, loop convergence,
deterministic edge ordering, path-sensitive whole-stack lane, correlation preservation, unknown
jump, exact invalid target, fail-loud budget, strict/relaxed stack fault를 포함합니다.
`MayReachable`은 CFG candidate일 뿐 확정 semantic fact를 만들지 못합니다. 이어서 11개 EVM
target과 live upstream audit를 모두 실행하세요.

MedIR/HighIR dataflow 변경에서는 constant-phi, selector, typed-operand,
malformed-graph, deep-chain contract도 실행합니다.

```bash
build/bin/NeverDEVMAnalyzerTests \
  --gtest_filter='EVMAnalyzer.MediumIR*:EVMAnalyzer.HighIR*:EVMAnalyzer.*Selector*:EVMAnalyzer.*MedIR*:EVMAnalyzer.RecoversStorageAndEventFactsFromTypedOperands:EVMAnalyzer.RecoversComputedCalldataArgumentOffset:EVMAnalyzer.*Return*:EVMAnalyzer.*Receive*'
```

이 case들은 equal/conflicting cyclic phi, 인접하지 않거나 block을 가로지르는 selector
expression, 두 equality operand order, exact ABI width check, typed
storage/event/calldata operand, malformed MedIR의 deterministic handling, 16,384-value iterative
producer walk를 검증합니다.

## fixture 생성 방식

### Lift 및 포맷 fixture

`unittests/lift/CMakeLists.txt`는 빌드 중 C와 assembly 소스를 교차 컴파일합니다.
Clang target triple이 x86-64, i386, AArch64, ARM32 ELF object, PE/COFF object와
링크된 image, PIC/no-PIC Mach-O i386 object를 만듭니다. LLD가 있으면 선택한
object를 patch 테스트용 실행 파일로도 링크합니다. `NeverDLiftTests`는
`lift-test-objects` target에 의존하므로 일반적인 테스트 바이너리 빌드가 생성
fixture를 갱신합니다.

대부분의 lift 테스트는 `NeverDLiftFixture.h`로 빌드된 `neverd` CLI를 호출하고
LowIR, MedIR, HighIR, LLVM IR, 생성된 C 또는 재작성 바이너리를 검사합니다. 집중된
수동 실험은 `NEVERD` 환경 변수로 CLI 경로를 override할 수 있습니다. 일반 CTest는
CMake에 포함된 실행 파일을 사용합니다.

### 메모리 안전성 fixture

`unittests/safety/fixtures/binaries`에는 x86-64와 AArch64용 PE, ELF, Mach-O
이미지가 체크인되어 있으며, 각 포맷이 제공하는 PDB 또는 dSYM 동반 파일과 함께
이미지마다 링커 MAP이 하나씩 들어 있습니다. MAP은 strip된 빌드가 유일하게
남기는 신원 정보이므로, 각 셀은 MAP을 명시적으로 지정한 분석도 함께 수행하여
타입도 소스 줄 번호도 남지 않았을 때 발견이 무엇을 주장할 수 있는지 고정합니다.
`NeverDSafetyIntegrationTests`는 모든 호스트에서 여섯 셀을 전부 실행합니다.
필요한 이미지나 동반 파일이 없으면 구성 단계에서 실패하며, 호스트 툴체인에 따른
건너뛰기 경로는 없습니다.

여섯 개의 동등한 바이너리는 하나의 소스 파일에서 나옵니다. `make`는 호스트
네이티브 smoke fixture만 다시 만듭니다. 체크인된 전체 행렬을 재생성하려면 다음을
사용합니다.

```bash
make -C unittests/safety/fixtures matrix
```

전체 재생성에는 Clang의 Linux/Windows 크로스 타깃, LLD의 COFF 도구, 두 Darwin
아키텍처, 그리고 `dsymutil`이 필요합니다. 디버그 경로는 재매핑되고 CodeView
명령줄 기록은 비활성화되므로, 체크인된 동반 파일이 개발자 작업 공간의 절대
경로를 담지 않습니다.

### Windows 예외 재구성

Windows 테이블 기반 예외를 변경할 때는 표현 테스트와 링크된 PE patch 테스트가 모두
필요합니다. 집중 lift-suite 필터는 정규화된 unwind/SEH/C++ 모델, 손상 입력 처리,
예외 CFG edge, HighIR, LLVM WinEH 생성, 예외 디렉터리 교체, Guard CF/EH
continuation 재구성을 검사합니다.

```bash
cmake --build build --target NeverDLiftTests --parallel 4
build/bin/NeverDLiftTests \
  --gtest_filter='COFFException*:*PatchCOFF_X64.ReconstructsGuardedSEHAndContinuationTable:*PatchCOFF_X64.ReconstructsNativeFH3StateGraph:*PatchCOFF_X64.RejectsInteriorExceptionDirectoryPadding:*PatchCOFF_X64.RebuildsSortedExceptionDirectoryInAppendedSection'
```

보호된 x64 assembly fixture에는 Clang Windows target과 `lld-link`가 필요하며 CMake
link는 `/guard:cf`와 `/guard:ehcont`를 사용합니다. cross-linker 누락으로 인한 skip은
final-image 경로의 증거가 아닙니다. 통합 사례가 통과하면 다시 작성된 PE를 재로드할 수
있고 runtime-function, unwind, load-config, Guard CF, Guard EH continuation 테이블이
정렬되고 파일에 존재하며 실행 가능한 target만 가리킨다는 것을 입증합니다.

링크된 FH3 fixture는 고정 상태 테이블, HighC 주석, personality 보존, 생성된 catch
target, 재로드한 IP-to-state 그래프로 네이티브 C++ closure를 독립적으로 검사합니다.

분석/네이티브 지원 표와 fail-closed patch 계약은
[Windows 예외 재구성](windows-exception-reconstruction.md)을 참조하십시오.

### 언어 예외 모델

Windows 테이블 모델이 아닌 모든 것은 하나의 집중 target 에 모여 있습니다.
`NeverDLanguageEHTests` 는 DWARF 프레임 체인, Itanium 언어별 데이터 영역,
ARM EHABI, Darwin compact unwind, Go 런타임 프레임 메타데이터, Rust panic
기구, 그리고 세 가지 Objective-C 런타임을 다룹니다.

```bash
cmake --build build --target NeverDLanguageEHTests --parallel 4
build/bin/NeverDLanguageEHTests --gtest_filter='ObjC*'
```

이 스위트의 테이블은 컴파일이 아니라 바이트 단위로 조립합니다. 검증하려는 조합
대부분은 단일 toolchain 이 한꺼번에 내보내지 않기 때문입니다. Objective-C 가
가장 분명한 사례입니다. 세 런타임 모두 Itanium LSDA 를 내보내고, 차이는 타입
테이블 슬롯에 무엇이 들어가는지 뿐이며, 그 차이는 정도가 아니라 전면적입니다.
Apple 의 슬롯은 `objc_typeinfo` 를 가리키며 그 첫 두 필드는 의도적으로
`std::type_info` 를 흉내 냅니다. GNUstep 의 Objective-C++ 슬롯은 진짜
`std::type_info` 파생 타입을 가리키고, GNU 런타임의 슬롯은 포인터조차 아닌
클래스 이름 문자열 그 자체입니다. 한 런타임의 규약을 다른 런타임의 테이블에
적용해도 실패하지 않습니다. 전혀 다른 것의 중간에서 읽어낸 클래스 이름을 보고할
뿐입니다. 그래서 슬롯을 읽기 전에 프레임의 personality 로 런타임을 먼저
확정합니다.

같은 스위트는 뭉뚱그리기 쉬우면서 뭉뚱그리면 틀리는 두 가지 구분도 고정합니다.
`@catch(id)` 와 `@catch(...)` 는 서로 다른 핸들러이며 — 앞의 것은 임의의
Objective-C 객체를 받고 외래 예외는 그 옆으로 지나가게 둡니다 — 런타임마다
표기가 다릅니다. 둘 다 catch-all 로 보고하는 디코더는 원래 지나쳤을 예외에
핸들러를 붙이는 셈입니다. 또한 setjmp/longjmp call-site 테이블은 주소가 아니라
호출 지점 색인을 담으므로, SJLJ personality 를 알아보지 못한 판독기는 오류를
내지 않고 프로그램이 지정한 적 없는 보호 구간과 landing pad 를 지어냅니다.

그 형식을 알아보는 것과 해독을 거부하는 것은 다릅니다. SJLJ 항목 하나는 ULEB128
한 쌍 — 디스패치 선택자와 action 오프셋 — 이며, 이 action 오프셋의 의미는 주소
형식에서와 완전히 같습니다. 따라서 action 체인도, catch 타입도, 예외 명세도, 코드를
전혀 가리키지 않는 표에서 그대로 읽어낼 수 있습니다. 읽어낼 수 없는 것은 각 항목이
지키는 구간뿐인데, 그것을 말해 주는 것은 함수가 자기 call-site 슬롯에 수행하는
저장이지 표 안의 무엇이 아니기 때문입니다. 이 스위트는 여기서 믿어서는 안 되는
바이트 하나도 못박습니다. call-site 인코딩으로 GCC 는 `DW_EH_PE_uleb128` 을,
LLVM 은 `DW_EH_PE_udata4` 를 적지만 둘 다 그 뒤로는 ULEB128 을 내보내며, 어떤
personality 도 그 바이트를 읽지 않습니다 — 그러니 디코더도 읽어서는 안 됩니다.

personality 의 정체도 함께 못박습니다. 위의 모든 표를 어떻게 읽을지 결정하는 것이
바로 그것이기 때문입니다. GNAT 은 GCC 가 모든 프런트엔드에 부여하는 세 가지 철자
— `_v0`, `_sj0`, `_seh0` — 로 자기 루틴의 이름을 짓고, Windows 에서는 한 심벌을
등록하면서 다른 심벌로 전달하므로 네 가지 철자가 모두 Ada 로 귀착해야 합니다. D 는
그 거울상으로, 세 개의 컴파일러, 한 루틴에 대한 세 개의 이름, 그리고 그 뒤에 있는
것은 동일한 표입니다.

### Unicorn 차등 왕복

의미론 fixture는 텍스트 모양이 아니라 동작을 테스트합니다.

1. 작은 C/assembly 사례를 작성하거나 LLVM IR을 구성합니다.
2. Clang/LLVM으로 요청한 대상을 위해 컴파일합니다.
3. 원래 machine code를 Unicorn에서 실행하고 예상 반환값이나 fixture가 정의한 상태를 캡처합니다.
4. NeverD로 로드하고 lift하여 LLVM IR을 출력한 뒤 다시 machine code로 컴파일합니다.
5. 같은 ABI, 입력, 메모리 배치, CPU 모델로 재생성 코드를 실행합니다.
6. 관측 가능한 결과를 비교합니다.

주요 구현은
[`SemanticRoundTripFixture.h`](../../unittests/semantic/SemanticRoundTripFixture.h)입니다.
patch-full fixture는 patch 작업과 같은 rewrite backend인
`Codegen::compileForRewrite`를 사용한 뒤 전체 4×3 ISA/포맷 grid에서 baseline과
변환 코드를 비교합니다.

결정적인 NeverD 의미론 실패는 실패 테스트여야 합니다. skip은 명시적인 외부 기능
경계에만 사용하고 이유를 읽으세요. 교차 linker가 없는 녹색 요약은 해당 포맷 경로가
실행되었음을 증명하지 않습니다.

### EVM 차등 백엔드

interpreter test는 deterministic 256-bit oracle입니다. emitter suite는 LLVM을
compile/execute하고 C23을 Clang으로 같은 host harness에 lower하며 `solc`, `anvil`,
`cast`, `jq`가 있으면 generated Solidity를 local node에 deploy합니다. status, storage,
instruction trace count를 비교합니다. 별도 raw-bytecode corpus는 Anvil native EVM에서
pre-Fusaka ALU, calldata/memory copy, overlapping `MCOPY`, Keccak, return data를 실행합니다.

Low/Med 테스트는 path-sensitive whole-stack execution lane과 phi lane identity를 보존하고
`MaxAbstractInstructionTransfers`를 포함한 budget exhaustion을 hard error로 만듭니다.
strict는 증명된 `Reachable` lane의 unknown/fork-inactive opcode만 거부하며
`MayReachable`은 definite fact를 만들지 않습니다. HighIR의 selector/receive/fallback은 root
lane과 성공 terminal로 제한됩니다. 공유 selector는 독립 standard evidence가 아니며,
standard별 `KnownFunctionVariantInfo`와 성공 terminal의 정확한 return shape가 일치할 때만
variant와 return list를 선택합니다.

interpreter는 opcode별 side effect 전에 typed stack preflight를 수행합니다.
`EVMForkSemantics.def`는 byte `0x44`를 Paris 이전의 `DIFFICULTY`, Paris부터의
`PREVRANDAO`로 정의합니다. `REVERT`, fault, step limit, resource exhaustion은 state를
rollback합니다. allocation failure는 `ExecutionFaultKind::ResourceExhausted`이고 entry
snapshot 자체를 만들지 못하면 `HasPersistentStateSnapshot`은 false이며 commit할 수 없습니다.

### EVM public boundary 및 budget regression

public API test는 canonical
`Code`/`Fork`/`Instructions`/`JumpDestinations`와 모든 LowIR table, range, ID, lane, edge
reference를 각각 변조합니다. `execute`는 instruction lookup 전에 `llvm::Error`를 반환해야 하고,
`lowerToMedIR`는 index 생성이나 입력 비례 allocation 전에 전체 malformed/over-budget LowIR를
거부해야 합니다. `lowerToMedIR`는 option validation, resource validation, structure validation을
이 순서로 수행하고 field별 `canonical decode replay` 및 `lowerCanonicalLowToMedIR`보다 먼저
완료해야 합니다. public HighIR recovery는 외부 LowIR/MedIR를 replay 검증하며 `analyze`만 자체
canonical IR에 `lowerCanonicalLowToMedIR`와 `recoverCanonicalHighIR`를 사용할 수 있습니다.
따라서 recursive/duplicate replay를 피하면서 모든 HighIR option/resource budget을 계속 적용합니다.
interpreter는 `EVMInterpreterLimits.def`의 모든 limit를 exact boundary/+1로
검증합니다. `MaxSteps`는 전용 `StepLimit`를 유지하고, `MaxMemoryBytes`, `MaxTraceEntries`,
`MaxLogEntries`, aggregate `MaxLogDataBytes`, runtime `MaxPersistentStateEntries` exhaustion은
`ResourceExhausted`로 transaction effect를 rollback합니다. 초기 aggregate
`MaxHostReturnDataBytes`나 persistent state 초과는 API error입니다. 초기 `MaxCalldataBytes`,
`BlockHashes`/`Balances`/`CodeHashes`/`ExternalCode`/`BlobHashes` 전체의 aggregate
`MaxHostEnvironmentEntries`, aggregate `MaxExternalCodeBytes`도 API error입니다.
`const execute preflight`는 environment, snapshot, result copy 전에 이를 거부합니다. return-data
`ArrayRef` view와 정렬 table의 `lower_bound` lookup도 buffer copy나 PC map 없이 검증합니다.

별도의 LowIR boundary test는 aggregate diagnostic limit `MaxLowDiagnostics`와
`MaxLowDiagnosticBytes`를 검증하며 linear decode/CFG construction이 정확한 count/final byte를
precharge하고 zero를 거부하는지 확인합니다.
HighIR safety test는 lane별 정렬 `Any/Exact/Excluded` domain, equality match/exclusion, raw
`XOR(selector, constant)`의 false-edge match/true-edge mismatch, zero word/calldata size/call
value refinement, unknown condition fail-closed를 다룹니다.
`EQ`와 `raw XOR` 두 back-jump regression은 다른 function이 `arguments`, `mutability`,
`return shape`, `region`을 오염시키지 않음을 보장합니다. `EVMAnalysisLimits.def`의
`MaxHighDispatchCandidates`, aggregate `MaxHighRecoveredArguments`, `MaxHighDiagnostics`,
`MaxHighDiagnosticBytes`, `MaxHighReferenceVisits`, `MaxHighMemoryTransferCells`,
`MaxHighMemoryValueVisits`는 exact boundary/-1로 검증됩니다. fixed malformed diagnostic을 포함한
모든 output diagnostic은 allocation 전에 count와 최종 byte를 과금해야 합니다.
LowIR와 HighIR diagnostic budget은 독립적으로 검증하며 default root CFG region은 block-PC list를
reserve/copy하기 전에 `MaxHighRegionBlockReferences`를 과금해야 합니다.
외부 CALL/CREATE result는 nondeterministic host outcome으로 두 개의 정확한 CFG edge를 검사하므로
ERC-1167 fallback recovery가 유지됩니다. 읽을 수 없는 selector condition은 Unknown으로 남아
fallback/function fact를 만들 수 없습니다.

control-flow test는 `EVMLowFaultKinds.def`의 `InvalidJumpDestination`을
`end-of-code JUMPI`에 적용합니다. invalid target에서 확실히 true면 successful tail 없이 definite
fault이고 확실히 false면 성공합니다. unknown은 성공 가능한 false path를 남기며 lane 전체를 definite
fault로 표시하지 않습니다.

ABI test는 `EVMABIParserLimits.def`의 grammar boundary와 `EVMABITableLimits.def`의 public table
cardinality/text boundary를 exact limit/+1로 검증합니다. 또한 invalid kind/standard/evidence enum,
metadata mismatch, noncanonical signature/return list, 잘못 independent로 표시된 shared selector,
dangling/duplicate variant, word width가 아닌 event-topic `APInt`를 indexed selector/sorted topic
lookup 전에 거부합니다.

`NeverDEVMOpcodeTests`는 metadata architecture도 강제합니다. 할당된 opcode의
encoding/typed-value roundtrip, family boundary, hardfork alias, derived stack/host
maxima를 검증합니다.

### Solana SBF 차등 백엔드

SBF 메타데이터 테스트는 모든 버전 기능, opcode 충돌 경계, Murmur3 syscall hash, 재배치, ELF machine, 레지스터, VM 주소 상수를 검증합니다. Loader fixture는 vendored 바이너리 없이 레거시 v0-v2 section 레이아웃과 section이 없는 엄격한 v3/v4 program-header 레이아웃을 모두 생성합니다.

`NeverDSBFISAConformanceTests`는 v0-v4 각 version의 모든 byte encoding을 독립적으로
감사한 typed manifest와 대조합니다. `NeverDSBFExternalOracleTests`는 activation 및
boundary 결정을 별도로 build한 official Anza process와 비교합니다.
`NeverDSBFUpstreamConformanceTests`는 pinned Anza revision의 ELF 23개 모두에 명시적
outcome을 부여합니다.

`NeverDSBFSemanticTests`는 검증된 명령 바이트를 직접 실행하고 MedIR을 사용하지 않으므로, 정규화된 IR을 변경하거나 손상해도 source oracle과 backend가 우연히 일치할 수 없습니다. 비단조 v2 시맨틱, 메모리, syscall, 내부 call frame, fault, trace, resource limit을 다룹니다. LLVM module은 검증하며, 생성 C는 warning을 error로 처리하고 Rust는 `-D warnings`로 컴파일합니다. 공개 API 테스트는 생성된 엄격한 SBF ELF에서 모든 IR 단계, 디스어셈블리, CFG, 메타데이터, LLVM, C, Rust를 통과합니다.

## 일회성 target

custom target은 의존성을 빌드한 뒤 host CPU에서 정한 병렬도로 CTest를 실행합니다.

| CMake target | 선택 범위 |
|--------------|-----------|
| `check-neverd` | 등록된 모든 테스트 |
| `check-neverd-semantic` | `NeverDSemanticTests`만 |
| `check-neverd-sbf` | 모든 `NeverDSBF*Tests` target/case |
| `check-neverd-patch-full` | `NeverDPatchFullTests`만 |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests`만 |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests`만 |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests`만 |

```bash
cmake --build build-release --target check-neverd
cmake --build build-release --target check-neverd-semantic
cmake --build build-release --target check-neverd-sbf
```

`NeverDIndCallXformTests`와 `NeverDAvxUpperXformTests`에는 현재
`check-neverd-*` 편의 target이 없습니다. 아래처럼 빌드하고 label로 선택하세요.
`check-neverd-semantic`에도 별도 변환이나 patch-full 바이너리는 포함되지 않습니다.
완전한 집계에는 `check-neverd`를 사용하세요.

## 증분 CTest 워크플로

소유 실행 파일을 먼저 빌드한 뒤 label을 선택합니다. 관련 없는 큰 의미론 target을
다시 링크하지 않아도 됩니다.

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

# 모든 집중 EVM target/case
cmake --build build-release --target \
  NeverDEVMOpcodeTests NeverDEVMBytecodeTests NeverDEVMLoaderTests \
  NeverDEVMABITests NeverDEVMAnalyzerTests NeverDEVMDecoderPropertyTests \
  NeverDEVMProxyTests NeverDEVMCallTests NeverDEVMSemanticTests \
  NeverDEVMEmitterTests \
  NeverDEVMIntegrationTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4

# 모든 집중 Solana SBF target/case
cmake --build build-release --target check-neverd-sbf --parallel 4
```

GoogleTest에서 파생된 CTest 이름으로 단일 회귀를 실행합니다.

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

유용한 selector:

| 명령 | 목적 |
|------|------|
| `ctest --test-dir build-release -N` | 발견한 사례를 실행하지 않고 나열 |
| `ctest --test-dir build-release -L '<regex>'` | 테스트 바이너리 label 선택 |
| `ctest --test-dir build-release -R '<regex>'` | 사례 이름 선택 |
| `ctest --test-dir build-release --output-on-failure` | 실패 진단만 표시 |
| `ctest --test-dir build-release --stop-on-failure` | 첫 실패 후 중단 |
| `ctest --test-dir build-release --parallel 4` | 최대 네 사례 병렬 실행 |

GoogleTest discovery는 `DISCOVERY_MODE PRE_TEST`를 사용하므로 CTest가 나열하기 전에
해당 테스트 바이너리가 있어야 합니다. 사례별 timeout과 독립 discovery timeout은
`cmake/AddNeverD.cmake`에 정의되며 측정된 무거운 사례가 있는 스위트만 늘릴 수 있습니다.

## 코드와 함께 바뀌어야 하는 테스트

| 변경 영역 | 먼저 시작 | 다음 고려 |
|-----------|-----------|-----------|
| 아키텍처 lifter 또는 decode | `NeverDLiftTests`의 이름 있는 사례 | 해당 ISA 의미론 왕복 |
| LowIR CFG, 함수 감지, jump table | Lift CFG/switch 사례 | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, 플래그, 타입, SSA | MedIR/호출 규약 lift 사례 | ISA 교차 `NeverDSemanticTests` 사례 |
| HighIR 또는 구조화 C | HighIR/decompile 사례 | `NeverDCFGLoopXformTests` 및 생성 C 컴파일 검사 |
| PE/ELF/Mach-O loader 또는 입력 relocation | 해당 `unittests/lift` 포맷 fixture | 해당 셀의 전 단계 로드/디컴파일 테스트 |
| Rewrite codegen 또는 출력 relocation | `RewriteCodegenRTTests` 사례 | `NeverDPatchFullTests` 및 가능한 링크된 patch fixture |
| patch가 쓰는 LLVM IR 변환 | 집중 변환 바이너리 | `NeverDPatchFullTests` 조합 pass grid |
| C API 또는 CLI | 직접 SDK/query 테스트 및 `unittests/semantic/CLIEndToEndTests.cpp` | 관련 pipeline/포맷 스위트 |
| EVM loader, opcode, IR 또는 backend | 가장 작은 소유 `NeverDEVM*Tests` target | 모든 EVM target과 생성 C/Solidity 컴파일 검사 |
| SBF loader, ISA, IR 또는 backend | 가장 작은 소유 `NeverDSBF*Tests` target | 모든 SBF target과 생성 C/Rust 컴파일 검사 |
| Libc 인식 | `NeverDLibCTests` | 동작 변경 시 의미론 call/ABI 사례 |
| 힙 수명 감사 또는 복사 오버플로 헌트 | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests`의 전체 6셀 |
| 프로세스 실행 또는 quoting | `NeverDTestProcessTests` | 지원 host마다 영향받는 CLI/의미론 사례 하나 |

테스트는 가장 낮은 안정 경계에서 계약을 표현해야 합니다. LowIR 모양 테스트는 lifter
귀속에 유용합니다. 그럴듯한 두 IR 모양이 다르게 동작할 수 있다면 의미론 왕복이
필요합니다. 작은 opcode, CFG, 관측 상태 assertion으로 충분할 때 함수 전체 golden
dump를 피하세요.

## CI 관계

CI는 Linux, macOS, Windows에서 테스트를 켠 Release를 빌드하고 발견 inventory를
audit한 다음 플랫폼별 label 제외를 적용합니다. 프로필은
`.github/workflows/ci.yml`과 `scripts/audit_ci_test_inventory.py`에 있습니다.
`NeverDSafetyTests`와 `NeverDSafetyIntegrationTests`는 모든 matrix 호스트에서
필수이며, 각 실행은 체크인된 동일한 PE, ELF, Mach-O × x86-64, AArch64 fixture를 읽습니다. 비싼 모든 스위트를 대표하는 단일 matrix shard는 없으므로 필요한 교차 도구를 갖춘 머신에서는 로컬 `check-neverd`가 가장 명확한 전체 병합 전 신호입니다.

## 현재 Solana SBF conformance 및 sanitizer profile

이 current list는 위의 짧은 SBF list를 대체합니다. source differential suite는 clang
외에 `rustc`가 필요하며 compiler skip은 coverage 누락입니다. 전체 aggregate에는
`NeverDSBFProgramImageTests`, `NeverDSBFMalformedCorpusTests`,
`NeverDSBFISAConformanceTests`, `NeverDSBFUpstreamConformanceTests`,
`NeverDSBFLLVMDifferentialTests`, `NeverDSBFSourceDifferentialTests`와 metadata,
loader, analyzer, semantic, emitter, integration target이 포함됩니다. integrated
profile은 변동하는 총계 대신 named target과 결과를 기록합니다.

sanitizer profile은 `build-sbf-asan-ubsan`에 별도로 build합니다. revision이 고정된
prebuilt package에 필요한 fork-only header가 포함되므로 integration도 같은 fail-fast
ASan/UBSan profile에서 실행합니다.

```bash
cmake --build build-sbf-asan-ubsan --parallel 4 --target \
  NeverDSBFMetadataTests NeverDSBFProgramImageTests NeverDSBFLoaderTests \
  NeverDSBFAnalyzerTests NeverDSBFISAConformanceTests \
  NeverDSBFVerifierTests NeverDSBFAgaveConformanceTests \
  NeverDSBFSemanticTests NeverDSBFEmitterTests NeverDSBFLLVMEmitterTests \
  NeverDSBFLLVMDifferentialTests NeverDSBFSourceDifferentialTests \
  NeverDSBFMalformedCorpusTests NeverDSBFUpstreamConformanceTests \
  NeverDSBFSolanaModelTests NeverDSBFIntegrationTests

ASAN_OPTIONS=abort_on_error=1:detect_leaks=0:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
NEVERD_SBPF_ROOT=/path/to/sbpf \
NEVERD_AGAVE_CONFORMANCE_ROOT=/path/to/firedancer-test-vectors \
NEVERD_AGAVE_CONFORMANCE_REVISION=68bb4af40235562e8852fa23d5727e49c2a0b862 \
ctest --test-dir build-sbf-asan-ubsan --output-on-failure --parallel 4 \
  -L '^NeverDSBF'
```

### pinned SBF evidence snapshot (2026-08-24)

gate는 Anza `sbpf`
`2510663bb8d894e8e3094be351e4bb4b604f1f84`, Agave
`ef210d67f2fabeee1730498188fa78854260c679`, Solana SDK
`122f32e571ce39face4beffaccea733e37c207fd`를 고정합니다. official ELF manifest는
23/23을 통과하고, `NeverDSBFExternalOracleTests`는 1,411 opcode/boundary case를
`SBFOfficialOracleProtocol.def`, `SBFOfficialVerifierCases.def`,
`SBFOfficialExecutionConstants.def`를 통해 대조합니다.
`SBFOfficialELFMutations.def`가 malformed ELF의 table-driven contract이며 변동하는
총계는 고정하지 않습니다.
별도 축인 `41-case strict ELF differential`은 strict-v3 matrix 전체를 official
`verify-elf-batch`와 NeverD에 통과시킵니다. 이 41 case는 1,411 total에 포함하지 않습니다.
`NeverDSBFAgaveConformanceTests`는 Firedancer test-vectors의
`68bb4af40235562e8852fa23d5727e49c2a0b862`를 인증하고 loader fixture 1,955 `sol_compat_elf_loader_v1`개
(accept 1,399, reject 556)를 대조하고, 승인된 각 ELF에 대해 `entry_pc`, `text_off`,
`text_cnt`, `rodata_hash`, `calldests_hash`를 비교합니다. 이 gate는 후속 instruction verifier를 실행하지 않습니다.

추가 official execution matrix는 별도입니다. active `(Version,Opcode)` case 정확히
508개와 boundary case 58개를 합쳐 exact execution case 566개입니다. 1,411개의
verifier probe나 `41-case strict ELF differential`을 대체하지 않으며 그 합계에도 넣지 않습니다.
Linux Release CI는 `--print-pinned-revision`, `--print-test-vectors-revision`,
`--print-toolchain`을 사용하고 `NEVERD_SBPF_ORACLE`과
`NEVERD_AGAVE_CONFORMANCE_ROOT`를 export하므로 두 external gate가 필수입니다. 명시
oracle/corpus env가 없는 local run은 case를 discover하지만 skip할 수 있습니다.

`SBF_RUNTIME_VERSION`에 따라 `RuntimeVersionPolicy::ChainProfile`은 historical
cluster/slot을 반영하며 official feature account activation에 맞춰 maximum ISA를
V0→V1→V2→V3으로 전진시킵니다. 현재는 V3입니다. 명시 v4는 offline 분석용
`RuntimeVersionPolicy::UpstreamToolchain`을 사용합니다. 현재 10 MiB
상한은 정확히 `10'485'760` byte이고, 65,536은 historical provenance/test뿐입니다.
`SBFFaultCodes.def`는 execution fault의 안정된 값을, `SBFSourceStatuses.def`는 별도
계층인 generated-source ABI를 소유합니다.

10,000 scale fixture가 worklist, function ownership, multi-latch를 보호하며 machine별
시간은 고정하지 않습니다. cluster/account/slot row는 일반 test를 deterministic 및
offline으로 유지하면서 `RPC activation audit`를 가능하게 합니다.

## Android 클래스 목록 성능

`neverd mobile INPUT --list-classes`를 측정하기 전에 `NeverDMobileTests`를 Release로 빌드하고 해당 라벨을 실행합니다.
판독기 테스트는 희소 메타데이터, Unicode, 잘못된 참조, 지원하지 않는 메서드 본문, 체크섬 및 예산을 검증하며,
아카이브 테스트는 전체 추출과 선택 페이로드 쿼리를 구분합니다. CLI 테스트는 접두사 필터, JSON 범위, 기존 출력 보존,
multidex 실패 원자성을 검사합니다.

독립적인 fixture/측정 하네스는 시간 샘플을 받아들이기 전에 각 프로세스의 전체 설명자 목록을 검증합니다.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

실행마다 새 출력 디렉터리를 사용합니다. `--generate-only`는 fixture와 manifest를 쓰고 시간을 측정하지 않습니다.
`--workload`는 선택적 `--peer-command 'tool {input} {prefix}'`에 사용할 공통 입력 종류를 고르며, 입력 준비는 측정 명령 밖에서 수행합니다.
보고서에는 해시, 명령, 모든 새 프로세스 샘플, 따뜻한 캐시 가정, GNU time이 있는 Linux에서는 최대 자식 프로세스 RSS를 보관합니다.
이 RSS는 여러 프로세스를 사용하는 도구의 합산 최고값이 아닙니다. 합성 APK는 쿼리 컨테이너이며 설치 가능한 앱이 아닙니다.
목록 속도는 참조 검색 속도나 Java 복원 품질을 증명하지 않습니다.

하이브리드 CPU에서는 하네스와 그 자식 프로세스를 같은 허용 CPU에 고정하여 성능 코어와 효율 코어가 섞이지 않도록 합니다
(Linux의 `taskset -c 4 python3 ...` 등). 보고서는 상속된 CPU 선호도를 기록합니다.

## Android 코드 참조 성능

참조 쿼리는 복원 판독기의 명령 경계와 코드 검증을 공유합니다. 이 경계를 변경하면 모바일 테스트 모음을 실행하세요.
판독기 테스트는 피연산자 풀 종류, 일치 모드, 메서드 소유 관계와 공유 코드, 참조처럼 보이는 페이로드/즉시값,
잘못된 입력 및 리소스 제한을 검증합니다. 공유 디버그 스트림은 각 소유 본문의 프레임, 범위 및 매개변수에 맞춰 검사합니다.
저장 공간 제한 테스트에 큰 멤버 목록과 분기가 많은 본문을 모두 유지하세요. 지속 인덱스와 임시 컨테이너 확장은 수명이 다릅니다.
순서가 바뀌거나 겹치는 항목, 같은 너비라도 호환되지 않는 프로토타입의 공유 코드, 정렬되지 않은 입력 저장 공간,
검색 블록 경계를 넘는 부분 문자열 일치도 검사해야 합니다. 비공개 디코더 데이터의 성능 변경은 전체 소유 복원 모델과
참조 발생 다중집합을 보존해야 하며, 지원하지 않는 복원 메타데이터의 실패 동작도 유지해야 합니다.
독립적으로 생성한 기대값과 실제 입력에서의 도구 간 일치를 구분하세요.

독립 참조 하네스는 명령을 생성하면서 예상 발생 위치를 기록합니다. 측정할 때마다 전체 메서드 식별 정보,
code unit 단위 PC, opcode, 대상 식별 정보, UTF-16 단위와 중복 횟수를 검사합니다.
독립적으로 예상한 NeverD의 검사 범위 집계 수와 `code_scan_complete`도 확인합니다.

```sh
NEVERD_REFERENCE_TEST_BINARY="$PWD/build-release/bin/neverd" \
  python3 -m unittest scripts.tests.test_benchmark_mobile_references -v
python3 scripts/benchmark_mobile_references.py \
  --output-dir /tmp/neverd-reference-benchmark \
  --class-count 500 --methods-per-class 64 --matching-methods 2 \
  --dex-count 3 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

`--kind`와 `--workload`로 사례를 선택합니다. `--extra-strings 65536`은 실제 32비트 문자열 인덱스를 검사합니다.
페이로드 미끼는 기본적으로 활성화됩니다. `--no-payload-lookalikes`는 같은 배치와 실제 참조를 유지하면서 미끼 페이로드 값을
바꾸어 공통 입력 비교에 사용합니다. 정확성과 측정 결과를 모두 보관하세요. 가짜 페이로드 참조를 반환하거나 실제 참조를 빠뜨리는
쿼리는 검증에 실패하며 측정값을 받아들이지 않습니다.

선택적 `--peer-command`는 `{input}`, `{kind}`, `{query}`가 포함된 argv 템플릿을 받습니다.
다른 도구의 의미가 다르면 쿼리 구문을 명시적으로 조정하고 전체 발생 다중집합을 비교하세요.
선언된 검증 범위를 유지하며 전체 코드 스캔을 수행했다고 주장하지 않습니다. 목록 벤치마크와 같은 새 디렉터리,
CPU 선호도, 새 프로세스, 따뜻한 캐시 및 RSS 조건이 적용됩니다. `NEVERD_REFERENCE_TEST_BINARY`가 빌드된 실행 파일을
가리키지 않으면 선택적 CLI 단위 테스트를 건너뛰므로 해당 생략을 보고하세요.

## 모바일 SDK 내보내기 증거

수동 `Mobile SDK Export Evidence` 워크플로는 고정된 Xcode SDK에서 `collect_mobile_ios_sdk_declarations.py --exports-only`를 실행합니다. iOS 기기 및 시뮬레이터 SDK의 Foundation, CoreFoundation, UIKit 링커 맵을 그대로 보존하고 대상, SDK 버전, SDK 설정 해시, 파일 크기, SHA-256을 기록합니다. 일반 선언 수집기도 이 맵을 보존합니다. 파일 누락, 빈 파일, 크기 제한 초과 또는 SDK 외부 파일은 수집 실패로 처리하며 완료된 증거는 유지합니다. 링커 맵은 심볼 내보내기 증거이며 호출 ABI나 메서드 복원 성공을 증명하지 않습니다.

## 모바일 Swift String ABI 증거

수동 워크플로 `Mobile Swift String ABI Evidence`는 Xcode 26.5로 arm64 iOS 기기와 시뮬레이터용 고정 Swift 동등성·순서 비교 프로브와 C `swiftcall` 프로브를 컴파일합니다. `collect_mobile_swift_string_abi.py`는 소스, LLVM IR, 어셈블리, 컴파일러 식별 정보, SDK 설정 및 `libswiftCore.tbd`를 해시와 함께 보관합니다. 두 언어 모두 정확한 비교 임포트가 인수 5개를 받아 `i1`을 반환해야 하며, C는 그 결과를 명시적으로 1바이트로 확장해야 합니다. 잘못된 대상이나 시그니처, 명령 실패 및 시간 초과는 부분 증거를 남기고 수집을 실패로 처리합니다. 이 증거는 런타임 선언을 등록하거나 메서드 복원을 입증하지 않습니다. SDK 없이 `python3 -m unittest scripts.tests.test_mobile_swift_string_abi`로 수집기를 테스트할 수 있습니다.

## 모듈식 MBA 단순화

`SymSimplifyFinite.*`는 8~512비트의 완전한 두 값 영역, 공유 사용의 비용 계산, 지원하는 모든 poison 생성 주석, 독립적인 volatile 읽기와 freeze, 명시적 undef/poison, 깊은 반복 순회, 예산과 난독화 표시를 검사합니다. 원본 및 단순화된 IR을 O0/O2에서 실행하여 모든 바이트 입력과 무작위 전체 폭 입력을 독립 판정 결과와 비교합니다. 변환 객체 테스트는 유한 값 예산이 다르면 캐시 식별도 달라야 함을 검사합니다.

병합 도메인 테스트는 8–512비트 중첩 select, 다이아몬드 PHI, 복사 순환과 함께 충돌하는 역방향 간선, 미정의 조건, 생성자 없는 성분, 독립 PHI/freeze 관측, 플래그가 있는 생성자 보존 및 정확한 노드·간선·작업량 경계를 검사합니다. O0/O2 실행 오라클은 모든 바이트 입력 쌍을 검사하고 전체 비트 폭의 피연산자를 바꾸어 선택, 합류, 제한된 상태 루프를 검증합니다.

두 값 테스트는 8–512비트 중첩 논리곱 마스크, 피연산자 교환, OR/undef 거부, 깊은 탐색 한도, 독립 작업량 및 난독화 표시 정책, 최초 변환의 정확한 예산 경계도 검사합니다. 실행 오라클은 모든 바이트 입력 쌍을 확인하고 무관한 64비트 데이터를 바꾸며 원본과 단순화 IR을 O0/O2로 비교합니다.

`SymSimplifyPredicates.*`는 4비트 오프셋, 부호와 입력을 전수 검사하고 불리언 구간 조합과 불연속 집합을 확인하며 O0/O2에서 독립적인 바이트/전체 폭 oracle을 실행합니다. poison 주석, 합류점의 숨은 미정의 입력, 독립 읽기/freeze, 보존된 루프 PHI, 공유 사용의 이득, 누적 예산, 높은 팬아웃, 재귀 제한과 난독화 표시를 다룹니다. 변환 객체 테스트는 두 캐시 키 모두에서 조건 분석 예산을 구별합니다.

`SymExpr.*`는 4비트 입력과 마스크를 전수 검사하여 최하위 위치가 아닌 상수 구간을 확인하고, 넓은 값, 중첩 구조 연산, 알려진 바이트와 미지 바이트의 재조합, 산술 올림 반례를 다룹니다. 예산 회귀는 넓은 노드를 재귀 경계에 배치하고 예산을 초과하는 상수 복사를 거부합니다. 미지 구간은 표현식 DAG를 확장하지 않고 기호 형태로 남아야 합니다. `SymState.*`는 두 바이트 순서 모두에서 도출된 스칼라 상수와 영역의 리터럴 상수를 구분하고, DAG 노드나 저장된 전체 워드가 바뀌지 않는지도 확인합니다.

`SymMBAWitness.*`는 기존 작업 예산에서 반전 입력을 가진 96/128차 곱을 검사하며, 하위 6비트의 자리올림 입력을 전수 검사합니다. 최대 257비트 워드, 인접한 홀짝 변경 및 예산 부족에 따른 거부도 포함합니다. 구체적인 비영 반례는 불필요한 영식 탐색만 중단하며 재작성을 허용하지 않습니다. `--family complemented-carry-product --count 108`은 반전 입력, 역순 인수 및 홀짝 근접 사례를 포함하는 48–256차 사례 432개를 생성합니다. 이전의 모든 코퍼스를 성능과 출력 비용의 대조군으로 유지하세요. CLI와 GUI worker 소스 테스트는 두 96차 반례 픽스처를 여섯 소스 경로 모두에서 O0/O2로 실행합니다.

`SymMBAResiduePowers.*`는 모듈러 거듭제곱의 주기, 짝수 입력, 작은 지수, 곱셈 인자의 독립적인 홀짝성, 정확한 자원 예산과 한 단위 부족한 예산을 검사합니다. 최대 257비트의 전체 워드 곱과 네이티브 비트 폭의 독립적인 솔버 증명을 사용합니다. `--family residue-power --count 81`은 주기 경계의 바로 이웃한 값과 단일 인자 교란을 포함하는 16–512차 사례 324개를 추가합니다. 한도에 따른 거부도 결과에 유지합니다. CLI와 실제 worker는 독립적인 곱셈 인자가 있는 16/64차 그룹을 여섯 소스 경로 모두에서 O0/O2로 실행합니다.

`SymReadability.*`는 뺄셈과 보수 표기, 결합 연산 비용, 1비트 및 넓은 리터럴, 공유 트리 포화, 예산 제한 후보 선택, 표본 검증을 끈 상태의 3비트 완전 동치성을 검사합니다. `SymMBASample.*`는 모든 연산자, 결정적 대입, 사용하지 않는 넓은 입력에 대해 좁은 값과 임의 정밀도 검증을 AP 평가기와 비교합니다. 점수 버전이 다를 때 후보 품질을 비교하려면 두 출력을 같은 척도로 다시 세어야 합니다. SDK의 버전별 크기 카운터는 진단용입니다.

## ARM32 및 프레임 전달 테스트 행렬

```sh
cmake --build build-release --target NeverDSymbolicTests \
  NeverDSymSimplifyGuardTests NeverDLiftTests NeverDMBASourceTests \
  NeverDHighCStoreForwardingTests NeverDMetadataJSONTests --parallel 4
build-release/bin/NeverDSymbolicTests
build-release/bin/NeverDSymSimplifyGuardTests
build-release/bin/NeverDLiftTests \
  --gtest_filter='HighSymSimplify.*:HighFrameStoreForwarding.*:ELFARM32ModeTest.*'
build-release/bin/NeverDHighCStoreForwardingTests
build-release/bin/NeverDMBASourceTests
build-release/bin/NeverDMetadataJSONTests --gtest_filter='ELFARM32ModeCAPITest.*'
```

프레임 spill 행렬은 두 C 백엔드에서 x86-32(ELF/COFF/Mach-O), ARM32(ARM 및 Thumb ELF), AArch64(ELF/COFF/Mach-O)도 검사합니다. 반복되는 비공개 프레임 로드는 덧셈이나 뺄셈으로 줄어야 하고, 두 최적화 수준에서 바이트 쌍, 워드 경계 쌍, 결정적 난수 워드에 대해 올바르게 실행되어야 합니다. Clang AST 검사는 전체 spill 함수에 남은 MBA 연산을 찾되 유효한 주소식을 구분합니다. HighFrameStoreForwarding은 접근 폭, 로컬 변수 변경, 메모리 쓰기, 별칭, 겹침, 순서가 지정된 메모리, 잘못된 그래프, 확장 예산을 검사합니다. HighCStoreForwarding은 부동소수점 재해석을 포함한 네 아키텍처에서 캐시 값의 정의를 살아 있게 하고, SymSimplifyGuard는 로드 동일성과 순서, volatile/atomic 및 poison 경계를 검사합니다. ELFARM32ModeTest는 ARM/Thumb 선택, 주소 정규화, 혼합 메타데이터 및 모순 증거 거부를 검사합니다. ELFARM32ModeCAPITest는 명시적인 SDK 오류와 Thumb 재로드 뒤 디코더 복구를 확인하고, InstructionMode는 디코더, 코드 포인터, 분기, 코드 생성 경계를 검사합니다. 크로스 타깃 Clang이 없으면 건너뛰며, 해당 형식의 성공 증거로 보지 않습니다.

`NeverDHighControlFlowTests`의 `HighBoundPrivateFrameCopies.*`는 호출 ABI 바인딩 이후 외부로 노출되지 않는 전용 프레임 슬롯을 통한 복사를 검증합니다. 분기, 슬롯 재사용, 서로 다른 가드 조건에서의 사실 일치를 포함합니다. x64와 AArch64에서 생성한 C를 `-O0` 및 `-O2`로 실행하고, 정의되지 않은 동작을 트랩하면서 독립적인 산술 결과와 비교합니다. 프레임 주소 노출, 알 수 없는 호출 ABI, 누락되거나 일치하지 않는 프레임 별칭, 진입 인수 재할당, 겹치는 접근, 순서가 지정된 메모리 또는 원자적 메모리, 잘못된 문장, 순환, 예산 소진 시 원래 함수를 보존하는지 확인합니다. 일반 값 변환을 PHI 복사로 표시해서는 안 됩니다.

`NeverDHighControlFlowTests`의 `HighIntegerSignedness.*`는 각 레지스터 또는 임시 지역 변수를 그 사용 대부분이 읽는 부호에 따라 부호 있음 또는 부호 없음으로 선언하는 후반 패스를 검사합니다. 랩어라운드 산술, 논리 시프트, 부호 없는 비교는 부호 없음을, 부호 있는 비교, 부호 있는 나눗셈, 산술 시프트, 부호 확장은 부호 있음을 지지하며, 정수가 아닌 사용이 하나라도 있는 지역 변수는 타입을 유지합니다. 생성된 C는 `-O0`과 `-O2`에서 정의되지 않은 동작 트랩을 켜고 실행하며, 부호 없음이 된 지역 변수의 부호 있는 비교를 포함해 독립적인 참조 산술과 비교합니다.

`NeverDHighControlFlowTests`의 `HighValueForward.*`는 HighC 작성기가 한 번만 쓰이는 값을 그 사용 위치로 접을 수 있는 경우를 검사합니다. 한 이름이 여러 SSA 값을 나타낼 수 있으므로 루프 조건은 루프가 대입하는 변수를 읽는 값을 유지하고, 다시 읽은 프레임 슬롯은 그 슬롯에 대한 저장을 넘어 값을 유지하며 다른 슬롯에 대한 저장은 넘어 접습니다. 사용 전에 원본이 다시 대입된 복사본은 그 값을 유지합니다. 각 경우는 `-O0`과 `-O2`에서 정의되지 않은 동작 트랩을 켜고 실행합니다.

`NeverDHighControlFlowTests`의 `HighCIntegerConversion.*`는 HighC 작성기가 C에 맡기는 정수 변환을 검사합니다. 바깥 변환이 유지하는 바이트를 유지하는 피연산자 안의 변환은 자체 캐스트를 출력하지 않고, 선언된 정수 지역 변수로의 대입과 return은 암시적으로 변환하며, 리터럴은 변환된 값으로 쓰입니다. 반면 포인터는 명시적 변환을 유지합니다. 메모리 저장은 대입처럼 변환되고, 타입이 지정된 더 넓은 매개변수로 전달되는 0 확장 인수는 그 확장을 유지합니다. 각 경우는 `-O0`과 `-O2`에서 정의되지 않은 동작 트랩을 켜고 기준 산술과 비교하여 실행합니다.

소스 투영은 이 정리 후에도 가변 인자 객체 목록을 다시 검증합니다. 빈 명령 주소 앵커는 허용하지만 숨겨진 효과나 제어 이동은 거부합니다. 동기화 정리는 동일하게 저장된 수신자의 단일 `int64_t` 또는 `uint64_t` 뷰를 허용하며, 축소·부동소수점 변환·주소 연산·재할당은 계속 거부합니다. Foundation 객체 집합과 정상 및 예외 잠금 해제 추적을 `-O0`와 `-O2`에서 모두 실행합니다.

## x64 네이티브 동기 예외

checked x64의 `DIV`/`IDIV`는 실제 프로세서 결과와 `#DE`를 사용합니다. KVM은 비공개 supervisor IDT/IST, WHP는 명시적인 예외 비트맵을 사용하며 원래 컨텍스트와 제공된 오류 코드를 전송 오류와 구분합니다. OS는 복구 가능한 이벤트를 소비한 뒤 계속 실행할 컨텍스트를 설치합니다. Windows 드라이버는 0으로 나누기와 몫 오버플로를 `STATUS_INTEGER_DIVIDE_BY_ZERO`로 변환하고 실제 SEH filter, `__finally`, 재시도를 실행합니다. `NeverDX64ExceptionTests`는 Unicorn 없이 빌드되며 `DriverWDMCPUException`은 원본 WDK 사례를 검증합니다. 사용할 수 없는 ARM64 호스트는 명시적으로 건너뜁니다.

## 단계적으로 보관하는 RAM 효과

`RAMTransaction`은 물리 실행 임대 아래에서 명령이 선언한 쓰기 범위의 물리적 합집합만 보관합니다. 결과 관찰자 호출 전에 원래 RAM을 복원하며 취소, 전송 오류, 관찰자 예외는 부분 RAM이나 레지스터를 공개하지 않습니다. CPU 예외는 RAM 복원 후에도 아키텍처 예외 상태를 유지합니다. ARM64 단일·쌍 저장도 같은 계층을 사용합니다. x64는 8/16/32/64비트 `XCHG`, `XADD`, `CMPXCHG`를 실행하며 LOCK 또는 암시적 잠금 형식에는 자연 정렬을 요구합니다. `NeverDRAMTransactionTests`는 호스트 CPU와의 결과 비교, 복원, 별칭, 권한을 검증하며 사용할 수 없는 플랫폼은 명시적으로 건너뜁니다. 장치와 병렬 SMP는 제외되며 CPU 스냅샷은 이미 확정된 RAM을 복원하지 않습니다.

`CMPXCHG8B`와 `CMPXCHG16B`는 KVM, WHP 및 checked Unicorn의 드라이버·사용자 프로필에서 원래 명령을 실행합니다. 비교 성공 여부와 관계없이 읽기와 쓰기 권한이 모두 필요하며, 폴트는 쓰기 접근으로 분류합니다. `CMPXCHG16B`는 메모리 접근 전에 16바이트 정렬을 검사하고 위반 시 `#GP(0)`을 보고합니다. 두 결과 콜백은 하나의 RAM 트랜잭션에 속하므로 어느 쪽에서든 중지하거나 예외가 발생하면 레지스터와 RAM 변경을 공개하지 않습니다. 잠금 없는 `CMPXCHG8B`는 페이지 경계를 넘을 수 있지만 잠금 연산은 자연 정렬이 필요합니다. `X64WideAtomicTests.cpp`는 호스트 원본 명령 결과와 네이티브 폴트, 별칭, 접두사, 주소 계산, 복구 후 재시도와 취소를 검증합니다. 자체 Windows 드라이버와 ring3 PE 픽스처가 두 폭을 실행하며 WDK 픽스처는 `_InterlockedCompareExchange128`도 실행합니다. CPU 모델은 `CMPXCHG16B`를 지원해야 합니다.

## 전체 x87 상태

`NeverDEmulationArch`는 ISA, 페이지 테이블과 FP 상태 배치를 소유하며 네이티브 및 Unicorn 전송이 공유합니다. x64 컨텍스트는 x87 제어, 상태, TOP, 물리 태그, 연산 코드, 명령/데이터 포인터와 8개의 80비트 레지스터를 보존합니다. `FP0`–`FP7`은 `RegisterValue`를 사용하고 스칼라 접근은 잘림을 거부합니다. `FPTag`는 물리 비어 있지 않음 비트맵입니다. `NeverDX64FPTests`는 모든 TOP, 정확한 연산의 호스트 FXSAVE/FXRSTOR 비교와 복원을 검사합니다. checked x87 명령 또는 모든 반올림 의미를 입증하지 않으며 없는 네이티브 호스트는 명시적으로 건너뜁니다.

`driver-strict`는 일치하는 Linux x64 host의 KVM과 Windows x64 host의 WHP를 지원합니다. `auto`는 해당 native transport를, cross-ISA는 Unicorn을 선택합니다. 명시적 Unicorn과 기존 V1 API는 portable software profile을 유지합니다. native 실행은 진입 전에 canonical address와 instruction effect를 검증하고, hardware가 없으면 fallback 없이 실패합니다. 지원되지 않는 instruction/OS behavior는 명시적 오류입니다. Windows x64 네이티브 CI는 Unicorn을 비활성화하고 필수 검사 359개를 모두 통과합니다. CPU 검사 131개, 내장 이미지 26개·WDK 이미지 46개·시나리오 사례 40개를 기본 및 재배치 주소에서 실행한 드라이버 결과 224개, SEH 경계 검사 4개를 포함합니다 ([`9d4c130c`](https://github.com/NeverSight/NeverD/actions/runs/36981864458)). native ARM64 실기 증거는 아직 없으며, 임의 driver나 Android/Darwin 호환성을 의미하지 않습니다.

위 네이티브 검증은 선언된 드라이버 진입점과 공개된 시나리오를 다룹니다. 아래의 기능별 회귀 테스트와 C API／CLI／Python 검사는 Windows 실행 결과가 명시된 경우 외에는 근거 범위가 Linux로 제한됩니다. 네이티브 사례 모음의 통과가 모든 테스트 변형의 Windows 검증을 뜻하지는 않습니다.

`executionCapabilities(Contract, ISA, Backend)`로 선택한 백엔드의 기능을 조회합니다. `NativeLegacyX64`는 네이티브 x64 드라이버 실행을 나타내며, `NeverDNativeDriverTests`는 기존 드라이버 모음을 검증합니다. 이 테스트는 Unicorn을 비활성화한 빌드에서도 실행할 수 있습니다.

기존 CI 워크플로는 일반 테스트 프로필 전에 전체 에뮬레이션 테스트 디렉터리를 실행하고 검색 목록, JUnit 결과 및 CTest 로그를 `emulation-focused`에 저장합니다. 다른 모듈의 실패가 이 실행을 막지 않습니다. 사용할 수 없는 하드웨어와 선택적 드라이버 자료는 명시적으로 건너뛰며, 소프트웨어 실행이나 컴파일 성공은 네이티브 실행의 증거가 아닙니다.

Linux의 `NeverDUnicornDeadlineTests`는 pthread 스케줄링을 제어해 실제 타이머 스레드가 게스트 진입 전에 완료되도록 합니다. x64, ARM32 및 ARM64에서 진입 전 취소가 게스트에 영향을 주지 않고 다음 실행이 독립된 예산을 사용하는지 검증합니다. 공개 엔진 API를 사용하며 엔진 내부 상태는 변경하지 않습니다.

`NeverDX64ExceptionTests`의 `X64StateTransition`은 네이티브 CPU에서 독립적인 RAM 읽기와 CR8 읽기를 수행합니다. TLS 기준 주소와 권한 수준을 번갈아 변경하고, 반복되는 나눗셈 예외 후 재개하며, 취소된 진입 후 TLS를 변경합니다. 네이티브 상태 전송을 바꾸면 해당 CTest 레이블과 별칭 재매핑, CPU 컨텍스트, FP 상태, 원본 드라이버 결과 비교를 함께 실행해야 합니다. KVM/WHP를 사용할 수 없으면 명시적으로 건너뜁니다.


`NeverDKvmRunTests`는 `/dev/kvm` 없이 `KvmRunControl`의 빌린 전송 콜백을 검증합니다. `StateTransfersUseTheEntryThreadAndPrepareOnceAcrossRetries`는 준비, 수집과 가로챈 호스트 진입이 같은 스레드를 사용하며 중단 후 재시도 중에도 준비를 한 번만 수행하는지 확인합니다. 다른 사례는 진입 없는 준비 실패, 수집 실패, 준비 중 정지와 활성 진입 취소를 검증한 뒤 새 실행이 이전 콜백을 재사용하지 않는지 확인합니다. 실제 취소, RAM 롤백, 예외와 기존 드라이버 테스트도 계속 포함해야 합니다. `SequentialEntriesReuseWorkerWithoutRetainingPriorTransfers`는 같은 기한 내의 여러 진입이 작업 스레드를 재사용하고 각 전송을 한 번만 수행하며 이전 상태 패킷을 변경하지 않는지 검증합니다.

`KvmHandoffPolicy`는 각 폴링 대기를 8 μs로 제한하고 연속 두 번 실패하면 블로킹 대기로 전환하며 256번의 인계 후 다시 시도합니다. 호출 스레드와 작업 스레드는 각각 적응하며 호출 스레드는 원래 기한과 중지 토큰도 확인합니다. 원자적 준비 플래그는 스케줄링 힌트일 뿐이며 패킷, 콜백 수명, 취소 확인은 계속 뮤텍스로 관리합니다. `NeverDKvmRunTests`는 무효 폴링의 상한, 복구, 상대 지연 변화, 패킷 재사용 전 취소 확인을 검사합니다.

KVM x64/ARM64는 `KvmRunControl`을 통해 같은 전용 vCPU 작업 스레드에서 상태 준비, `KVM_RUN`, 상태 캡처를 수행합니다. `EINTR` 재시도에도 준비는 한 번이며 취소나 캡처 실패는 게시할 수 없습니다. `KvmAArch64Machine.cpp`의 주소 변환 유지와 전체 스칼라·벡터 전송도 하나의 단일 단계 기한을 공유합니다. 호출 스레드는 완료 확인 후 커밋하며 ISA 해석, RAM 트랜잭션, OS 정책과 관찰자를 담당합니다. 네이티브 ARM64 실기 증거는 아직 없습니다.

`ReusesCapturedStateAndInstallsHostChangesAcrossFaultsAndStops`는 호스트가 일반 레지스터, 첫 번째와 마지막 XMM 레지스터, MXCSR 및 x87 제어어를 변경한 뒤 연속 실행과 실제 CPU 저장을 검증합니다. 정지된 진입 이후의 실제 `FXSAVE64` 바이트로 모든 물리 80비트 레지스터, TOP, 태그, 연산 코드와 포인터를 확인하며 반복 나눗셈 예외도 재사용을 무효화합니다. 이 머신 경계 테스트는 checked 프로필에 추가 x87 명령을 허용하지 않습니다.

`NeverDKvmStateTransferTests`는 실제 KVM 실행 후 레지스터 또는 XSAVE 읽기 실패를 주입하고 변경되지 않은 입력으로 재시도합니다. 독립적인 정수와 패킹된 바이트 결과로 수집 실패 후 이미 진행된 네이티브 상태를 재사용하지 않는지 확인합니다. 이 실행 파일만 `ioctl`을 래핑하며 네이티브 호스트가 없으면 명시적으로 건너뜁니다.

`NeverDKvmStateTransferTests`는 실제 KVM에서 `KVM_CAP_SYNC_REGS` 미지원, 개별 지원, 동시 지원 및 조회 실패를 검증합니다. `SynchronizedCapturesRemoveOnlySupportedReadIoctls`는 실제 읽기 횟수와 연속 스텝 뒤의 전체 CPU 상태를 확인합니다. `CancelledWarmEntryRequiresFreshSpecialStateOnRetry`는 취소 후 특수 레지스터를 다시 읽도록 요구합니다. 캡처 실패, 정수/SIMD 재시도, 추측 RAM 롤백, 예외 우선순위에도 같은 기능 행렬을 적용하며 네이티브 실행이 불가능하면 명시적으로 건너뜁니다.

Checked ARM64는 하나의 완전한 상태 커밋 경계를 사용합니다. `Registers.def`가 39개 스칼라 필드와 32개 128비트 벡터를 정의하며 `captureAArch64State`는 모든 읽기, 선언된 폭과 NZCV 정규화를 완료한 뒤 한 번에 게시합니다. Unicorn/KVM/WHP/HVF는 TPIDR_EL0, TPIDRRO_EL0, TPIDR_EL1, FPCR, FPSR를 포함한 같은 상태를 전송합니다. 네이티브 어댑터는 CPACR_EL1로 FP/SIMD를 활성화합니다. 읽기 실패나 진입 취소 시 호출자의 전체 상태가 보존됩니다.

ARM64 KVM/WHP/HVF 초기화는 전용 `AArch64MachineProbe.def` 프로그램을 실행합니다. NOP, 양의 무한대 방향으로 반올림하는 FP32 덧셈, 두 레인의 SIMD 덧셈입니다. 각 단계에서 39개 스칼라 필드와 32개 벡터를 모두 비교하여 TLS, NZCV, 결과 상위 비트 초기화, FPCR/FPSR 보존 및 누적 상태를 확인합니다. 감독자 전용 모니터 메모리와 하나의 전체 마감 시간을 사용합니다. 이 검사는 제한된 초기화만 검증합니다. Linux ARM64 KVM과 Windows ARM64 WHP의 워크로드 검증은 아직 남아 있습니다. macOS 네이티브 결과는 [HVF 가이드](macos-hvf.md)에 기록되어 있습니다. 이 프로그램에는 키가 비활성화된 A/B 반환 주소 서명 및 인증과 보호되지 않은 페이지의 네 가지 BTI 명령도 포함됩니다.

프로브는 `MRS CTR_EL0`를 두 번 실행하고 `DC CVAU`, `DSB ISH`, `IC IVAU`, `ISB`를 실행하여 캐시 구성의 안정성과 전체 상태를 확인합니다. Checked EL0/EL1은 원래 명령어, 이름이 있는 기본 DSB 옵션, ISB SY를 허용합니다. CTR은 선택한 가상 CPU에서 읽으며 전송 방식에 따라 다를 수 있습니다. 캐시 대상은 현재 권한으로 읽을 수 있는 일반 RAM이어야 하며 비정렬 주소와 별칭도 허용합니다. 다른 대상은 미지원으로 거부하고 캐시 유지 작업은 데이터 읽기/쓰기 관찰 이벤트를 만들지 않습니다. 투영은 명령 실행의 일관성을 유지하지만 개별 캐시 내용이나 병렬 하드웨어 SMP를 모델링하지 않습니다. `NeverDAArch64CacheTests`는 전체 상태, 읽기 전용 페이지 끝, 거부, 중지, 컨텍스트, 예산 및 페이지를 넘는 RW/RX 별칭을 통한 guest 코드 갱신을 검증합니다. 사용할 수 없는 KVM/WHP 호스트는 명시적으로 건너뜁니다.

x64 KVM/WHP/HVF 네이티브 초기화는 비공개 supervisor 페이지에서 `X64MachineProbe.def`를 실행합니다. 하나의 기한 안에 NOP, 양의 무한대 방향으로 반올림하는 FP32 덧셈, 두 레인 SIMD 덧셈, FS/GS 로드와 CS/SS/CR8 읽기를 수행하며 각 단계에서 전체 스칼라, XMM, 물리 x87 및 제어 상태를 비교합니다. x64와 ARM64 검사는 물리 메모리의 독점 실행 임대를 요구합니다. `MemoryProjection`은 캐시 식별 정보(ISA, 주소 공간, 매핑 세대, 권한, 모니터 구성)와 ISA별 확정된 페이지 테이블 루트 이력을 소유합니다. 비공개 바이트를 다시 쓰기 전에 캐시를 무효화하므로 실패한 재구축의 부분 테이블이나 호출자의 오래된 루트를 재사용할 수 없습니다. 이 검사는 제한된 초기화만 검증합니다. Linux ARM64 KVM과 Windows ARM64 WHP의 워크로드 검증은 아직 남아 있습니다. macOS 네이티브 결과는 [HVF 가이드](macos-hvf.md)에 기록되어 있습니다.

공유 XSAVE 디코더는 표준 형식과 압축 형식의 SSE 초기 상태를 구분합니다. XSTATE_BV[1]이 0이면 두 형식 모두 XMM을 초기화하지만 표준 형식은 MXCSR을 읽고 검증하며 압축 형식은 MXCSR을 초기화합니다. `X64XsaveCases.def`는 독립적인 데이터 배치와 직접 작성한 호스트 XRSTOR 프로그램을 제공합니다. `X64XsaveTests.cpp`는 거부 시 상태의 원자성을 확인하고 호출자의 FP/SSE 상태를 보존하면서 두 형식을 실제 호스트 실행과 비교합니다. 호스트 아키텍처나 필요한 명령 기능을 사용할 수 없으면 명시적으로 건너뜁니다.

`X64FPState.def`는 압축 AVX, AVX-512, CET_U/CET_S, AMX 전송 배치와 구성 요소의 64바이트 정렬을 선언합니다. 존재하는 확장 데이터는 모두 0인 초기 상태여야 하며, 없는 구성 요소의 데이터와 정렬 패딩은 상태를 정의하지 않습니다. 배치 비트가 오프셋을 결정하고 알 수 없는 배치, 초기 상태가 아닌 데이터, 잘못된 길이는 공개 전에 실패합니다. `CompactedOffsetsFollowLayoutRatherThanPresentBits`, `WideLayoutIgnoresAbsentComponentsAndAlignmentPadding`, `InitialCETComponentsDoNotHideFPState`, `InitialWideComponentsDoNotHideFPState`가 872바이트와 10752바이트 WHP 패킷을 검증합니다. 이 전송 지원은 해당 확장 명령 실행을 허용하지 않습니다.

`WhpXsaveRegisters.def`는 이름이 있는 x87/SSE 제어 레지스터로 완전한 XSAVE 패킷을 보완합니다. 마지막 연산 코드와 명령/데이터 포인터를 명시적으로 쓰고 호스트에서 읽습니다. 패킷의 0 필드는 보완할 수 있지만, 0이 아닌 메타데이터 충돌이나 공통 제어값 불일치는 상태 공개 전에 실패합니다. `NamedMetadataRestoresOmittedPacketFields`는 전체 FP 데이터를 유지하면서 누락 필드를 검증합니다.

네이티브 `FOP/FIP/FDP`는 호스트 x87 저장·복원 규칙을 따릅니다. 마스크되지 않은 대기 예외가 없으면 AMD는 이 필드를 0으로 만들 수 있으며 스냅샷은 관측값을 유지합니다. `X64MachineProbe.def`와 정밀 NOP/컨텍스트 테스트는 일관된 대기 예외를 설정하여 모든 필드를 유효한 상태에서 차이를 숨기지 않고 비교합니다. 호스트 프로세스 FXRSTOR64/FXSAVE64 참조는 두 상태를 검사하며, 백엔드는 호스트 결과를 입력 메타데이터로 대체하지 않습니다.

`NativeGuestRAMDistinguishesEntryFromCaptureLoss`는 실제 게스트 FXSAVE64가 RAM에 저장한 전체 FP/SSE 상태를 호스트 XSAVE 결과와 비교합니다. 두 API 모두 직접 설치와 게스트 내부 FXRSTOR64를 기본 포인터 저장 기능 및 명시적으로 선택한 호스트 지원 설정에서 검사합니다. 진입, 게스트 실행, 캡처 경계를 구분하며 값을 보정하지 않고 불일치를 실패로 유지합니다. 경계 행렬은 대기 중인 마스크되지 않은 x87 예외도 검사하며, 호스트 프로세스의 FXRSTOR64/FXSAVE64 참조 결과와 프로세서 공급업체를 기록하여 조건부 포인터 저장 의미와 WHP 전송 동작을 구분합니다.

공통 `encodeX64XsaveState` / `decodeX64XsaveState` 코덱은 표준·압축 FP/SSE 패킷, 물리 TOP 순환, 누락된 구성 요소의 초기 상태 및 원자적 검증을 소유합니다. WHP는 완전한 XSAVE API를 사용하며 `WHvGetVirtualProcessorState` / `WHvSetVirtualProcessorState`를 우선하고 이전 XSAVE API를 호환 경로로 사용합니다. 이전 개별 x87 레지스터 인터페이스는 완전한 패킷을 대체할 수 없습니다. 초기 상태가 아닌 확장 구성 요소, 잘못된 헤더·제어 값 및 잘린 캡처는 명시적으로 실패합니다. WHP 매핑 실패는 진단을 위해 HRESULT, GPA 및 크기를 보존합니다.

`CheckedX64Instructions.def`는 기존 CPU 백엔드에서 8/16/32/64비트 부호 없는 `MUL`과 `CBW/CWDE/CDQE/CWD/CDQ/CQO`를 허용합니다. `NeverDX64IntegerTests`는 독립적인 `X64IntegerCases.def` 인코딩과 예상값을 사용하여 두 권한 수준에서 부분 레지스터 보존, 32비트 제로 확장, 곱의 상위·하위 결과, 정의된 CF/OF 및 부호 확장 시 플래그 보존을 검증합니다. 일반 RAM 곱셈은 전체 접근 범위의 권한 검사와 읽기 관찰 콜백을 유지하며, 오류나 관찰 콜백의 중지는 암시적 출력 레지스터와 PC를 보존합니다. 장치 피연산자는 지원하지 않습니다. checked Unicorn에서도 실행하며 사용할 수 없는 네이티브 백엔드는 명시적으로 건너뜁니다.

`X64Integer.BitScan*`는 독립 인코딩과 비트 위치 기대값으로 폭, 0 입력, 레지스터 중첩, 정의된 플래그, 페이지 경계, 관찰자 중단, 메모리 결함, 잘못된 LOCK 및 장치 입력을 검사합니다. 0 입력의 목적지와 미정의 플래그에는 공통값을 가정하지 않습니다. 7개 사례를 두 권한 수준에서 실행하며 KVM/WHP 네이티브 검증은 해당 호스트의 14개 결과를 모두 요구합니다. 사용할 수 없는 플랫폼은 명시적으로 건너뜁니다.

`X64BitInstructions.def`는 16/32/64비트 레지스터 및 일반 RAM의 `BT/BTS/BTR/BTC`를 허용합니다. 레지스터 비트 인덱스는 피연산자 너비의 부호 있는 값으로 전체 워드를 선택하며, 즉시값은 기준 워드 안에 머뭅니다. 주소 너비에 따른 절단은 FS/GS 기준 주소를 더하기 전에 적용됩니다. 프로세서가 CF와 쓰기 값을 제공하고, `RAMTransaction`은 관찰 콜백이 수락할 때까지 결과를 비공개로 유지합니다. 전체 범위 권한 검사는 독립 페이지 할당과 별칭을 포함하며, 중지·콜백 실패·페이지 접근 거부 시 원래 CPU와 RAM을 보존합니다. LOCK은 자연 정렬된 메모리 수정 형식만 허용하며 MMIO와 하드웨어 병렬 SMP는 지원하지 않습니다. `X64BitStringTests.cpp`는 독립 인코딩을 실제 x64 호스트 실행과 비교하고 음수 인덱스, 너비 절단, 페이지 경계 접근, 취소, 잘못된 LOCK 형식을 검사합니다. [Intel 명령어 참조](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)를 참고하세요.

`X64StringInstructions.def`는 일반 RAM의 8/16/32/64비트 `MOVS/STOS/LODS`를 관리하며, `CLD/STD`는 다른 플래그를 보존하면서 방향만 바꿉니다. REP의 각 요소는 관찰 전에 전체 피연산자를 검사하고 재개 경계에서 확정됩니다. 후속 오류가 발생해도 완료한 요소는 유지되며, 중지나 콜백 예외는 현재 요소를 변경하지 않습니다. FS/GS는 주소 폭을 자른 뒤 소스에만 더합니다. AL/AX 로드는 상위 비트를 보존하고 EAX 로드는 0으로 확장합니다. 32비트 주소 모드에서 반복 횟수가 0이면 카운터 상위 비트가 0이어야 하며 MOVS/STOS의 참여 주소 레지스터도 동일합니다. 그렇지 않으면 실제 CPU 구현마다 결과가 다릅니다. MOVS/STOS/LODS의 REPNE 형식과 STOS/LODS 장치 피연산자는 아직 지원하지 않습니다. `X64StringTransferTests.cpp`는 독립적인 호스트 명령으로 폭, 방향, 중첩, 0회 반복을 비교하고 권한, 별칭, 주소 순환, 오류와 재개도 검사합니다. 자체 WDK 리소스 드라이버는 `driver_resource_strings.def`로 STOS/LODS의 네 폭을 모두 실행합니다.

`X64StringInstructions.def`는 일반 RAM의 8/16/32/64비트 `CMPS/SCAS`와 `REPE/REPNE`도 관리합니다. 각 요소는 관찰 전에 전체 읽기 범위를 검사하고 여섯 산술 플래그를 갱신하며 첫 종료 조건에서 멈춥니다. 데이터 오류는 이번 연속 REP 시작 시점의 플래그를 복원하면서 완료된 포인터와 카운터 변경을 유지합니다. 공개 API로 재개하면 게시된 CPU 상태에서 다시 시작합니다. 중지와 관찰 예외는 현재 요소를 변경하지 않으며 조기 종료 후 다음 요소를 읽지 않습니다. FS/GS는 CMPS 소스에만 적용되고 SCAS는 누산기와 사용하지 않는 소스 레지스터를 유지합니다. 장치 피연산자와 모호한 32비트 0회 반복 상위 비트는 제외됩니다. `X64StringComparisonTests.cpp`는 독립 호스트 명령으로 플래그, 방향, 별칭, 주소 순환, 권한과 복구를 비교하고 Linux x64 신호로 실제 오류 시점의 레지스터를 검사합니다. 자체 WDK 리소스 드라이버는 `driver_resource_strings.def`로 네 폭의 두 조건 반복 형식을 실행합니다. [Intel 명령 참조](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)를 참고하세요. Linux 네이티브 검증은 첫 요소 실행 전후의 오류를 검사하며, Intel의 진입 flags 복원과 Hyper-V의 AMD EPYC 7763에서 관측한 마지막 비교 flags 유지를 구분합니다([네이티브 관측](https://github.com/NeverSight/NeverD/actions/runs/37202522130)). 알 수 없는 CPU 제조사는 명시적으로 실패합니다. checked 게스트는 모든 백엔드에서 진입 flags를 복원합니다.

활성 WHP CPU는 하나의 네이티브 파티션을 공유하며 마지막 해제와 재생성은 같은 레지스트리 잠금으로 직렬화합니다. `WhpResourceCache.h`는 협력 실행용 VP 0을 재사용하며 논리 CPU를 전환하기 전에 해당 VP와 매핑을 해제합니다. 병렬 CPU는 별도의 VP와 전용 GPA 영역을 유지합니다. 레지스터 전송, XSAVE 및 취소는 각각의 VP를 대상으로 합니다. x64는 호스트의 기본 XSAVE 기능 집합을 유지하고 `WHvGetPartitionProperty`로 실제 구성을 검증합니다. 기본 스케줄링은 협력 방식입니다.

`NeverDX64FPTests`는 전체 79개 시작 상태 손상 위치와 독립적으로 어셈블한 `X64ProbeCases.def`의 네이티브 실행, 단일 기한 및 게스트 RAM 보존을 검사합니다. `NeverDProjectionCacheTests`는 호출자 변경, ISA 순서, 루트 이력, 권한/모니터 구성, 매핑 세대, 주소 공간 식별 및 재구축 실패를 검사합니다. `NeverDRunControlTests`의 `WhpXsaveTests.cpp`는 새 API와 이전 API 패킷, 모든 TOP, 크기 범위 및 실패 시 상태 보존을 검사합니다. 이 메모리 프로토콜 테스트는 네이티브 WHP 증거를 대체하지 않으며 사용 불가능한 네이티브 전송은 명시적으로 건너뜁니다.

XSAVE 검증 진단은 크기 조회, 로컬 데이터 준비, 캡처 데이터 디코딩을 구분하고 API 이름, 반환 바이트 수, 용량, 제한된 헤더·제어 필드를 보존합니다. 독립적인 예상값은 `WhpHostFailureCases.def`에 있으며 게스트 레지스터 데이터는 출력하지 않습니다. `InvalidInputReportsPreparationWithoutHostMutation`은 잘못된 입력이 호스트를 호출하거나 호스트 데이터를 바꾸지 않는지도 검증합니다. 공유 ISA 코덱이 검증을 전담합니다.

WHP의 기능 조회, 파티션/가상 CPU 초기화, 레지스터/XSAVE 전송 및 실행 중 발생한 호스트 API 오류는 HRESULT와 `WhpProtocol.def`에 선언된 API 이름을 보존합니다. 기능 조회 실패는 형식이 지정된 사용 불가 결과를 유지합니다. `WhpHostFailureCases.def`는 취소와 동시에 발생한 호스트 오류 및 최신/레거시 XSAVE 조회·설치·캡처 실패에 대한 독립적인 예상 결과를 제공합니다. Windows 전용 CI는 네이티브 210건 통과를 요구합니다. 매핑 16건, 시작 2건, FP/컨텍스트 10건, 공유 CPU 7건, 정수 8건과 `NativeInstallRetainsFPStateBeforeAnyGuestExecution`의 두 API 변형입니다. 마지막 두 테스트는 게스트 실행 전에 전체 FP/SSE와 독립적으로 읽은 메타데이터를 비교합니다. 등록 누락, 건너뛰기, 비활성화 또는 미실행은 네이티브 증거 감사 실패로 처리됩니다. 추가 26개 검사는 두 권한 수준의 모든 `X64BitStringTests.cpp` 사례를 포함합니다. Windows PE64는 WHP 프로세스 64개와 독립 네이티브 Windows 대조 11개를 필수로 실행합니다.

`NeverDMemoryLifecycleTests`는 Unicorn과 독립적으로 빌드되며 네이티브 전용 구성에도 등록됩니다. Unicorn을 끄면 전용 소프트웨어 투영/장치 사례는 명시적으로 건너뛰지만, 호스트에 맞는 공유 CPU 사례는 유지됩니다. `WhpMemoryTests.cpp`는 `WhpMemoryCases.def`의 16개 사례로 네이티브 메모리 API를 분리합니다. 페이지/투영 크기, 공유/독립 할당, 미접근/상주 바이트, 첫 가상 프로세서의 존재 여부를 확인합니다. 각 사례는 두 논리 소유자를 유지하면서 매핑된 파티션을 반복 전환하고, 비활성 소유자를 제거한 뒤 남은 매핑을 다시 만들지 않고 사용할 수 있는지 확인합니다. 실제 매핑 오류는 HRESULT를 보존하며 테스트를 실패시킵니다. 이는 메모리 API 증거이며 명령 실행 증명은 아닙니다.

`X64MachineProbe.def`의 시작 진단은 실패한 명령과 불일치하는 모든 스칼라, TLS, 권한, x87 제어 필드, 물리 FP 레인 및 XMM 워드를 나열하고 예상값과 관측값을 보존합니다. `DiagnosticIdentifiesStepFieldAndBothValues`는 독립적인 예상 메시지로 검증합니다. 상태 비교는 완전한 일치를 계속 요구하며, 진단은 전송 손실과 명령 실행 문제를 구분합니다. 실패한 네이티브 프로브는 통과로 처리하지 않습니다.

`WhpResourceTests.cpp`는 캐시 재사용, 교체 전 제거, 실패 복구, 기한과 중지의 경합을 검증합니다. `LogicalCPUSwitchingRestoresPhysicalFPAndTLS`는 두 권한 모드에서 두 머신을 번갈아 실행하고 독립적인 물리 x87/XMM 및 FS/GS 상태를 확인한 뒤 한 머신을 제거하고 나머지를 재개합니다. Windows CI는 두 권한 모드의 WHP 사례를 모두 요구합니다.

`NEVERD_ENABLE_SEMANTIC_TESTS`의 기본값은 `ON`이며 `unittests/semantic`의 테스트 그룹과 통합 실행 대상을 제어합니다. Unicorn 없이 네이티브 CPU 테스트를 빌드하려면 `BUILD_TESTING=ON`을 유지하고 `NEVERD_ENABLE_SEMANTIC_TESTS=OFF`와 `NEVERD_EMULATION_BACKEND_UNICORN=OFF`를 설정합니다. 적절한 SDK 헤더가 있는 Windows ARM64/MSVC를 포함하여 네이티브 KVM/WHP 테스트를 계속 빌드할 수 있습니다. Windows ARM64에서 Unicorn을 활성화하려면 ARM64 LLVM-MinGW 도구 모음이 필요합니다. 이 빌드 분리는 ARM64 네이티브 실행 검증을 의미하지 않습니다.

네이티브 CPU 전용 CI는 고정 버전의 Capstone 소스를 초기화하고 검증된 LLVM 패키지를 사용합니다. `NEVERD_ENABLE_SEMANTIC_TESTS=OFF`와 Unicorn 어댑터 비활성화를 함께 설정하면 CPU 테스트의 구성, 빌드 및 링크에 Unicorn 소스가 필요하지 않습니다. 서명 데이터와 외부 코퍼스도 필요하지 않습니다. 기본 CI에서는 전체 의미론 테스트 그룹을 계속 활성화합니다.

`ci.yml`의 수동 프로필 `native_cpu_only`는 `native_cpu_backend=whp`로 Windows x64(기본값)를, `native_cpu_backend=kvm`으로 Ubuntu x64를 선택합니다. `NativeCPUTests.def`는 CPU·프로세스 요구 사항을 공유하고 백엔드 전용 대상과 사례를 별도로 선언합니다. `run_native_cpu_ci.py --require-whp` 또는 `--require-kvm`은 호스트를 확인하고 모든 대상을 빌드한 뒤 CTest를 실행하며 목록, JUnit, 로그와 결과별 수를 보존합니다. CTest가 성공해도 필수 사례가 없거나 건너뛰면 실패합니다. CI는 Unicorn을 비활성화하고 `--with-drivers`는 선택한 백엔드에서 동일한 원래 주소·재배치 드라이버 집합을 요구합니다. 컴파일과 초기화 탐색은 게스트 실행이나 ARM64 검증을 입증하지 않습니다. Ubuntu 프로필은 업스트림 서명된 Clang/LLD 21 패키지를 사용합니다. Clang 18/19의 CR8 선언은 고정된 WDK 헤더와 충돌합니다. Linux 네이티브 검증은 CMake 4.2.3을 사용합니다. `NeverDNativeDriverTests`는 `NO_PRETTY_VALUES`를 지정하여 매개변수 진단 출력과 관계없이 CTest가 선언된 사례 이름을 유지하도록 합니다.

네이티브 CI는 빌드 전에 `sccache --zero-stats`를 실행합니다. 탐색에 실패하면 C/C++ 컴파일러 실행기를 해제하고 기존 컴파일러 설정과 필수 테스트 목록을 유지합니다. 구성 또는 빌드 실패는 여전히 작업 실패로 처리합니다.

KVM 검증은 스스로 종료하지 않는 실제 vCPU의 취소와 `KvmStateTransferCases.def`의 상태 전송 결과 48개를 요구합니다. ioctl 캡처와 선택적 기능 질의 실패가 포함됩니다. 추가 동기화 레지스터 모드는 호스트가 지원할 때 실행하며, 지원하지 않으면 명시적으로 건너뜁니다. 안정적인 매개변수 이름은 ioctl 숫자나 튜플 형식에 의존하지 않습니다. 프로토콜 테스트는 네이티브 실행을 보완하며 대체하지 않습니다.

`native-host-probe.yml`은 Linux와 Windows x64/ARM64 호스팅 runner에서 독립적인 `probe_native_host.py`를 실행합니다. `NativeHostProbe.def`는 기능 조회, VM/vCPU 생성 및 정리 증거의 순서를 선언합니다. 보고서는 소스/바이너리 해시, 네이티브 호스트 ISA와 각 호스트 상태 코드를 보존합니다. `setup_ready`는 초기화만 증명하며 게스트 명령어는 실행하지 않습니다. API/장치 기능 부재는 `unavailable`로 기록하고 빌드, 초기화, 정리, 시간 초과 및 잘못된 증거는 작업 실패로 처리합니다. ARM64 호스트 가용성은 실행마다 확인해야 하며, 이 프로브는 ARM64 워크로드 검증을 대신하지 않습니다. 두 Linux 워크플로는 `prepare_kvm_ci.py`로 기존 KVM 문자 장치의 접근 권한을 현재 호스팅 runner 계정에만 부여하고 장치 식별 정보와 권한을 기록합니다. 로컬 및 자체 호스팅 환경은 거부하며 없는 장치를 만들지 않습니다.

`windows-alignment-oracle.yml`은 `check_windows_alignment.py`와 `WindowsAlignmentCases.def`로 독자적인 x64 Windows 예외 관측 72개를 수집합니다. 정렬을 요구하는 SSE 형식 아홉 가지에 대해 비정렬 주소/권한 사례 일곱 가지와 정렬되었지만 접근할 수 없는 페이지 대조 사례를 실행합니다. 예외 코드, 인수, 장애 PC, 저장된 컨텍스트, 원시 출력, 소스/바이너리 해시를 보존하고 입력과 RAM이 바뀌지 않았는지 확인합니다. 이는 OS 동작의 근거이며 KVM/WHP 실행 검증이나 SEH 지원 추가를 의미하지 않습니다.

`native_cpu_only=true`와 `native_driver_tests=true`를 지정하면 Unicorn 없이 `NeverDNativeDriverTests`를 활성화합니다. 구성 전에 `build_wdk_driver_fixtures.py`가 공식 Microsoft WDK/SDK 10.0.26100.6584 패키지 전체의 SHA-256을 검증하고 원본 소스에서 일반/CFG/DBG 드라이버 이미지 68개를 다시 빌드합니다. `WDKDriverFixtures.def`는 패키지 식별자, 컴파일러·링커 인수와 픽스처 연결을 선언합니다. 수정하지 않은 Microsoft 파일과 라이선스는 로컬 빌드/캐시 디렉터리에 보관하며 CI는 빌드 메타데이터와 로그만 업로드합니다. 매니페스트에는 도구 버전, 명령, 소스·헤더 해시와 출력 이미지 해시를 기록합니다.

`NativeDriverTests.def`는 `DriverBuiltinImages.def`와 `DriverBackendParityCases.def`의 135개 작업 전체에서 WHP 결과 270개를 요구합니다. 기본 이미지 27개, WDK 이미지 68개와 요청 시나리오 40개를 원본 및 재배치 주소에서 실행합니다. 전체 필수 목록은 `5085 CPU + 270 WHP + 32 SEH + 77 scheduling + 30 wait sets + 29 driver UNPACK + 6 clock reads + 4 image memory checks + 6 CPUID + 7 kernel snapshots + 10 pool captures + 4 DriverEntry caller checks + 126 driver environment checks + 116 driver API checks = 5802`입니다. 대기 집합 검사 30개는 이식 가능한 모델 사례 16개와 독자적인 네이티브 드라이버 사례 14개입니다. `run_native_cpu_ci.py --with-drivers`는 Unicorn을 끄고 정확한 목록과 JUnit 증거를 보존합니다. 필수 픽스처 누락이나 건너뛰기는 선택형 게이트를 실패시키며, 일반 빌드에서는 외부 픽스처가 선택 사항입니다. 고정 이미지의 예상 재배치 거부는 유지됩니다. ARM64 네이티브 게스트 실행은 아직 검증되지 않았습니다.

실제 WDK 목록은 `driver_device_queries.c`, `driver_file_objects.c`, `driver_file_handles.c`의 일반 및 CFG 버전도 빌드합니다. `DriverDeviceQueryTests.cpp`와 `DriverFileObjectTests.cpp`는 이식 가능한 호출자와 같은 검증으로 양쪽 계약, 기준 주소, 스케줄링 정책에서 참조 유지, 실패한 CREATE, 프로세스 신원, 마지막 핸들 CLEANUP 및 지연 CLOSE를 확인합니다. 세 계열 모두 네이티브 필수 검사에 포함되며 목록 검증은 `NEVERD_WDK_FIXTURE` 소스를 독립적으로 찾아 WDK 빌드 누락을 감지합니다.

`InterruptionRetainsPhaseCauseDeadlineAndLease`는 서로 다른 시작 명령 두 개 앞에서 기한 만료, 중지, 두 원인의 동시 중단을 주입합니다. 정확한 단계 진단, 메시지 소유 수명, 오류 타입과 원인 비트, 단계 간 동일한 기한, 메모리 소유권 해제를 검사합니다. 실제 전송 실패와 상태 불일치는 계속 구분합니다. 네이티브 x64 시작 검증 예산은 `5 s`이며 일반 게스트 기한과 단일 단계 유예는 유지됩니다.

`WhpResourcePolicy.def`는 ISA 검증 전 WHP x64 및 ARM64 리소스 생성에 별도의 `30 s` 기한을 부여합니다. 동기 호스트 설정이 끝나면 리소스를 공개하기 전에 기한을 확인합니다. 명령 프로브와 일반 게스트 기한은 각자의 제한을 유지합니다. `WhpResourceTests.cpp`는 초기화 중단의 타입과 원인 진단, 취소 후 폐기, 호스트 오류 우선순위 및 일반 실행 기한의 유지를 검사합니다.

`X64PopFlagsTests.cpp`는 두 권한과 `driver-strict`에서 허용된 플래그 입력 256개와 초기 상태 2개, 인코딩 9개, 입력 64비트 전체, 읽기 전용·실행 가능 별칭, 페이지 경계 오류와 복구, 관찰자 중단·실패, 장치 스택 거부, 후속 네이티브 명령 경계를 검사합니다. `X64PopFlagsOracle`은 x64 호스트에서 원본 명령을 독립 실행해 CPL3/IOPL0과 정확한 스택 소비량을 확인합니다. `driver_resource_flags.def`는 원본 WDK 리소스 드라이버가 두 피연산자 폭으로 플래그를 설정·해제·복원하도록 합니다. 전체 정수·제어·x87·SSE 상태를 보존하지만 게스트 TF/NT/AC/ID 지원이나 ARM64 네이티브 실행을 입증하지는 않습니다.

`X64StatusFlagsTests.cpp`는 `CLC/STC/CMC`, `LAHF/SAHF`, AH 입력 256개와 허용 플래그 조합, 모든 REX, 전체 CPU 상태, 메모리 보존, 관찰자 중단·오류, 저장 문맥 및 네이티브 ADC/저장 재개를 검사합니다. 잘못된 LOCK은 부작용 없이 거부합니다. 독립 호스트 명령 검증은 CPUID를 확인한 뒤 접두사 24종을 검사합니다. 원본 WDK 리소스 드라이버가 다섯 명령을 실행하며 필수 네이티브 결과 22개가 추가됩니다. 사용할 수 없는 호스트·ISA는 명시적으로 건너뜁니다. 이식 가능한 Unicorn 프로필도 같은 일곱 사례를 실행합니다. 의존 라이브러리 직접 테스트는 16/32/64비트 AH와 LOCK 동작, 명시적 REX 레지스터, 롱 모드 기능 미지원 거부를 검사합니다.

`X64UserProcessorTests.cpp`는 `X64UserProcessor.def`를 독립적으로 읽은 결과와 대조하여 `checked-user-x64-v1`이 KVM, WHP, checked Unicorn에서 제시하는 프로세서를 검사합니다: EAX 상위 비트와 ECX에 값을 넣은 10개의 CPUID 리프, 메모리 접근 없는 전체 레지스터 상태, REX 접두사가 붙은 CPUID, REP 요소와 처리된 서비스 명령을 포함한 알려진 리타이어 단계 수 이후의 RDTSC, NOP로서의 RDSSPD/RDSSPQ. CPUID에 붙은 REP, 피연산자 크기, 세그먼트 접두사는 효과가 생기기 전에 거부되며, 슈퍼바이저 프로필과 네이티브 `driver-strict`는 여전히 CPUID를 거부합니다. x86-64 기준선 밖에서 보고된 각 기능이 나타내는 명령은 게시된 `checked-user-x64-v1` 명령 목록이 허용해야 하며, 기준선의 x87, MMX 명령은 여전히 중지되어야 합니다. 사용할 수 없는 네이티브 전송은 명시적으로 건너뜁니다.

`X64UserStateTests.cpp`는 KVM, WHP, checked Unicorn에서 `checked-user-x64-v1`의 FXSAVE와 FXRSTOR를 검사합니다. 저장은 x87 명령이 건드리지 않은 상태의 32비트 포인터 배치를 쓰며 연산 코드와 포인터는 0이고 바이트 416–511은 그대로 둡니다. 복원은 이후의 저장이 그대로 재현하는 이미지를 불러옵니다. 정렬되지 않은 영역은 #GP를, 매핑되지 않은 페이지에 걸친 영역은 페이지 폴트를 일으키며 둘 다 효과가 생기기 전입니다. 복원은 0이 아닌 연산 코드, 명령 포인터, 데이터 선택자와 전송이 정확히 전달할 수 없는 마스크되지 않은 SIMD 예외를 거부하고, MXCSR 예약 비트에는 #GP를 일으킵니다. REP와 피연산자 크기 접두사, FXSAVE64, 슈퍼바이저 계약은 계속 거부됩니다.

`X64DoubleShiftTests.cpp`는 모든 허용 imm8/CL 횟수, 겹치는 레지스터와 확장 레지스터, 정의된 플래그, 페이지 경계 RAM 관찰, 취소, 권한·미매핑·장치 오류, LOCK·미정의 횟수 거부, 문맥 및 네이티브 ADC 재개를 검사합니다. 독립 호스트 검증은 원본 명령을 5,184회 실행하고 원본 WDK 드라이버의 프로브 12개가 레지스터와 RAM 형식을 검사합니다. 필수 네이티브 결과 145개가 추가됩니다.

`X64ScalarShiftTests.cpp`는 모든 바이트 횟수, 두 캐리 입력, 0·모든 비트 1·부호 있는 피연산자, 암시적 1 형식, AH/SPL 및 횟수 레지스터 별칭, 전체 CPU 상태, 정확한 RAM 범위, 관찰 콜백 롤백, 오류와 컨텍스트 재개를 검사합니다. 독립 네이티브 대조는 65,536회 실행을 확인합니다. WDK 리소스 드라이버에 독자적인 프로브 72개를 추가하며 KVM/WHP 검증은 이 명령군의 결과 769개를 필수로 요구합니다. 마스킹 후 횟수가 0일 때만 모든 플래그 보존이 보장됩니다. 0이 아닌 횟수로 `RCL/RCR`의 캐리 고리를 완전히 회전하면 피연산자와 CF는 유지되지만 OF는 미정의이므로 대조에서는 해당 비트만 제외합니다.

`X64LoopTests.cpp`는 독자적인 인코딩 21개, 카운터 순환, 4 GiB 이상의 부호 있는 상대 분기 대상, 전체 CPU/RAM 상태 보존, 관찰 취소, 별도 페이지에 걸친 명령 가져오기, 대상 가져오기 오류와 컨텍스트 복원을 검사합니다. 불완전한 명령은 실행 전에 거부하며 대상 가져오기 실패 시 완료된 분기의 카운터와 PC를 보존합니다. WDK 리소스 드라이버는 독자적인 프로브 12개를 추가합니다. KVM/WHP는 감독자, 사용자 및 드라이버 계약에서 이 명령군의 결과 379개를 필수로 요구합니다. 원래 호스트 명령 대조는 최대 1,008개 사례를 실행하고 횟수를 보고합니다. AMD의 `66H` 분기가 성립하면 호스트 OS의 예약된 낮은 주소를 향하므로 해당 형식은 낮은 대상을 명시적으로 매핑한 게스트 행렬에서 실행합니다. Intel과 AMD의 대상 너비 및 REX.W 우선순위를 별도로 검사합니다.

`X64BranchTests.cpp`는 16개 Jcc 조건과 상대 JMP, 9개 접두사 조합, 짧은/근거리 형식, 4 GiB 이상의 부호 있는 상대 대상, 전체 CPU/RAM 상태, 관찰자 중단/오류, 페이지 경계 디코딩, 대상 명령 인출 오류 및 컨텍스트 복원을 확인합니다. 독립 Intel 호스트 기준은 원래 명령을 9,792회 실행하며 AMD 낮은 대상 형식은 게스트에서 검사합니다. 두 디코더 모델 모두 완전/잘린 바이트를 검사하고 네이티브 프로브는 실패 시 결과 비공개를 확인합니다. 독자적인 WDK 리소스 프로브 4개가 드라이버 정책을 검사합니다. KVM/WHP 게이트마다 필수 결과 274개를 추가합니다. AMD 소프트웨어 모델 검증은 네이티브 AMD 또는 ARM64 실행 증거가 아닙니다.

`X64StackTests.cpp`는 9개 테스트군으로 42개 인코딩을 다루며 폭, 주소, 전체 상태, 관찰 순서, 취소, 권한, 페이지 경계, 물리 별칭, 오류 복구, 장치 거부 및 컨텍스트 복원을 검사합니다. 독립 호스트 기준은 원래 명령을 실행하고 WDK 리소스 프로브 6개는 드라이버 경로를 검증합니다. KVM/WHP 네이티브 게이트마다 필수 결과 1135개를 추가합니다. 사용할 수 없는 실행기는 해당 필수 네이티브 게이트 밖에서 명시적으로 건너뜁니다.

`X64FrameExitTests.cpp`는 14개 `LEAVE` 인코딩, 유효 접두사 순서, 전체 RBP 주소 지정, 전체 레지스터 상태, 읽기 전용 별칭, 페이지 경계 프레임 폴트와 복구, 권한, 관찰자, 잘못된 주소, 장치 거부 및 컨텍스트 재실행을 검사합니다. 독립 호스트 오라클이 원래 명령을 42회 실행하고 WDK 리소스 프로브 5개가 드라이버 실행을 검증합니다. 두 네이티브 게이트에 각각 필수 결과 379개를 추가합니다.

`X64FrameEntryTests.cpp`는 14개 인코딩, 중첩과 겹침, 물리 별칭, 쓰기 전용 검사, 페이지 경계 오류와 복구, 관찰자 취소, 권한, 접두사 거부 및 컨텍스트 재실행을 검증합니다. 독립 호스트 대조는 882개 정상 실행과 Linux x64의 84개 오류 실행에서 스택 바이트와 레지스터를 비교합니다. 전송 주입 테스트 2개는 취소·실패 롤백과 아키텍처 오류 반영을 구분합니다. WDK 리소스 프로브 6개는 원래 드라이버 명령을 실행합니다. 필수 결과가 KVM에 508개, WHP에 507개 추가됩니다.

`DriverSIMDSEHTests.cpp`는 원본 SSE 오류 여덟 종류를 지원되는 네 처분과 x87 수정 거부, 두 네이티브 계약, 일반/CFG WDK 이미지, 두 로드 주소로 실행합니다. 백엔드별 열 결과와 순수 커널 SSE 레코드 검사 세 개가 필수입니다. `driver_seh_simd.def`가 사례와 모드를 정의하고 비동기 언와인드 테이블이 오류 헬퍼를 포함합니다. Microsoft 커널 10.0.26100.9549의 명령 경로를 격리 실행하여 107,744개 분류와 8,192개 복원을 독립적으로 검증했습니다. 이는 전체 Windows 커널에서 드라이버를 실행한 증거가 아니며 ARM64 네이티브 KVM/WHP도 미검증입니다.

C SEH 범위는 끝 주소를 포함하지 않는 반개방 구간입니다. 유효한 `__C_specific_handler` 착지점이 보호 구간 안에 있을 수 있습니다. [LLVM 20.1.8](https://github.com/llvm/llvm-project/blob/llvmorg-20.1.8/llvm/lib/CodeGen/AsmPrinter/WinException.cpp#L600-L608)은 구간 끝에 `EndLabel + 1`을 기록합니다. Windows OS 모델은 원래 경계를 유지하며 재배치 후에도 실행 가능 여부, 소유 함수, 후속 실행 주소의 일치를 각각 검증합니다. `KernelSEHContinuationCases.def`는 원본 픽스처 배치를 보존하고 `ScopeEndLabelMayOverlapTheHandlerLandingPad`는 상수 처리기와 필터를 검사합니다. 관련 테스트는 끝 주소 제외와 잘못된 대상 거부 후 디스패치 상태를 소비하지 않고 재시도할 수 있음을 확인합니다. 이 순수 모델 검사는 Unicorn을 비활성화한 `NeverDNativeDriverTests`에서도 실행됩니다.

대상까지 스택을 해제할 때도 원래 범위 끝을 사용합니다. 처리기 대상이 `finally` 보호 구간 안에 남아 있으면 해당 범위를 벗어나지 않습니다. `FinallyRespectsRawScopeEndAtHandlerTarget`는 경계 양쪽을 검사하고 Windows x64에서는 `ntdll.dll!__C_specific_handler`와 직접 비교합니다. NeverD는 컴파일러가 생성한 범위를 수정하지 않습니다. Clang 20/21로 빌드한 원본 픽스처는 편향된 끝 주소가 선택된 대상을 포함하므로 `T`, `J` 모드에서 게스트 실패를 반환합니다. Clang 23 빌드는 두 정리 루틴을 모두 실행합니다. [LLVM 변경 #144745](https://github.com/llvm/llvm-project/pull/144745)는 기존 `+1` 편향을 제거합니다. 이 컴파일러별 결과는 백엔드 오류와 구분합니다.

빌드 목록은 모든 자체 WDM/KMDF C 픽스처와 선택적 WDK CMake 경로를 포함합니다. 공개된 각 `driver-*-scenario.json`은 `DriverBackendParityCases.def`에 일반 및 CFG 사례가 있으며 소스, 빌드 또는 시나리오 연결이 빠지면 목록 테스트가 실패합니다. `Original`은 시나리오의 로드 주소 재정의를 지우고 이미지의 기본 베이스를 확인하며 `Rebased`는 선언된 재배치 베이스를 확인합니다. 드라이버 소유 IRP 시나리오는 자식 요청을 의도적으로 취소하므로 정상 정리 후에도 `DriverNativeOutcomes.def`는 예상된 전체 실패 결과를 유지합니다.

```bash
python3 scripts/build_wdk_driver_fixtures.py \
  --output build-driver-fixtures --cache build-driver-packages
cmake -S . -B build-native -G Ninja \
  -C build-driver-fixtures/fixtures.cmake \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=ON \
  -DNEVERD_ENABLE_SEMANTIC_TESTS=OFF \
  -DNEVERD_EMULATION_BACKEND_UNICORN=OFF
```

`NeverDAArch64StateTests`는 모든 스칼라 필드와 벡터의 두 워드 손상, 권한 변경, 부동소수점 미실행 및 전송 오류 진단 보존을 검사합니다. `NeverDAArch64FPTests`의 `OriginalProgramChecksCompleteStateAndOneDeadline`은 독립적으로 어셈블한 `AArch64ProbeCases.def` 명령을 실제 전송에서 두 권한으로 실행합니다. 테스트는 PC와 무관한 명령을 게스트 코드로 옮기며 모니터 페이지의 사용자 접근을 허용하지 않습니다. Unicorn 실행과 명시적 native 건너뛰기는 native ARM64 시작 증거를 대신하지 않습니다.

`CheckedAArch64Instructions.def`와 `AArch64InstructionEffects`는 EL0/EL1에서 제한된 기본 FP32/FP64 연산·비교·이동과 고정 폭 SIMD를 허용합니다. FPCR는 네 가지 반올림 모드, FZ, DN을 지원하고 FPSR는 누적 상태와 QC를 보존합니다. 미지원 제어·상태 비트는 변경 전에 거부합니다. FP16 연산, SVE/SME, 마스크되지 않은 예외, 선택적 확장과 목록 밖 형식은 명시적으로 실패합니다. Windows ARM64 드라이버 로딩이나 다른 OS 환경은 추가하지 않습니다.

`AArch64InstructionEffects`는 최대 128비트 피연산자의 스칼라·FP/SIMD 단일/쌍 RAM 범위를 소유합니다. 공유 주소 공간은 CPU 진입 전 모든 페이지를 검사하고 `RAMTransaction`은 선언된 전체 물리 쓰기만 커밋합니다. 128비트 쓰기는 실행 전에 두 개의 64비트 값으로 순서대로 관찰됩니다. 정지와 오류는 RAM, 벡터와 주소 갱신을 보존합니다. Xn/Vn 번호 중복은 유효하며 쌍 접근 범위의 주소 래핑은 거부됩니다. `NeverDAArch64MemoryTests`는 독립적인 `AArch64CrossPageCases.def`와 `AArch64VectorMemoryCases.def`를 사용합니다.

`NeverDAArch64StateTests`는 두 권한에서 전체 상태의 71개 읽기 위치, 폭 정규화, 누락된 리더와 재시도를 검사합니다. `NeverDAArch64FPTests`는 `AArch64FPCases.def` 원본 명령으로 모든 벡터 레인, 패킹 연산, 스칼라·벡터 FP, 네 반올림 모드, FZ/DN, 누적 FPSR, 컨텍스트와 거부 조건을 검증합니다. `NeverDAArch64MemoryTests`는 모든 페이지 교차 위치, 관찰 순서와 정지, 거부된 페이지, 별칭 및 복원된 벡터 입력을 검사합니다. `NeverDUnicornStateTransferTests` (`UnicornStateTransferCases.def`, `CapturesDeclaredWidthsWithoutStaleUpperBits`)는 실제 실행 후 모든 스칼라·벡터 읽기 실패를 주입합니다. 사용할 수 없는 네이티브 경로는 명시적으로 건너뛰며 네이티브 ARM64 KVM/WHP 실기 증거를 대신하지 않습니다.

`NeverDAArch64MemoryTests`는 두 권한 수준에서 Unicorn, KVM, WHP의 스칼라/쌍 명령 18종을 확인합니다. 모든 페이지 경계 오프셋, 부호와 폭, 관찰자 순서, 두 번째 페이지의 권한 거부/누락, 명시적인 오류 소비와 재시도, 반복된 물리 별칭, 별칭 교체 후 컨텍스트 복원을 검사합니다. 변경 전에 유효한 페이지 경계 로드가 거부되는 현상을 재현했습니다. 사용할 수 없는 전송은 명시적으로 건너뜁니다. Unicorn 및 교차 컴파일은 ARM64 KVM/WHP 실기 증거를 대신하지 않습니다.

`NeverDDriverGuardMetadataTests` (`DriverGuardCases.def`)는 플래그가 0인 비활성 CFG 메타데이터, 두 로드 주소에서 유지되는 대체 포인터, 잘못된 슬롯/대상 및 누락된 재배치를 검사합니다. 실행 사례는 명시적인 Unicorn/KVM/WHP와 `driver-strict`, `checked-x64-v1`을 사용하며 사용할 수 없는 백엔드는 개별적으로 건너뜁니다. `DriverPublicCLICases.def`는 호환성을 유지하는 v1 C API와 비교하는 CLI에 `--backend unicorn`을 지정합니다. 네이티브 및 `auto` 선택은 별도의 공개 인터페이스 검증을 유지하며 호스트 API를 사용할 수 없을 때 자동으로 대체하지 않습니다.

checked Unicorn은 `MachineRunControl`을 사용하며 ARM64 유지보수, 게스트 실행과 전체 상태 읽기를 한 단계 시간 한도에서 처리합니다. `UC_HOOK_CODE`는 명령 진입에서 빌린 정지 토큰과 기한을 확인합니다. 동기 엔진 호출은 반환 전에 hook 참조를 해제하지만 기계 단계는 상태 게시까지 제어를 유지합니다. Unicorn과 WHP는 전체 CPU 상태를 임시 저장하고 성공한 단계의 게시 직전에 같은 제어 조건을 확인합니다. WHP는 준비 전에 시간 한도를 한 번만 만듭니다. 확인된 x64 CPU 예외는 상태 읽기 중 도착한 정지 요청보다 우선합니다. 읽기가 취소되면 checked RAM 트랜잭션은 추측 쓰기를 버리며 비제한 소프트웨어 계약은 그대로입니다. `MachineInterruptedError`는 확인된 취소와 호스트 또는 상태 읽기 실패를 구분합니다. 공통 checked CPU는 `Stopped` 또는 `Deadline`을 반환하고 CPU/RAM을 유지하며 재시도를 허용합니다. 동시 정지 요청이 있어도 실제 실패는 `BackendFailure`로 남습니다.

상태 읽기 회귀 테스트: `NeverDUnicornStateTransferTests`, `NeverDUnicornMachineControlTests`: `StopDuringCaptureCannotPublishAndAllowsRetry`, `ExpiredCaptureCannotPublishAndAllowsRetry`, `CompletedStoreCannotPublishCancelledCapture`, `StopDuringCaptureCannotHideRealGuestException`. `UnicornPublicCapture.CancellationKeepsTypedExitStateAndRAMConsistent`; `NeverDKvmStateTransferTests`: `PublicCancellationRetainsStateRAMAndFailurePriority`.

`NeverDUnicornMachineControlTests`는 실제 x64와 ARM64 엔진의 두 권한 수준에서 `UnicornMachineControlCases.def`의 원래 저장 명령을 실행합니다. `RejectedEntryPreservesStateAndRAMAndAllowsRetry`는 단계 전 취소, 실제 게스트 진입 시 정지 또는 기한 만료, 전체 입력 상태와 RAM 보존, 이후 한 번의 성공적인 저장을 검증합니다. 테스트 전용 진입 래퍼는 하이퍼바이저 없이 실행하며 네이티브 ARM64/WHP 증거를 제공하지 않습니다.

`RunDeadline::invoke`는 중지되었거나 기한이 지난 WHP 실행을 호스트 호출 전에 거부하고, 취소 중에도 실제 호스트 결과를 보존하며, 빌린 중지 토큰을 해제하기 전에 인터럽트 콜백의 종료를 확인합니다. KVM과 WHP는 실행 임대를 보유한 호출 스레드에서 완전히 캡처된 비공개 상태를 검증한 다음 동시에 도착한 중지나 기한을 분류합니다. 실제 호스트·캡처 실패와 인증된 x64 CPU 예외가 우선합니다. 일반 성공 상태는 취소 확인이 끝날 때까지 비공개로 유지하며, 확인된 중단은 추측적 CPU/RAM 효과를 버리고 재시도를 허용합니다. 준비, 네이티브 실행, 캡처는 하나의 스텝 유예를 공유합니다. 협력적 취소를 제공하지만 엄격한 실제 시간 상한은 보장하지 않습니다.

`NeverDRunControlTests`에는 이식 가능한 `NativeEntryTests.cpp`와 Windows에서 WHP를 활성화할 때의 `WhpEntryControlTests.cpp`가 포함됩니다. 메모리 내 호스트 콜백으로 Hyper-V 없이 실행 거부, 재시도, 늦은 취소, 실제 오류 보존, 완료 결과의 우선순위와 확인된 콜백 수명을 검증합니다. `NeverDKvmRunTests`는 호출 스레드의 완료, 오류 우선순위와 재진입 거부를 확인합니다. 실제 `NeverDKvmStateTransferTests`는 `KvmStateTransferCases.def`의 원래 명령을 실행합니다. `ActualCPUExceptionOutranksStopDuringCapture`와 `PublicCPUExceptionOutranksStopDuringCapture`는 실제 레지스터/XSAVE 읽기 후 중지하여 나눗셈 예외, 원래 컨텍스트, RAM과 명시적 복구를 보존합니다. Wine의 Windows ABI에서 실행한 이식 가능한 테스트는 스레드와 제어 증거만 제공하며 네이티브 WHP 실행을 입증하지 않습니다. 사용할 수 없는 네이티브 전송은 명시적으로 건너뜁니다.

`NeverDInstructionFetchTests`는 Unicorn, KVM, WHP로 x64/ARM64 checked 프로그램을 커널 모드와 사용자 모드에서 실행합니다. `InstructionFetchCases.def`는 피연산자 형식 전환, 상대 분기, 코드 별칭을 통한 게스트·호스트 쓰기, 컨텍스트 복원, 권한 철회, 독립 페이지 저장소, 페이지 끝 미리 읽기, 잘못되거나 잘린 인코딩, 재귀 실행 거부를 검사합니다. Windows 네이티브 CI에서는 모든 x64 WHP 사례가 통과해야 합니다. 사용할 수 없는 호스트/ISA 조합은 명시적으로 건너뛰며, 이식 가능한 ARM64 실행은 네이티브 ARM64 지원 증거가 아닙니다.

`RepeatedOperandsSurviveCodeWorkingSetEviction`은 큰 코드 집합 실행 전후에 피연산자, 메모리 훅, 상대 분기를 다시 검증합니다. 검사 실행은 현재 명령 바이트가 일치할 때만 용량이 제한된 자체 소유 Capstone 메타데이터를 재사용합니다. 매 단계에서 현재 바이트와 실행 권한을 확인하며, 캐시 적중 시에도 전체 피연산자 정보와 디코더 별칭을 유지합니다.

`WhpStateTransferTests.cpp`는 두 세대 XSAVE API에 전송을 주입하여 변경 그룹, 전체 캡처, 패딩 무시, 부분 실패, 취소, 예외 우선순위와 파티션 재생성을 확인합니다. `ContinuedStepsReuseCapturedRegistersAndFP`는 생략된 설치를 세고 `PartialTransferFailuresPreserveStateAndForceFullRetry`는 전체 복원을 요구합니다. 이는 프로토콜 검사이며 네이티브 실행 증거를 대신하지 않습니다. 기존 네이티브 FP·상태 전환·드라이버·ring3 테스트도 필수입니다.

`CancelledDirectRunPublishesACompleteBoundary`는 direct 실행의 취소 확인 시 전체 상태가 게시되는지 검사합니다. `FailedDirectCapturePreservesStateAndForcesFullRetry`는 취소 중 레지스터, XSAVE 또는 메타데이터 캡처가 실패하면 호출자 상태를 보존하고 전체 재시도를 요구합니다. 두 API 세대 모두 일부 레지스터만 게시하면 안 됩니다.

`WhpStateTransferCases.def`는 통합된 32개 레지스터 읽기의 모든 부분 접두부 실패와 일곱 메타데이터 필드의 충돌도 검사합니다. 두 XSAVE API 세대 모두 호출자 상태를 보존하고 재시도 시 전체 상태를 복원해야 합니다. 동일한 테스트에서 스텝당 레지스터 읽기가 한 번인지, XSAVE가 생략한 메타데이터를 해당 읽기로 복구하는지도 확인합니다.

`windows-pe64-v1`은 PEB/TEB, 정적·동적 TLS, `DllMain`, 이름 기반 Win32 API 및 명시적 비순환 DLL 그래프를 갖춘 제한된 Windows x64/ARM64 콘솔 프로세스를 지원합니다. 게스트 모듈은 이름/서수 코드·데이터 가져오기, DIR64 재배치, 전달 내보내기 및 실제 로더 목록 식별자를 지원합니다. `LoadLibraryA` / `LoadLibraryW`, `FreeLibrary`, `GetProcAddress`는 설정된 모듈 카탈로그를 사용합니다. CRT/GUI, ARM64 스택 프레임 기반 사용자 SEH, 스레드 및 일반 Windows 앱 호환성은 미완성이며 네이티브 ARM64 KVM/WHP 증거도 아직 없습니다.

입력 총 바이트와 이미지 전체 범위는 각각 `memory_limit`로 제한하고 런타임 매핑도 이미지 예산에 포함합니다. 준비 단계는 65,536개 레코드, 64 MiB 메타데이터 읽기, 이름 길이와 전체 작업 기한을 공유합니다. 호스트 I/O의 강제 시간 보장은 없습니다. 독자 EXE→DLL→DLL은 재배치, 서수, 공유 데이터, API 포인터, `MEM_IMAGE`, 목록, EXE TLS attach/detach를 확인합니다. `NeverDWindowsProcessTests`는 원본 네이티브 Windows 대조, `NeverDPEProgramExportsTests`는 잘못된 메타데이터와 예산, `NeverDProcessPublicTests`는 C ABI/CLI 일치를 검증합니다. 사용할 수 없는 백엔드는 명시적으로 건너뜁니다.

`WindowsProcess.ClockServicesUseConsistentUnitsAndPreserveLastError`는 원본 x64/ARM64 PE에서 `QueryPerformanceFrequency`, 단조 카운터, FILETIME, 순환 tick, 상대 지연 호출을 실행합니다. `WindowsProcess.UnmodeledDelaysStopWithoutClaimingCompletion`는 경고 가능 대기, 양수 절대 시각, INT64_MIN 간격이 완료 전에 거부되는지 확인합니다. `NativeWindowsOracleRunsTheSameExecutable`는 성공하는 시계 시나리오를 Windows에서 직접 실행합니다. 두 게스트 회귀는 Unicorn을 끈 KVM/WHP 인수 검사에서 필수입니다. 원본 샘플은 `BOOLEAN` 인수 레지스터의 사용하지 않는 상위 비트를 명시적으로 오염시키고 형식이 지정된 64비트 상수로 Windows ABI에서 기준 시각과 INT64_MIN이 잘리지 않도록 합니다.

`ARM64 native backend build`는 고정된 LLVM 소스를 사용하여 `ubuntu-24.04-arm`(KVM)과 `windows-11-arm`(WHP)에서 Unicorn을 비활성화하고 `NeverDEmulationNative`를 컴파일합니다. `audit_native_backend_build.py`는 선언된 각 네이티브 소스, 활성 백엔드 정의, 컴파일 명령, ARM64 ELF/COFF 오브젝트와 해시를 검사합니다. `probe_native_host.py`는 호스트 초기화 가능 여부와 리소스 해제를 기록하며, 사용할 수 없는 기능을 명시하고 초기화 오류가 발생하면 작업을 실패시킵니다. 이는 컴파일과 호스트 초기화를 검증하며 게스트 실행은 아직 검증되지 않았습니다. `NeverDCapstoneCompilerOptions.inc`는 한정자 진단 옵션을 Clang의 C 컴파일에만 적용하며 GCC와 MSVC는 각자의 경고 규칙을 유지합니다. `arm64-native-build.yml`는 전체 x64 CPU 승인 검증 없이 이러한 ARM64 구성 요소 빌드와 초기화 프로브를 선택합니다. 빌드 감사는 Windows 8.3 별칭을 포함하여 소스 및 빌드 루트 경로를 정규화한 뒤 경로를 비교합니다. ARM64 구성 요소 작업은 빌드 감사 전에 선택한 KVM 또는 WHP 백엔드를 명시적으로 활성화합니다.

`WindowsTestExecution.def`는 Unicorn ARM64의 `WindowsExclusive` 비교를 `RUN_SERIAL`로 지정합니다. CTest 정책은 다른 게스트 작업과의 자원 경합을 피하면서 기존 60 s 게스트 기한과 모든 결과, 레지스터, 권한, 네이티브 해시 검사를 유지합니다.

`run_native_cpu_methods.py`는 `NativeMethodExecution.def`의 불리언 속성 `RUN_SERIAL`을 검증하고 메서드 그룹과 실행 간 계약 비교에 유지합니다. 메서드는 하나씩 실행하며 자식 프로세스가 종료되지 않으면 다음 메서드를 시작하지 않습니다. 알 수 없는 속성과 변경된 샤드 계약은 계속 검증에 실패합니다.

`WindowsProcessLifetime`은 같은 CPU와 실행 예산에서 의존 순서대로 DLL TLS 콜백과 `DllMain`, 이어서 EXE TLS와 진입점을 실행합니다. 모듈마다 독립 TLS 인덱스와 정렬된 블록을 할당하고 재배치·연결된 이미지에서 공용 64 KiB 영역으로 복사합니다. TLS 예약 인수는 0이며 시작/프로세스 종료 `DllMain`은 불투명한 비 NULL 값을 받습니다. 명시적 프로세스 종료는 초기화를 완료한 DLL을 로더 목록의 역순으로 분리한 뒤 EXE TLS를 호출하며 EXE 초기화 전에도 같습니다. 시작 `DllMain(FALSE)`는 분리 통지 없이 `0xc0000142`로 종료합니다. 오류와 예산 소진은 가짜 정리를 수행하지 않습니다. 게스트 DLL이 있는 PE 진입점 반환은 미지원 스레드 종료가 필요하므로 명시적으로 중단합니다. 0이 아닌 `SizeOfZeroFill`은 미지원이며 실제 TLS 템플릿의 0으로 초기화된 바이트는 지원합니다. 진입점 없는 DLL은 TLS attach를 받지만 프로세스 detach 통지는 받지 않습니다.

`WindowsProcessExports`는 정적 가져오기와 `GetProcAddress`에 같은 이름/서수 해석을 사용하여 코드, 데이터, 별칭, 연쇄 전달을 처리합니다. 실제로 참조하는 시작 전달만 카탈로그 모듈과 초기화 의존성을 추가하며 사용하지 않는 전달은 파일을 읽지 않습니다. 이름은 대소문자를 구분하며 없는 이름은 NULL/오류 127, 직접 조회한 없는 서수는 빈 슬롯을 포함해 NULL/오류 182, NULL 조회 인수는 오류 87을 반환하고 성공은 LastError를 보존합니다. 알 수 없는 모듈 핸들은 미지원입니다. 제한된 API 목록에서 정확한 제공자/이름별 진입점을 한 번 예약합니다. 각 이미지의 현재 PE 헤더와 내보내기 메타데이터를 검사하고 변경 또는 읽을 수 없는 바이트를 거부합니다. 체인은 최대 64개이며 준비 단계의 남은 메타데이터 예산과 실행 기한을 공유합니다. 빈 슬롯으로 전달하면 대상 이미지 기준 주소를 반환하고 LastError를 보존합니다. 서수 0으로 전달하면 오류 87을 반환합니다. 기준 주소는 데이터 주소이며 이미지 헤더 실행 권한을 부여하지 않습니다. 런타임 전달은 설정 카탈로그의 모듈을 로드하고 초기화를 마친 후 조회 결과를 반환할 수 있습니다. 실행 중 내보내기 테이블 변경은 여전히 지원하지 않습니다.

`WindowsProcessLoader`는 `windows.modules`의 ASCII DLL 기본 이름을 로드하며 명시적 참조, 공유 의존성과 시작 모듈 유지를 관리합니다. 전달 조회를 반복해도 참조가 추가되지 않습니다. 다시 로드할 때 카탈로그 슬롯에 새 상주 세대를 부여합니다. TLS와 `DllMain`은 같은 CPU에서 중단된 API 프레임 아래에서 실행되며 레지스터 복원은 게스트 메모리 쓰기를 보존하고 현재 반환 주소를 사용합니다. 동적 attach/detach 예약 포인터는 0입니다. 명시적 로드 중 attach 실패는 정리 후 오류 1114를 반환하되 성공한 독립 중첩 로드는 유지합니다. 언로드는 이미지 매핑과 TLS를 해제하고 재로드는 원본 내용을 복원합니다. 모델 밖에서 로더 목록이나 TLS 포인터를 바꾸면 명시적으로 실패합니다. 파일·이미지·메타데이터 작업 예산은 실패와 재로드에도 누적됩니다. 시스템 제공자는 매핑된 PE 베이스를 모듈 핸들로 사용합니다. 파일 시스템 검색, 비 ASCII 경로, `LoadLibraryEx` 플래그, 순환 가져오기, 초기화 또는 언로드 중인 같은 모듈의 재진입 상태 전환은 지원하지 않습니다.

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` 는 PEB 프로세스 매개변수의 실제 게스트 환경 블록을 공유합니다. 이름은 대소문자를 구분하지 않는 ASCII이며 값은 UTF-16입니다. 변경 전에 입력, 용량, 쓰기 가능한 메모리를 검증합니다. 스냅샷은 이후 변경과 독립적이며 해제하면 게스트 메모리를 회수합니다. 모델의 블록 한도는 64 KiB이고 문자열과 확장에는 크기 및 실행 기한 검사가 적용됩니다. 알 수 없는 포인터 소유권, 잘못된 블록, ANSI 코드 페이지, 확장 버퍼 중첩은 지원하지 않습니다. `WindowsEnvironmentTests.cpp`는 사용 가능한 백엔드에서 자체 x64/ARM64 픽스처를 비교하며 CI는 독립적인 네이티브 Windows 오라클을 필수로 실행합니다.

`WindowsProcessHeap`은 프로세스 힙의 할당, `HeapReAlloc`, 해제와 크기 조회를 통합 관리합니다. 크기 변경은 유지되는 데이터를 보존하며 `HEAP_ZERO_MEMORY`는 추가 바이트를 0으로 만들고 `HEAP_REALLOC_IN_PLACE_ONLY`는 이동을 금지합니다. 재할당 실패 시 기존 블록을 보존하고 NULL을 반환하며 `ERROR_NOT_ENOUGH_MEMORY`(8)를 설정하여 네이티브 관측과 일치합니다. 독립적인 페이지는 축소와 해제 시 용량을 반환하며 단계별 확장과 제한된 복사는 실행 기한을 확인합니다. 사용자 정의 힙, 예외 생성 플래그, 알 수 없는 소유권, 접근 불가능한 복사 또는 초기화 범위는 명시적으로 중단합니다. `WindowsHeapTests.cpp`는 두 ISA, 강제 이동, 예산 재사용, 실패 원자성을 검증하며 CI는 동일한 자체 EXE를 네이티브 Windows에서도 실행합니다. PE 배치 사례는 공통 CTest 외부 제한인 120초를 사용하며 각 게스트의 유한 예산은 유지합니다. 힙 픽스처는 WHP의 전체 데이터 검사를 위해 프로세스마다 20초를 허용합니다.

`WindowsSystemModules`는 두 ISA에 대해 `ntdll.dll`, `kernelbase.dll`, `kernel32.dll`의 제한된 PE64 모델 이미지를 만듭니다. ASCII `GetModuleHandleA` / `GetModuleHandleW`, `LoadLibraryA` / `LoadLibraryW`, `GetProcAddress`는 매핑된 베이스를 공유하며 PEB/LDR과 `MEM_IMAGE`도 같은 이미지를 나타냅니다. 정적 가져오기, 이름 조회와 게스트 DLL 전달은 동일한 API 게이트와 내보내기 해석기를 사용합니다. 제공자는 고정 상주하고 게스트 초기화 콜백이 없으며 일반 게스트 DLL을 모두 해제한 뒤 진입점 반환을 막지 않습니다. 헤더 또는 내보내기 메타데이터가 바뀌면 조회를 중단합니다. 미지원 시스템 내보내기 이름과 0이 아닌 서수 조회는 명시적으로 중단하며 지원 이름의 대소문자 불일치와 빈 이름은 오류 127, NULL 조회는 87을 반환합니다. 생성 바이트와 주소는 모델 정책이며 Windows DLL 버전별 배치, 네이티브 서수와 제공자 간 별칭은 재구성하지 않습니다. `WindowsSystemTests.cpp`는 자체 x64/ARM64 EXE를 네이티브 Windows와 비교하고 초기 스레드 반환을 독립적으로 8회 관측합니다.

`WindowsSectionFixture.inc`는 독립된 두 뷰, 핸들 재사용, 닫은 뒤 읽기, 쓰기 후 격리, 매핑 해제와 원본 상주 이미지 유지를 검사합니다. 네임스페이스, 접근 권한, 고정 주소와 오프셋의 거부 사례도 포함합니다. `WindowsThreadFixture.inc`는 선호도와 숨김 상태, 정확한 길이, 인수 상위 비트를 검사합니다. 원본 실행 파일도 Windows 네이티브 대조군에서 실행합니다. `KnownDlls`가 없는 Wine은 section 시나리오를 검증할 수 없습니다.

`WindowsProcessExceptions`는 같은 CPU와 프로세스 예산으로 `AddVectoredExceptionHandler`, `RemoveVectoredExceptionHandler`, `RaiseException`을 구현합니다. 순서가 있는 처리기는 등록·삭제, 중첩 예외, 모델 API 호출, DLL 로드와 프로세스 종료를 수행할 수 있습니다. x64/ARM64 데이터 접근 위반과 x64 정수 나눗셈 예외는 게스트의 `CONTEXT` 변경을 검증한 뒤 재개하며 범용 레지스터, SIMD 및 지원 FP 상태를 보존합니다. 소프트웨어 예외는 모델 공급자 내부의 실제 반환 명령으로 재개합니다. 보관된 등록은 128개, 중첩은 16프레임으로 제한합니다. 잘못된 처리 결과, 바뀐 예외 포인터, 미지원 필드와 한도 초과는 명시적으로 실패합니다. ARM64 스택 프레임 기반 SEH/언와인딩, 디버거 전달과 실행/가드 페이지 예외는 미지원입니다. `WindowsExceptionTests.cpp`는 자체 EXE/DLL을 네이티브 Windows와 비교하며 ARM64 KVM/WHP 실기기 증거는 아직 없습니다. 소프트웨어 예외 레코드에는 `EXCEPTION_SOFTWARE_ORIGINATE`(`0x80`)가 포함되며 호출자의 계속 불가 플래그와 별도로 처리됩니다. 원본 Windows 실행 파일은 소프트웨어 및 하드웨어 예외의 정확한 플래그 값을 검증합니다.

`WindowsProcessContext`는 각 디스패치 프레임의 발생 원인을 유지합니다. 지원하는 x64 데이터 접근·나눗셈 오류는 `CONTEXT.EFlags`에 RF(`0x10000`)를 표시하며, 소프트웨어 접근 위반 코드를 포함한 `RaiseException`은 현재 컨텍스트를 유지합니다. 발생 원인은 VEH/VCH와 SEH 검색·해제 과정에서도 유지됩니다. 유효한 계속 실행은 RF 없이 논리 CPU 플래그를 복원하며, 게스트의 RF 변경은 상태 반영 전에 거부됩니다. 이 제한된 프로필은 명령어 중단점이나 게스트가 제어하는 RF를 모델링하지 않습니다. `WindowsExceptionTests.cpp`는 저장 기록, 복원, 거부 시 CPU·RAM 불변성을 확인합니다.

Windows ring3는 독립적인 네이티브 관측에 따라 checked x64의 `operand_alignment` 오류를 매개변수 `[read, UINT64_MAX]`의 `STATUS_ACCESS_VIOLATION`으로 변환합니다. 저장 명령도 동일합니다. CPU 계층이 원인을 제공하며 Windows는 벡터 13으로 추측하거나 명령을 다시 디코딩하지 않습니다. `WindowsAlignmentProcessTests.cpp`는 원본 PE 명령으로 오류 시나리오 72개와 주소 수정 후 재시도 9개(`72 + 9`)를 실행하며 PC, RF, XMM, RAM을 검사합니다. 미분류 또는 일관되지 않은 오류는 거부합니다. 프로세스와 드라이버 오류 보고서는 nullable `cause`와 16진수 `error_code`를 보존하여 누락과 0을 구분합니다. 이 전달은 checked x64 사용자 프로파일에 적용됩니다. 각 오류와 주소 수정 후 재시도마다 전체 4096바이트 페이지를 내보내고, 호스트가 81개 스냅샷과 실제 완료 횟수를 모두 검증합니다. 게스트 제한 시간은 유지합니다. 네이티브 프로세스와 초기 스레드 관측은 `CREATE_DEFAULT_ERROR_MODE`를 사용합니다. GoogleTest가 설정하는 상속 가능한 `SEM_NOALIGNMENTFAULTEXCEPT`는 Windows가 측정 대상 오류를 자동 복구하게 만들 수 있습니다. 따라서 검증은 테스트 환경의 정책 대신 시스템 기본 동작을 관측합니다.

`AddVectoredContinueHandler`와 `RemoveVectoredContinueHandler`는 독립된 순서 목록을 관리하며 예외 처리기와 최대 128개 보존 등록 제한을 공유합니다. 벡터 예외 처리기가 실행 재개를 수락하면 계속 처리기는 같은 수정 가능한 예외 레코드와 `CONTEXT`를 봅니다. 중첩 예외와 DLL 알림을 포함한 콜백이 끝난 뒤 최종 컨텍스트를 검증합니다. 다른 종류의 처리기 API로 핸들을 제거할 수 없습니다. `WindowsContinuationTests.cpp`는 순서, 조기 종료, 등록 변경, 컨텍스트 복구, 중첩 전달, 로더 콜백과 프로세스 종료를 독자 EXE와 네이티브 Windows로 비교합니다. 검증한 Windows x64 벡터 경로에서는 `EXCEPTION_NONCONTINUABLE`이 설정되어도 재개할 수 있지만 스택 프레임 기반 SEH 동작의 근거는 아닙니다. 네이티브 ARM64 실행은 아직 검증하지 않았습니다.

`RtlCaptureContext`는 x64와 ARM64의 `kernel32.dll`, `ntdll.dll`에서 사용할 수 있습니다. 공유 `WindowsProcessContext`와 `IntegerABI`가 CPU 상태와 LastError를 바꾸지 않고 호출자의 PC/SP를 저장합니다. 네이티브 Windows 관찰로 x64 플래그 `0x10000f`, 사용하지 않는 home/디버그/벡터 영역의 보존, 기존 32비트 x87 주소 필드를 확인했습니다. ARM64는 LR을 PC에 저장하고 기록의 X0/LR을 0으로 만듭니다. 레지스터, SIMD, 부동소수점 제어는 게스트에서 가져오며 x64 선택자와 MXCSR 기능 마스크는 설정된 게스트 CPU를 따릅니다. 잘못되거나 정렬되지 않거나 일부에 접근할 수 없는 대상 기록은 쓰기 전에 실패합니다. `WindowsContextTests.cpp`는 직접 가져오기, 제공자 조회, VEH 콜백, 페이지 경계를 넘는 출력과 실패 원자성을 검증합니다. `scripts/check_windows_context.py`는 독자 실행 파일을 Windows x64/ARM64에서 실행하고 비어 있지 않은 x87 상태를 별도로 검증합니다. 이 ARM64 API 관찰은 네이티브 KVM/WHP 실행 증거가 아닙니다. 컨텍스트 복원, 스택 순회와 동적 함수 테이블은 여전히 별도 구현 과제입니다. `WindowsProcessServices.def`는 정확한 모듈 제한을 선언합니다. `kernelbase.dll`에서 이 심볼을 찾으면 네이티브 관찰과 동일하게 `ERROR_PROC_NOT_FOUND`(127)를 반환하며 존재하지 않는 내보내기를 추가하지 않습니다. [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH`는 `os/windows/exception/`의 공통 `X64SEH`(드라이버 환경 없이도 사용하는 `NeverDEmulationWindowsException`)로 x64 `__C_specific_handler`와 UNWIND_INFO V1을 처리합니다. VEH 검색 후 필터, finally, 비지역 처리기 이동, 중첩/충돌 언와인딩과 재배치한 EXE/DLL 프레임을 지원하고 비휘발성 GPR/XMM을 보존합니다. 필터가 실행 재개를 선택하면 같은 `CONTEXT`로 VCH를 실행합니다. `WindowsSEHTests.cpp`는 독자적인 23개 시나리오를 네이티브 Windows와 비교하며 KVM/WHP/Unicorn은 같은 의미론을 사용합니다. 프로세스 예산 안에서 이미지 세대, 헤더, 언와인드/범위 바이트, 언어 처리기 코드 영역과 IAT 바인딩을 다시 검증합니다. 메타데이터 변경이나 보존된 이미지 언로드는 명시적으로 실패합니다. ARM64 프레임 SEH, C++ EH, 동적 함수 테이블, 일반 RtlUnwind/NtContinue 및 로더/VEH/VCH 콜백 경계를 넘는 언와인딩은 미지원입니다.

`EXCEPTION_NONCONTINUABLE`에 대해 x64 필터가 `EXCEPTION_CONTINUE_EXECUTION`을 반환하면 새 컨텍스트로 `STATUS_NONCONTINUABLE_EXCEPTION`(`0xc0000025`, 플래그 `0x81`, 연결 레코드 null)을 전달합니다. VEH를 다시 실행한 뒤 보존된 논리 스택을 다시 검색하며, 동일한 깊이 및 실행 예산 안에서 finally 순서와 EXE/DLL 프레임의 정체성을 유지합니다. 23개 네이티브 시나리오는 성공 실행 21개와 종료 2개를 포함합니다. 원래 `CONTEXT`를 복원해도 VEH/VCH가 이 2차 예외의 계속 실행을 수락하면 처리되지 않은 채 종료되며, 모델은 런타임 실패를 보고합니다. 소프트웨어 예외 주소는 저장된 PC와 같고 내부 디스패처 주소 및 레지스터 배치는 모델 정책입니다. [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

`WindowsDynamicTests.cpp`는 원본 x64/ARM64 DLL과 EXE를 독립 네이티브 Windows 관측과 비교하여 참조 수, 공유 의존성, 중첩 로드, attach 실패 정리, 전달 조회, 프로세스 종료, 진입점 없는 DLL, 재로드 시 새 TLS를 확인합니다. 추가 회귀는 변경된 로더 메타데이터와 해제된 코드 포인터를 거부하고 누적 준비 예산과 중단 API의 미완료 결과를 보장합니다. Windows CI는 원본 기준 실행과 WHP 사례를 필수로 요구합니다. 교차 컴파일과 Unicorn ARM64는 네이티브 ARM64 실행 증거가 아닙니다.

`GetProcAddress` 전달 체인의 어느 위치에서든 라이브러리가 없으면 오류 127을 반환하며, 명시적 `LoadLibrary`로 카탈로그에 없는 모듈을 요청하면 126을 반환합니다. 네이티브 비교와 사용 가능한 각 백엔드는 선언된 41개 로더 시나리오 전체를 검증합니다. Windows에서는 DLL 변형마다 모든 DLL을 해제한 후의 진입점 반환을 16회 확인합니다. `GetProcAddress` 전달 대상 초기화 실패도 정리 후 127을 반환합니다. 프로세스 detach 콜백은 종료를 호출한 쪽의 스택 내용을 보존합니다.

`WindowsExportTests.cpp`는 원본 x64/ARM64 DLL과 EXE로 전달 코드/데이터/서수 호출, 별칭, 초기화 중 조회, 재배치, 대소문자별 누락, LastError, 순환 및 비상주 대상, 잘못된 포인터와 성공한 조회 이후 메타데이터 변경을 확인합니다. 같은 EXE를 독립 네이티브 Windows 기준으로 실행하며 네이티브 CI는 WHP 사례를 필수로 요구합니다. C ABI/CLI 테스트는 전체 보고서를 비교합니다. 네이티브 ARM64 하드웨어 증거는 아직 없습니다. 내보내기 표가 있는 EXE와 없는 EXE로 두 의존 그래프, PEB 목록 순서, detach 순서, 이름/서수/NULL 오류 코드를 확인합니다.

`WindowsLifetimeTests.cpp`는 고정된 추적을 독립 네이티브 Windows 프로세스 및 KVM/WHP/Unicorn 실행과 비교합니다. 정상 종료, 진입점 반환, 두 DLL의 초기화 실패, 네 곳의 조기 종료와 진입점 없는 DLL을 포함합니다. 콜백 오류, 공용 예산, 재배치 TLS 필드와 TLS 총용량도 확인합니다. 네이티브 진입점 반환 프로브는 초기 스레드 핸들을 보존하고 종료 코드와 정확한 스레드/프로세스 통지 순서를 64회 검증합니다. 남은 자식 스레드는 관찰 후 종료하며 프로세스 종료 코드를 진입점 반환값으로 취급하지 않습니다.

`NeverDUnpackTests`, `NeverDUnpackExecutionTests`, `NeverDUnpackPublicTests`는 패킹된 이미지의 복구를 다룹니다. [언패킹](unpack.md)을 참고하십시오. `UnpackGeneratedTests.cpp`는 테스트가 직접 패킹한 프로그램으로 x86-64와 ARM64에서 진입점 규칙을 검사합니다. `X64ReturnPrefixTests.cpp`는 2바이트 근거리 복귀를 모든 전송 계층에서 검사하고, 그 밖의 접두사 붙은 복귀가 계속 거부되는지 확인합니다. `WindowsDeferredTests.cpp`는 불투명 진입점과 멈춘 프로세스의 관찰을, `ExecutionSessionTests.cpp`는 실행 감시를 검사합니다. `DirectX64Tests.cpp`는 부분 페이지 감시, 페이지 경계를 넘는 명령 가져오기, 한 번만 재개, 서비스 경계, 잘못된 명령과 시간 제한 시 상태를 검증합니다.

`DirectX64.UnobservedStoresInvalidatePhysicalWriteWitnesses`는 쓰기 감시 없이 변경, 같은 값 쓰기, 원래 값 복원을 검사합니다. 직접 실행은 기존 물리 쓰기 이력을 보수적으로 무효화하며 잘못된 명령과 시간 초과 종료도 같습니다. 정지 후 새 이력을 만들 수 있고 실행 감시와 커밋된 쓰기 알림 동작은 유지됩니다.

`LiveHeapReferencesCannotPublishAnOrdinaryRecoveredImage`, `ExplicitSnapshotsKeepExternalHeapDependenciesVisible`, `ReleasedHeapStateDoesNotBlockRecovery`는 사용 가능한 검사·직접 실행 백엔드에서 독립적으로 컴파일한 시작과 진입점 동작을 비교합니다. `HeapReferencesInCapturedTLSCannotBeDiscarded`는 TLS에만 있는 의존성을 검사합니다. 공개 API 테스트는 거부 시 기존 출력을 보존하고 C API와 CLI의 명시적 스냅샷이 같도록 요구합니다. 주소 일치는 보수적인 근거이며 네이티브 실행 증명이 아닙니다.

`DirectServiceBindingsRequireAnExplicitSnapshot`은 캡처한 진입점 전후에 처음 쓰는 직접 서비스 번호를 검증합니다. C API와 CLI도 거부 시 기존 출력을 보존하는지 검사합니다.

`PrivateHeapDestructionReleasesOnlyOwnedBlocks`는 이동 후 소유권, 다른 힙 작업 거부, 폐기된 핸들 및 활성 힙 용량 재사용을 검사합니다.

`UnpackLibraryTests.cpp`는 독립 x64/ARM64 DLL을 테스트 내부에서 패킹하여 의존 순서, 일반·생성 TLS 콜백, 연결 실패 정리, 입력/호스트 식별, 자체 파일 접근, 이름/서수/데이터/전달 내보내기 및 자체 가져오기 부재를 확인합니다. 네이티브 Windows는 별도 EXE에서 원본과 재구성 DLL을 로드하고 선언된 내보내기를 호출합니다. 검사 및 직접 WHP 사례는 필수입니다. `CompletedGeneratedTLSCallsRequireTheAttachABI`는 변경된 진입점/인수를 거부하고 `GeneratedCallsNeedTheirReturnedStackAtTheContinuation`는 잘못된 반환 스택을 거부합니다. 검증 범위는 언패킹이며 비가상화는 포함하지 않습니다.

`ExportObserver`는 상주 게스트 의존성의 실행 가능한 내보내기도 관측합니다. 모델링된 제공자는 서비스 디스패치로 관측하며 입력 자체 내보내기는 제외합니다. 모듈 변경 시 관측점을 갱신하고 현재 내보내기 식별로만 수정합니다. 기록 수는 선언된 가져오기 한도 이내입니다. DLL 테스트는 시스템 API와 게스트 의존성 헬퍼 모두를 수정하고 네이티브 로드로 에뮬레이션 주소가 남지 않음을 검증합니다.

`WrappedEntriesRequireExplicitTransferEvidence`는 DLL 래퍼가 깊은 스택으로 복원 진입점을 호출하는 경우를 다룹니다. 기본 결과는 `no_entry`입니다. 관측된 호출을 `transfer`로 선택하면 로드 가능한 DLL을 재구성합니다. 깊은 호출만으로 진입점과 초기화 함수를 구별할 수 없습니다.

`WindowsDeferred.EarlierTLSCallbackMayGenerateALaterCallback`는 `IMAGE_SCN_CNT_UNINITIALIZED_DATA`를 가진 독립 `.gentls` 섹션, 선언된 버퍼 범위와 정확히 일치하는 크기, 원시 데이터 크기와 포인터가 모두 0임을 요구합니다. `WindowsDeferredCases.def`가 저장소와 어셈블리를 정의하며 일반 `.data`는 분리됩니다. 생성 콜백과 생성 진입점 모두 x64/ARM64의 엄격한 거부 및 지연 실행 검사를 유지합니다.

`ExtendedRegistersLoadOrdinaryImportsAgain`는 짧은 형식과 패딩이 있는 R8-R15 로드를 검사 및 직접 x64 실행으로 검증합니다. 하위 레지스터 사례는 앞선 REX 모양 바이트와 CALL만 있는 주소 도우미를 다루며 패딩 호출은 CALL 뒤 임의 바이트를 건너뜁니다. `ImportCallHelpersCannotDiscardPersistentEffects`는 영구 부작용 보존을 요구합니다. `PERebuildTests.cpp`는 시작·결과 증거 누락과 겹친 시작을 거부하고 6~8바이트 구간의 정확한 API 반환 주소를 보존합니다.

`OpaqueExportCallsAreRepairedBeforeTheExplicitStop`는 알 수 없는 API를 우회하지 않고 순수 호출을 복원합니다. `ExportObservationIncludesTheOpaqueBoundary`는 정적·동적·서수 내보내기를 다루며 실행과 서비스 로그를 보존합니다. `OpaqueExportObservationPreservesAnUnreadableReturn`는 누락된 반환 정보를 만들지 않도록 요구합니다.

`ExportIdentitySurvivesRebindingAndLateResolution`은 불투명 내보내기의 바인딩 순서를 바꾸고 진입점 이후의 확인도 검사합니다. checked/direct x64 사례는 올바른 API 식별 정보와 명시적인 unsupported-service 중단을 요구합니다.

Windows 가상 메모리는 `VirtualAlloc`, `VirtualFree`, `VirtualProtect`, `VirtualQuery`와 현재 프로세스의 `FlushInstructionCache`를 지원합니다. OS 계층은 예약 영역을 소유하고 `AddressSpace`는 커밋된 페이지, 권한, 실제 저장 공간을 관리합니다. 테스트는 동적 코드 수정, 접근 오류, 메모리 한도 재사용을 검증합니다.

`WriteProcessMemory`는 현재 프로세스에 최대 4 KiB를 쓸 때 x64/ARM64에서 실측한 커밋된 페이지의 동작을 따릅니다. 각 영역의 보호 속성, 복사된 앞부분, 바이트 수와 LastError를 보존하며 `ERROR_NOACCESS`, `ERROR_PARTIAL_COPY`, RX 앞부분을 쓴 뒤 성공을 반환하는 동작도 재현합니다. `WindowsMemoryWriteTests.cpp`는 보호 속성의 25가지 조합을 모두 검사하고, `check_windows_memory_write.py`는 같은 자체 제작 실행 파일을 네이티브 Windows CI에서 검증합니다. 커밋되지 않은 대상 영역은 명시적으로 지원하지 않습니다.

`NeverDEmulationWindowsProcess` → `os/windows/process/`; `NeverDWindowsProcessTests` + `NeverDProcessPublicTests`: [windows-pe64-v1](process-emulation.md#windows-pe64-profile).

분리 회귀 검사는 정확하거나 부족한 예산, 부분 워드, 양쪽 바이트 순서, 미접근 메모리 식별자, 완전한 아핀 슬롯 경계, 늦은 선행 경로의 덮어쓰기 및 기본 무효화를 다룹니다. C API/CLI는 v6 호환성과 무효 도메인을 검사합니다. HighC·LLVMC 출력을 O0/O2에서 실행하여 반환값, 메모리, 스택, 보존 상태를 확인하지만 네이티브 동등성 인증은 아닙니다.

유한 분기 회귀는 레지스터·프레임 상태, 양쪽 바이트 순서, 실제 도달 가능한 잘못된 경로, 늦게 도착한 선행 경로, 소진된 내부 조건과 인접 탐색 한도를 검사합니다. 방문 한도 테스트는 산술 상관관계, 중첩 루프, 디코드 모드, fallthrough 계수, 전체 작업 한도와 기존 플래그 우선순위를 다룹니다. CLI는 두 C 경로와 소스 ABI를 O0/O2로 실행하고, C/Python v8은 레이아웃·잘못된 필드·미래 꼬리 무시를 검사합니다. 회귀 테스트는 큰 무관한 유한 선택자 뒤의 네이티브 조건에 탐색 예산이 남고, 마지막 허용 개선을 이미 지명된 생산자에 우선 사용하는지도 확인합니다.

`NeverDLLVMCPhiTests`는 O0/O2에서 독립 및 상호 의존 루프 갱신을 실행하며, 0회 반복, 반복 경계와 무작위 전체 비트 폭 초기값을 검사합니다. 가독성 검사는 독립 갱신에 스냅샷 지역 변수가 없고 복합 교환에 필요한 스냅샷만 남도록 요구합니다. 기존 분기, switch, 이동된 분기 본문 및 교환 루프 사례도 선택된 간선과 동시 대입 의미를 검증합니다.

`LLVMCInternalExitRegions`의 독립 테스트 5개는 양 극성, 0회 실행, 종료/회귀 간선의 병렬 교환, 헤더/내부 종료의 네 중첩 조합과 헤더/본문/래치 관찰 순서를 검사합니다. 공유 목적지와 조기 계속은 실행 가능한 대체 출력을 검증하며 앞선 유효 루프가 있어도 부분 구조를 게시하지 않아야 합니다. 전체 모듈과 단일 함수 출력은 일치하고 LLVM은 바뀌지 않습니다. 원본 LLVM과 생성 C를 독립 부호 없는 오라클과 O0/O2에서 294,912회 비교하며 C에 미정의 동작 트랩을 적용합니다.

`NeverDLLVMCPhiTests`는 공통 루프 종료 지점의 서로 다른 후속 PHI 쌍, 관찰 호출 순서, 출력 메모리 및 호출자 IR 보존도 검증합니다. 전체 모듈과 선택 함수의 C를 O0/O2에서 독립 참조 구현과 비교 실행합니다. 다른 종료 비교와 추가 선행 블록은 보수적 처리를 검사합니다.

`NeverDLLVMCPhiTests`는 독립적인 O0/O2 oracle로 여러 역방향 간선의 연산 결합, 관찰 호출 순서, 메모리 수정 호출 전 값 스냅샷, 좁은 정수의 래핑과 부호 확장을 검사합니다. 전체 모듈 및 단일 함수 출력에서 호출자 IR 보존, 간선 불일치, 공유 루트, poison 속성, 미정의 피연산자, 가변 시프트, 제약된 intrinsic, 예외 함수, 예산 부족 시 전체 거부를 확인합니다. 모든 입력 연산이 같을 때만 회전 호출을 합칩니다.

`NeverDLLVMCPhiTests`는 구조화된 스칼라 영역을 O0/O2에서 실행합니다. 블록 순서가 뒤섞인 중첩 루프, 다이아몬드 분기, 0회 반복, 좁은 정수 래핑, 헤더 관측 호출, PHI 교환, 살아 있는 외부 값, 공유 증분 및 퍼널 시프트 경계를 검사합니다. 원본 IR 보존, 지역 변수 세 개로의 병합, 다중 출구·비가약·대형 그래프의 실행 가능한 폴백도 확인합니다. 독립적으로 합성한 사례이며 소스 출력 자체가 네이티브 복구의 증명은 아닙니다.

`NeverDLLVMCValueTests`는 타입을 추적하는 스칼라 루프 C와 독립적으로 직접 컴파일한 LLVM을 O0/O2에서 비교하고, 생성 C의 정의되지 않은 동작에 트랩을 적용합니다. 경계값과 결정적인 전체 폭 입력으로 좁은 곱셈과 시프트 전 순환, 확장 곱셈과 오른쪽 시프트, 불리언 절단, 부호 있는 비교와 확장, 우선순위, 조건식, 불리언 산술, 미지원 연산의 기존 경로 및 깊은 표현식의 변수화를 검사합니다. 호출자 IR 보존과 불필요한 형 변환 제거도 확인합니다.

`NeverDLLVMCPhiTests`와 `NeverDLLVMCValueTests`는 바이트 카운터의 증감 순환, 합쳐진 종료 값, 루프 이후 인라인 사용, 살아 있는 외부 변수와 PHI 스냅샷을 검사합니다. 정의되지 않은 동작 트랩을 켠 독립 O0/O2 비교로 복합 덧셈, 역순 뺄셈 거부, 좁은 곱셈과 불리언 마스크를 확인합니다. 중첩 영역 테스트는 루프 내부 카운터 선언과 별도 결과 변수를 요구하며 원본 LLVM 보존도 확인합니다. 실행 가능한 이름 회귀 테스트는 외부 함수 이름을 처음 생성된 결과·카운터 이름과 충돌시켜 호출과 관찰 부수 효과가 유지되는지 확인합니다.

`NeverDLLVMCValueTests`는 덧셈·뺄셈·비트 갱신의 양쪽 항등원 분기, 같은 기본값, 인라인 이전 값 의존성, 구체화된 조건 스냅샷, 좁은 정수 참·거짓 검사, 비항등원 분기와 공유 select를 검사합니다. 생성 C는 미정의 동작 트랩을 활성화하고 독립적으로 컴파일한 LLVM과 O0/O2에서 비교 실행합니다. `NeverDLLVMCPhiTests`는 병렬 이전 값 스냅샷과 공유 범위에 남아야 하는 분기 초기값도 검사합니다. 호출자 IR은 변경하지 않습니다.

`NeverDUnicornDecodeTests`는 AVX-512/APX CPU 모델의 EVEX 레지스터 예약 비트와 ROUND 메모리 예외 우선순위, 상태 보존, 재개를 검사합니다. 독립적인 Linux x64 호스트 프로그램으로 기존 인코딩의 정렬 예외와 스칼라/VEX 인코딩의 페이지 폴트를 확인했습니다. 이 엔진 테스트는 checked ISA 허용 범위를 확장하거나 APX 네이티브 실행을 입증하지 않습니다.

## ARM64 CPU 성능 측정

Release CPU 빌드를 사용합니다. 명시적 HVF에는 네이티브 ARM64 macOS가 필요하며 소프트웨어 비교에는 Unicorn을 켜야 합니다. 모든 결과를 검증합니다. 초기화는 별도로 측정하고 CPU 전환에는 중간 API 호출과 검사가 포함됩니다. 다른 실행 부하에서는 준비와 검사를 제외합니다.

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

다시 빌드하기 전에 기준 실행 파일을 보존하십시오. Python 3.11+로 순서를 번갈아 측정합니다. 설정, 소스 라벨, 바이너리 해시, 모든 표본을 보존하고 측정 중 빌드나 테스트를 병행하지 마십시오.

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

진입 횟수 계측은 시작 프로브를 포함하는 별도 진단이며 추가 비용이 있습니다. 그 시간은 성능 결과에서 제외하십시오. 이 부하들은 전체 OS나 ISA 간 성능을 나타내지 않습니다.

[재현 방법](../testing.md#reproduce-checked-arm64-cpu-measurements) · [HVF](macos-hvf.md)

`NeverDLLVMPrivateFrameTests`는 겹치는 쓰기, 모든 진입 경로와 루프 역방향 간선, 수치 주소 보존, 외부 출력 별칭, 미초기화·순서 있는·알 수 없는 메모리, 메타데이터, 정확한 예산과 한 단위 부족 시 변경 없는 거부를 검증합니다. 독립 O0/O2 오라클은 미정의 동작 트랩으로 전체 반환값, 외부 객체, 프레임 바이트를 비교합니다. x86-64, AArch64, 빅 엔디언 AArch64, ARM32 컴파일 검증은 해당 아키텍처의 네이티브 복원 지원을 의미하지 않습니다. 공유 주소·효과 도우미 변경 시 `NeverDByteMemoryForwardingTests`도 실행합니다.

```sh
cmake --build build-release --target NeverDLLVMPrivateFrameTests NeverDByteMemoryForwardingTests --parallel 4
build-release/bin/NeverDLLVMPrivateFrameTests
build-release/bin/NeverDByteMemoryForwardingTests
```

`NeverDByteCellScalarizationTests`는 겹치는 워드, 두 진입 경로와 두 역방향 간선, 넓은 비트 폭과 2의 거듭제곱이 아닌 폭, 양쪽 바이트 순서, 저장 값 선택과 poison 의무 보존, 부분 poison 덮어쓰기, 전체 사용 그래프 거부 및 여러 객체에 걸친 정확한/부족한 예산을 검사합니다. 일반 Thin/Deep 파이프라인은 남은 배열을 제거해야 합니다. 독립 O0/O2 oracle은 8,192개 입력의 세 버전에서 24개 출력 바이트 전체, 주변 가드와 반환값을 비교하며 미정의 동작 트랩을 켜고 총 49,152회 호출합니다. x86-64, AArch64, 빅 엔디언 AArch64 및 ARM32 컴파일 검사는 네이티브 실행 검증과 별개입니다. 공통 메모리 계약 변경 시 바이트 전달 및 전용 프레임 테스트와 함께 실행합니다.

```sh
cmake --build build-release --target NeverDByteCellScalarizationTests --parallel 4
build-release/bin/NeverDByteCellScalarizationTests
```

`AndroidMutexTests.cpp`는 독립 O0/O2 및 일반/APS2/RELR 픽스처로 세 종류의 mutex, 여러 대기자, 재경합, 최종 재귀 해제, errno, 원래 이벤트, 무효 메모리, 교착과 누적 명령 한도를 검사합니다. Unicorn 및 사용 가능한 KVM/WHP/HVF에서 실행하고 불가능한 백엔드는 명시적으로 건너뜁니다. Android 실기기나 병렬 SMP 동등성을 뜻하지 않습니다.

`HighControlFlowSemantics.DeepStableContainersPreserveEveryReturnPath`는 독립 인터프리터로 48단계 블록, 루프, switch 및 예외 본문의 진입 및 우회 경로를 검사합니다. 넉넉한 실행 시간 한도로 중복 재귀 순회를 감지합니다. 구조화된 HighIR 검사이며 전체 이미지의 메서드 복원에는 별도의 완전한 목록과 의존성 검사가 필요합니다.

`SwiftOnceSources.EarlyReturnsKeepExactObjCOnceThunkProofs`는 retain 호출이 결합되거나 분리된 ARM64/x64 thunk를 검사합니다. `EarlyOnceCopyReturnsRequireTheSameCompleteTail`은 저장 변경, retain 누락·순서 변경, 순서가 지정된 로드, 반환 값 변경 및 외부 진입을 거부합니다. `IgnoredNestedReturnCopiesDoNotObserveOnceContext`는 void 콜백의 실행 가능한 두 종료 경로와 투영 후 소스 흐름을 검사합니다.

`HighControlFlowSemantics.ReturnTailCopyKeepsTheOuterLabelOwner`는 주소가 중첩 블록에 다시 나타날 때 진입 경로와 우회 경로를 독립 인터프리터로 비교합니다. `ReturnTailCopyIncludesTheFirstChildOfItsLabel`은 부모와 첫 자식이 주소를 공유하는 유효한 사례 및 대입을 보존합니다. 이 집중 검사는 전체 메서드와 네이티브 의존성 비교를 대신하지 않습니다.

`JumpTailCopyKeepsTheOuterLabelOwner`는 점프 꼬리에도 같은 소유 규칙을 검사합니다.

`EarlyStringGetterReturnsKeepOnlyInertOnceAnchors`는 조기 반환과 once 호출 사이의 빈 명령 앵커를 검사하며 그 사이의 호출이나 저장을 거부합니다.

`SwiftOnceSources.ObjCThunkRootsShareTheNestedCallbackProof` 는 공유 루트 증명과 리프가 컨텍스트를 관찰하기 시작한 뒤의 거부를 검사합니다.

`SourceABI.SwiftPointActionRequiresTwoDoublesAndContext` / `ObjCCallHints.CoreGraphicsPointActionsKeepSwiftFloatingCarriers`는 두 아키텍처를 검증하고 변경된 제공자, 약한 가져오기, 저장소 충돌, 오래된 ABI 캐리어를 거부합니다. `HighCSourceCalls.SwiftCoreGraphicsPointActionsKeepCoordinatesContextAndOrder`는 독립 Swift 캐리어 검증 함수로 O0/O2의 생성 C를 실행하여 부호 있는 0·비정규 수·NaN을 포함한 좌표 비트, 수신자 식별, 호출 순서와 보호 값을 확인합니다. 이 검사는 호출 ABI를 입증하며 상위 메서드의 완전한 복구를 뜻하지 않습니다.

`NativeSourceHints.CGContextCGRectMethodKeepsOrdinaryAndSwiftContextInputs`는 비공개 멤버와 거부할 서명을 포함하여 전체 메서드 트리와 정확한 전달 위치를 확인합니다. `SwiftFieldReceiver.CGRectMethodSelfKeepsItsLogicalParameterIdentity`와 `CGRectMethodRejectsChangedEntryAndReceiverParameter`는 파이프라인 및 게시 재검증에서 self 인덱스, 진입점 또는 인자 형식 변경을 거부합니다. 컴파일러 기록은 macOS/Mac Catalyst의 네 타깃을 포함하지만 이 진입 선언은 arm64만 지원합니다. `HighCSourceCalls.SwiftCGRectMethodKeepsContextReceiverAndAllCoordinateBits`는 O0/O2에서 생성된 C를 독립적인 Swift 스칼라 전달 참조 구현과 비교하여 네 좌표의 전체 비트 패턴, 구별되는 context/self 포인터, 단일 호출 및 저장 영역 보호를 검증합니다.

`NeverDLowInstructionBoundaryTests`는 전체 리프트 픽스처를 빌드하지 않고 LowIR 명령 출처 테스트를 실행합니다. `BackwardSharedReturnEpilogueKeepsReturnAndCallerFrame`은 정렬된 ADD 및 후위 인덱스 LDP 스택 해제와 호출자에서 링크 레지스터를 복원하는 형태를 확인하며 원래 RET X30과 공유 진입점을 독립적으로 유지합니다. `BackwardSharedReturnEpilogueRejectsChangedReturnAndOwnership`는 다른 반환 레지스터, BR X30, 누락되거나 정렬되지 않은 해제, 좁은 복원, 내부 진입점, 픽스업, 쓰기 가능하거나 모호한 매핑, 재배치 가능한 입력과 다른 형식을 거부합니다. 공유 꼬리 디코딩은 네이티브 ABI를 증명하지 않으며 호출자 저장이나 할당이 없으면 기존 프레임 증명이 실패합니다.

`NeverDOwnInteriorCallTests`는 x86과 x86-64 함수가 자신의 unwind 범위 안 레이블을 직접 call하는 경우를 Microsoft x64 `.pdata` 항목, System V x86-64 DWARF FDE, i386 DWARF FDE에서 각각 다룹니다. 푸시한 반환 주소만을 위한 call은 푸시와 점프로 리프트되며, x86-64 직선 및 루프 경우에 생성된 C는 `-O0`과 `-O2`에서 AddressSanitizer와 정의되지 않은 동작 트랩 아래 실행됩니다. 반환이 그 call 자신의 반환 주소를 꺼내는 대상은 일반 호출로 남습니다. 스택 전환 후의 반환이나 진입 스택 포인터보다 아래에서의 반환은 거부됩니다. i386 등록 체인에서 복원한 범위는 본문을 한정하지 않으므로 그 call은 call로 남습니다.

일반 서브루틴으로 판정하기 전에 반환 주소 슬롯 검사는 겹치는 쓰기, 알 수 없는 쓰기, 원자적 쓰기 및 효과가 입증되지 않은 피호출 함수의 쓰기를 거부합니다. PE, ELF 및 Mach-O 사례는 반환 주소의 부분 손상과 i386 확장 메모리 주소를 검사합니다. 전용 스택 쓰기, 버려지는 반환 주소 및 종료 분기는 계속 허용됩니다.

하나의 내부 호출 지점에 있는 혼합 출구는 두 동작을 보존합니다. 검증된 단순 near RET는 손상되지 않은 자기 반환 PC를 꺼내 정확한 후속 위치로 돌아가며, 그 PC를 버리는 출구는 원래 제어 흐름을 유지합니다. `MixedExitsResumeOnlyTheMatchingInvocation`은 PE/ELF/Mach-O x64와 ELF i386에서 최적화 여부에 따른 LLVM을 검증하고 검사기를 켠 x64 C를 실행합니다. 관련 테스트는 반복 호출을 다루고, RET를 공유하는 여러 호출 지점, 독립 또는 예외 진입점, 후속 블록에서 새로 드러난 선행 블록, 미해결 간접 출구, PC 손상, 즉시값으로 스택을 정리하는 반환 및 언어 런타임 메타데이터를 거부합니다. CFG를 재구축할 때마다 호출 소유 관계를 재검증하며, 공유 SEH 콜백 반환을 허용하지 않습니다. 비지역 출구는 부모 반환 슬롯도 별도로 증명합니다. 바깥 RET는 정확한 진입 SP에서 원래 진입 반환 PC를 읽어야 합니다. 과도한 스택 해제와 그 PC를 손상시키거나 별칭으로 접근할 수 있는 쓰기는 거부하며, 겹치지 않는 내부 쓰기는 허용합니다.

`NeverDSysVCallContractTests`는 QtXml의 `QDomNode::save`와 `QDomNode::isDocument` 형태로 x86-64 System V 호출 규약을 검사합니다. 요약이 인수 레지스터를 읽는 직접 피호출자는 수정 없이 넘어온 입력 `this`를 포함해 호출자의 값을 받습니다. 가상 호출은 지배 블록이 `RDI`에 적재한 객체를 받습니다. 한 경로에서는 `RAX`를 쓰지 않고 반환하고 다른 경로에서는 피호출자의 결과만 넘기는 메서드는 void입니다. 비교 연쇄 앞에서 `AL`에 쓴 바이트는 모든 경로에서 반환값입니다. 생성된 프로그램은 `-O0`과 `-O2`에서 AddressSanitizer와 정의되지 않은 동작 트랩을 켜고 실행합니다.

`ObjCCallHints.CIImageAffineValueKeepsProviderAndPhysicalCopyCarrier`는 CoreImage 제공자, CIImage 팩터리, 완전한 48바이트 논리 레코드와 x2 포인터를 검사하고 누락되거나 잘못된 제공자, x86_64와 충돌하는 선언을 거부한다. `ObjCImageValueCopy.OriginalFrameAndCompleteBodyAuthorizePublication`은 동일한 기계 주소를 가진 결과 대입과 원래 호출을 구분한다. `RejectsChangedCopyCallBodyAndCurrentImage`는 증명, 인수, 저장, 프레임, 메타데이터, 임포트, 중복 호출과 저장 IR에 대한 24가지 변경을 거부하며 MedIR과 HighIR을 일관되게 함께 수정한 경우도 포함한다. `GeneratedCExecutesAgainstIndependentPhysicalCopyABI`는 ARM64에서 수정하지 않은 생성 C를 O0/O2로 실행하고 컴파일러에서 독립적으로 관측한 x2 포인터를 받는 함수와 비교한다. 부동소수점 비트 패턴 6개, 선택자와 수신자 식별, 한 번의 평가, 반환 객체, 합법적인 복사본 쓰기, 입력 불변성과 경계 가드를 확인한다. 다른 호스트에서는 이 물리 ABI 실행 테스트를 건너뛴다.

`ObjCCallHints.CurrentMethodEncodingMustAgreeWithCachedDeclaration`는 현재의 비어 있지 않은 메서드 인코딩 또는 선택자와 다른 캐시 ABI를 거부한다. 선언만 제공하는 클라이언트의 기존 계약은 유지한다.

`DarwinIndirectRecordCalls.MatrixFrameEffectsRequireExactCurrentContract`는 현재 행렬·아핀 계약와 거부해야 하는 계약 변경 22개를 검사합니다. `ObjCAffineImageValueCopy.CurrentProducerInitializesThePublishedCopy`는 SDK 결과가 CoreImage 복사와 게시용 독립 재구축에 도달함을 증명합니다. `RejectsWrongProducerFrameAndSavedIR`는 생성 함수마다 12개 변경을 검사하며 입력 쓰기 누락, 프레임 밖 결과, 잘못된 공급자·ABI 전달 위치 및 소비된 Concat 입력 재사용을 거부합니다. `GeneratedCMatchesOriginalMachineAndSDKResults`는 Apple ARM64의 O0/O2에서 변경하지 않은 생성 C와 원본 ARM64 명령어를 네이티브 CoreGraphics로 실행합니다. 함수마다 1000개 사례로 결과의 모든 48바이트, 두 입력, 선택자·수신자 식별, 한 번의 호출, 반환 객체, 비공개 복사 쓰기 및 경계 보호값을 비교합니다. 다른 호스트는 이 네이티브 SDK 실행 테스트를 건너뜁니다.

`MatrixFrameEffectsRequireExactCurrentContract`는 CGRect 소비 함수와 거부해야 하는 변경 22개도 검사합니다. `ObjCAffineImageValueCopy.CGRectInputUsesTheSameCurrentFrameOwner`는 회전 → CGRect 대여 → 회전 재초기화 → CoreImage 게시를 검증합니다. `CGRectBorrowRejectsExpiredInputsAndChangedABI`는 초기화, 범위, 가져오기, 전달 위치에 대한 여덟 변경을 거부합니다. `GeneratedCMatchesOriginalMachineAndSDKResults`는 전체 순서를 O0/O2에서 1000개 사례로 원본 명령어 및 네이티브 SDK와 실행하여 저장된 각도, 결과의 모든 48바이트, 객체 및 경계 보호값을 비교합니다.

`FrameMetadataAccessorUsesCurrentCatalogAndABI`는 공유 메타데이터 선언, 두 응답 전달 위치 및 현재 프레임 witness 게시를 확인한다. `FrameMetadataAccessorRejectsChangedImportAndBytes`는 약한 가져오기, provider/이름/addend 변경, 비공개 주소 요청, 부분 spill, 잘못된 재로드 및 원래 호출 변경을 거부한다. 원래 ARM64와 생성 C의 witness oracle은 실제 Foundation URL 메타데이터 접근자도 호출한다. 두 분기 모두 O0/O2에서 각각 2048개 사례를 실행하여 동적 witness 선택, 전체 출력 바이트, 입력 보존, 호출 횟수 및 보호 값을 검사한다. 동적 스택 할당이나 witness 메모리 효과를 증명하지 않는다.

`AArch64ExclusiveTests.cpp`는 폭, 레지스터 쌍, acquire/release, 레지스터 중첩, 별칭, 정렬·권한 오류, 스냅샷, 관찰 콜백 취소·실패 및 CPU 간 경쟁을 검사합니다. `RAMReservationTests.cpp`는 동일 값 쓰기, ABA, 할당 재사용, 롤백, KVM/Unicorn 문자열 명령과 `ENTER` 쓰기의 간섭을 검사합니다. 원본 ARM64 Windows 프로세스 예제는 독점 루프를 실행합니다. `scripts/check_aarch64_exclusives.py`는 Windows ARM64 CI에서 원본 명령과 정렬 예외 기록을 수집합니다. 이 증거가 ARM64 KVM/WHP 백엔드 실행을 입증하는 것은 아니며, 사용할 수 없는 구성은 명시적으로 건너뜁니다. 동일한 독점 명령 테스트는 소프트웨어 Unicorn, 계약 간 간섭, 동일 값 및 ABA 쓰기, 같은 실행 내 실행 가능 별칭, `DC ZVA` 쓰기와 관찰 콜백 취소도 검증합니다.
 `windows-alignment-oracle.yml`은 ARM64 프로브도 실행합니다. 1,320개 관측은 모든 비정렬 오프셋, 네 가지 로드·스토어 순서, 쓰기 가능·읽기 전용·접근 불가·페이지 경계 메모리를 다룹니다. 프로브는 레지스터 초기값의 전체 비트 폭과 오류 전에 커밋된 부분 쓰기를 보존합니다. `WindowsExclusiveProcessTests.cpp`는 1,320개의 원본 Windows ARM64 관측을 `WindowsExclusiveNative.def`의 네이티브 다이제스트와 비교합니다. 코드와 데이터 배치만 정규화하며 레지스터 값, 예외 메타데이터와 RAM 효과를 보존합니다.

`AArch64AtomicTests.cpp`는 독립적으로 어셈블한 LSE 인코딩 168개, 레지스터 별칭, 부호 비교, 권한, 취소, 물리 예약 및 NZCV 전송을 검사합니다. `scripts/check_aarch64_atomics.py`는 연산 결과, 예외 컨텍스트 및 RAM 범위를 담은 Windows ARM64 원본 기록 1,100개를 수집합니다. 파서 검사는 누락되거나 불일치하는 증거를 거부합니다. 네이티브 KVM/WHP 실행은 별도 검증이 필요합니다. checked 프로세스 회귀는 `WindowsAtomicProcessTests.cpp`가 실행하며 전체 기록의 다이제스트는 `WindowsAtomicResults.def`에 보관합니다.

구조적으로 상수인 네이티브 대상은 기존 실행 가능성 검사 스케줄러를 직접 사용합니다. 기호 단일 대상은 완전한 열거 뒤에만 입력 술어를 유지합니다. 회귀 테스트는 직선 실행과 같은 질의 예산으로 상수 전송 128회를, 전송당 열거 질의 2회로 계산된 전송 32회를 검증하고, 제약 없는 주소 상위 비트와 분기 영역을 유지합니다. 전체 상태 결과 변경, 정렬 제약 누락, 대상 한도 0, 질의나 명령 예산 부족은 거부합니다. 여러 대상과 불완전한 열거에 대한 기존 거부 검사도 계속 필요합니다.

네이티브 분기는 다른 간선을 배제하는 UNSAT 증명이 완료된 뒤에만 남은 간선에서 입력 영역을 유지합니다. 테스트는 양쪽 방향 각각 32회의 조건부 전송을 솔버 게이트 512개 이내에서 검증하고, 정확한 질의 예산, 1회 부족한 예산, 게이트 소진을 확인합니다. 정렬 변경이나 누락, 비교 반전, 종료 상태 변경은 거부해야 하며, 임의의 미정의 제어와 두 간선이 모두 실행 가능한 경우의 기존 테스트도 계속 필요합니다.

비트 전개 캐시와 순회 저장소는 실제 도달한 식 노드와 변수만 기록합니다. `NeverDSolverTests`는 희소한 큰 식별자, 증분 단언 사이의 컨텍스트 증가, 캐시된 비트 재사용, 모델 추출 및 가정 변경을 검사합니다. 관련 없는 넓은 식은 인코딩하지 않으며, 도달한 너비 위반, 잘못된 루트 및 게이트 예산 소진은 계속 거부합니다.

`SourceFrameAnalysis.CallStorage*`는 정확한 호출 위치, 도달 정의, 초기화, 패딩, 탈출, 경계 및 순환을 검사하며 소스 승인을 부여하지 않는다. `ObjCFrameBlockBorrows.*`는 설명자로 제한한 동기 대여와 import, 헤더, ABI, 명령을 변경한 19개 사례를 검사한다. 패딩은 증명되지 않은 상태로 유지하고 초기화되지 않은 소유권 필드를 거부한다. block 구성, 캡처 읽기 및 콜백 의존성 폐쇄는 별도의 게시 검사로 남는다.

block과 복사본 게시 테스트는 독립된 두 48바이트 범위, 기술자 중첩, 콜백 본문 변경, 오래된 기계 명령과 IR, 본문에서 분리된 호출 위치 및 정확한 투영 순서도 검사합니다. `MixedWidthFrameCopiesMeetEveryInitializedByte`와 `FrameCoverageCannotHideMissingBytesOrPointerJoins`는 두 합류 순서의 8/16바이트 저장, 누락 바이트, 쓰기 가능한 대여의 무효화 및 부분 덮어쓰기 후 남은 포인터 정체성을 검사합니다.

루프 관계 테스트는 임의 반복 횟수의 고정 및 변하는 함수 임시 값, 양쪽 독립 오프셋, 계획 결합, 부분 및 비정렬 범위, 두 바이트 순서와 임시 값 순위를 다룹니다. 네이티브 합성은 새 저장소를 후보 쪽에만 유지합니다. 접두부 누락, 미선언 또는 미정의 바이트, 잘못된 투영, 대입 누락, 프로그램 동작 변경 및 정의 집합 충돌은 인증을 거부합니다. 실행·질의·관측 예산은 정확한 한도에서 통과하고 하나 부족하면 실패하며 추론이 후속 증명 예산을 늘릴 수 없습니다. 수명은 다이제스트에 바인딩되며 일반 네이티브 ABI는 확립하지 않습니다.

네이티브 루프 관계 테스트는 임의 반복 횟수에서 조건 분기 지연 수집과 미감사 거부 경계 보존을 검사합니다. 수동 및 추론 계획은 전체 진입 영역과 귀납 영역을 다시 검사해야 하며, 도달 가능한 잘못된 분기, 변경된 네이티브 갱신, 질의·명령 예산 소진은 인증서를 거부합니다. 도달 불가능한 경계의 변경 바이트를 바인딩하고 엄격한 기본값과 잘못된 계획 거부, 두 증인 정책, 수집 옵션 조합, 정적 API와 중첩 명령 거부를 확인합니다. 의미 스키마 17가 이 허용 범위를 바인딩하며 일반 네이티브 ABI와 소스 합성은 별도 의무입니다.

`ObjCSuperGetterSources`는 네 캐리어 CGRect getter, 열 가지 게시 정보 변조 거부, 같은 기계 본문을 공유하는 Boolean/CGRect 호출자를 검사합니다. O0와 O2 실행 비교는 정확한 반환 비트(음의 영, 무한대, NaN 페이로드 포함), 수신자/클래스 식별, 메타데이터 호출 후 선택자 로드를 확인합니다. Apple ARM64는 원래 컴파일러 thunk와 생성 C를 함께 실행하고, 다른 호스트는 네이티브 레코드 ABI로 생성 C를 실행합니다.

`LowIRLoopInference`는 임의의 초기 상위 비트를 가진 8·24·32비트 카운터 투영, 증가와 감소, 레지스터, 프레임, 함수 임시 저장소와 두 바이트 순서를 검사한다. 완전한 자기 증명은 통과하고 결과 변경, 정체, 좁은 폭의 순환과 동등 종료 조건 건너뛰기는 거부한다. 연산, 질의, 경로, 순위 후보와 확장 예산은 정확한 한도에서 통과하고 하나 부족하면 실패한다. 최종 증명의 연산, 질의와 관측 예산은 따로 검사한다.

`ObjCCallHints.SDKRecordData*`는 두 외부 레코드, 각 double 오프셋, 두 Darwin 아키텍처와 제공자 별칭뿐 아니라 변경된 가져오기, 약한 연결, 누락된 라이브러리, 충돌하는 수정, 쓰기 가능한 저장소와 불완전한 범위를 검사합니다. `python3 -m unittest scripts.tests.test_generate_darwin_record_data_declarations scripts.tests.test_generate_darwin_data_declarations`는 프로필 충돌, 대체 레이아웃, 잘못된 크기·정렬, TLS와 아키텍처별 내보내기를 검사합니다. 고정된 SDK와 libclang, 출력 경로, `--check`를 지정하여 `generate_darwin_record_data_declarations.py`로 카탈로그를 재현할 수 있습니다. 이 선언 검사는 네이티브 간접 결과의 초기화나 메서드 복원을 증명하지 않습니다.

`LowIRLoopInference.ProjectedBounds*`는 카운터와 경계의 상위 비트가 임의인 동등 종료를 8·24·32비트, 세 저장 종류와 두 바이트 순서에서 검사한다. 완전한 증명은 경계 변경, 정체, 종료 값 건너뛰기, 순환과 관측되는 상위 입력 바이트 변경을 거부한다. 추론과 증명 예산은 독립적이며 정확한 한도와 하나 부족한 경우를 검사한다.

`LowIRLoopInference.LateCounter*`는 상수 초기화 뒤 일반화에서만 드러나는 8·24·32비트 레인을 레지스터, 프레임, 함수 임시값, 두 바이트 순서와 임의의 경계 상위 비트로 검사한다. 동등 종료의 완전한 증명은 통과하며 정체, 종료 값 건너뛰기, 경계 변경과 관측 상위 바이트 변경은 거부한다. 추론과 최종 증명의 정확한 예산 및 하나 부족한 예산을 각각 확인한다.

`LowIRLoopInference.ProjectedComparisonBits*`는 루프 헤더의 캐시된 좁은 동등 조건을 임의의 경계 상위 비트로 검사한다. 8·24·32비트, 세 저장 종류, 두 바이트 순서, 상수 또는 상위 비트가 있는 초기화를 포함한다. 완전한 증명은 캐시값과 관측 상위 바이트 변경, 경계 변경, 정체 및 종료 값 건너뛰기를 거부한다. 추론과 최종 증명의 정확한 예산 및 하나 부족한 예산을 각각 검사한다.

`LowIRLoopInference.OrderedComparisonBits*`는 8·24·32비트, 세 저장 종류와 두 바이트 순서에서 캐시된 부호 없는 순서 비교의 두 불리언 인코딩을 검사한다. 완전한 증명은 비종료 갱신, 비교와 경계 변경 및 관측 상위 바이트 변경을 거부한다. 추론과 증명의 정확한 예산 및 하나 부족한 예산을 각각 확인한다. 인코딩을 바꾼 테스트는 증명 전에 원래 연산 다이제스트를 다시 바인딩한다.

`LowIRLoopInference.MutablePrefixBounds*`는 상위 비트가 변하는 8·24·32비트 파생 경계, 세 카운터 저장 방식, 두 바이트 순서와 직접·캐시 종료를 검사한다. 비종료, 이동하는 동등 경계, 관측 상위 비트·캐시 변경과 정확한 예산 및 하나 부족한 예산을 포함한다. 이동하는 부호 없는 순서 경계는 래핑 시 종료할 수 있으며 별도 완전 증명 회귀로 확인한다.

`LowIRLoopInference.SharedTemplatesFitIndependentOperationBudgets`는 추론 1,024회와 독립 증명 640회의 연산 안에서 중첩 부분 카운터를 증명합니다. 정확히 같은 순수 표현식과 불변 접두부 읽기는 한 절단점 재구성 안에서만 공유하며, 피연산자 식별 정보, 출력 폭, 위치 공간을 유지합니다. 테스트는 카운터와 경계의 전체 워드를 관측하고, 변경된 접두부 계산과 연산 하나가 부족한 예산을 거부합니다. 기존 레지스터, 프레임, 함수 임시 값, 바이트 순서, 비종료 사례도 계속 실행해야 합니다.

`LowIRLoopInference.CompletedEntailments*`는 양쪽 바이트 순서의 종료 및 비종료 프레임 루프 간 세션 격리, 솔버/노드 한도 소진, 독립 증명 예산을 확인합니다. 가변 경계 회귀는 캐시 적중 시에도 정확한 논리 질의 예산과 한 단위 부족한 예산을 검증하며, 네이티브 반복 컨텍스트 증명은 영역을 포함한 재사용을 확인합니다.

`LowIRLoopInference.IncrementalEntailmentsKeepRollingBudgets` 는 동일한 제약 영역 안에서 인코더를 재사용하는지 확인합니다. 영역이 바뀌면 인코더를 폐기하며, 누적 게이트 용량이 소진되면 새 인코더로 한 번만 재시도하고 쿼리를 한 번 더 계산합니다. 두 바이트 순서에서 전체 카운터와 경계 워드 관측을 유지하며, 정확한 쿼리 예산과 한 번 부족한 예산, 게이트·너비·탐색 한도 초과 시 거부, 독립적인 최종 증명 예산을 검증합니다.

`LowIRLoopInference.RebuiltCounterLanes*` 는 카운터의 다른 비트를 접두 상태 값에서 다시 만들거나 독립적으로 변경할 때 정확히 일치하는 투영 갱신을 검사합니다. 레지스터, 프레임, 함수 임시 값에 대해 두 바이트 순서, 1·3·4바이트 카운터, 직접 및 캐시된 종료 조건을 다루며 전체 카운터·경계·태그를 관측합니다. 관측되는 상위 태그 삭제, 비종료 갱신, 종료 가드 누락, 한 단위 부족한 추론·증명 예산은 거부해야 합니다. 구조적 점화식 일치는 일반화와 순위 후보만 제안하며, 전체 전이 및 최종 증명이 여전히 필요합니다. 고정된 연산 및 쿼리 예산에서도 기호 투영 카운터를 검증하여 상수 접두 상태의 우연한 일치가 추가 관계로 확장되지 않도록 합니다.

`LowIRLoopInference.ProjectedCounterCopies*`는 카운터 레인을 독립된 태그가 있는 워드를 통해 복사한 뒤 증가시키는 중첩 루프를 검사합니다. 전체 상태 사례 144개는 레지스터, 프레임, 함수 임시 값, 두 바이트 순서, 1/3/4바이트 레인, 직접 또는 캐시된 종료 조건과 비교용 전체 워드 복사를 포함합니다. 투영된 동등 관계는 저장된 도달 상태와 모든 유입 전이에서 성립해야 하며 상위 비트는 독립적으로 유지됩니다. 전이 도메인의 함의 증명으로 서로 다른 매개변수를 통한 덧셈 점화식을 인식할 수 있습니다. 상위 태그 누락, 잘못된 갱신, 보호 조건 누락, 추론 또는 최종 증명 예산이 한 단위 부족한 경우는 계속 거부됩니다.

`LowIRTransferredCounterState.*` 및 `LowIRLoopInference.TransferredCountersKeepProofBoundaries`는 각 절단점을 우회하는 루프가 있는 상태에서 카운터 저장 위치가 절단점 사이에서 바뀌는 경우를 검사합니다. 정확한 기호 단위 스텝 전송으로 원본 카운터의 보호 조건과 한 절단점에서 다른 위치를 읽는 대체 순위를 제안하며, 모든 조건과 순위는 전체 전이 증명이 필요합니다. 전체 상태 사례 192개는 레지스터, 프레임, 함수 임시 값, 두 바이트 순서, 1/3/4/8바이트 카운터, 독립 태그와 위치가 고정된 대조 사례를 포함합니다. 결과나 태그 변경, 잘못된 순위 매핑, 비종료 갱신, 보호 조건 누락, 추론 또는 최종 증명 예산 부족은 거부됩니다. 탐색은 기존 기호 노드 한도를 사용하므로 선택적 그래프 선택 작업 예산은 0으로 유지할 수 있습니다. 0까지 감소하는 경우와 입력 상한까지 증가하는 경우를 모두 포함합니다. 새 카운터가 발견되면 모든 절단점 템플릿을 다시 구성한 뒤 경계와 비트 구간 보호 조건을 제거합니다. 나머지 확장 과정과 독립 증명은 계속 수행합니다. 전체 상태 행렬은 저장 공간·방향·이동 방식에 따라 이름이 있는 매개변수 그룹 12개로 나뉘며 각 그룹에 16개 조합이 있습니다. CTest는 각 그룹의 결과와 실행 시간 제한을 별도로 관리합니다.

`LowIRLoopRefinement.GuardedCuts*`와 `BinaryLowIRLoopRefinement.GuardedCuts*`는 같은 PC, 레지스터·프레임·시스템 플래그, 두 바이트 순서, 미일치 유한·순환 경로, 중첩과 잘못된 쌍, 접두 일반화, 미정의 값 증인, 메타데이터, 다이제스트와 공통 예산을 검사한다. 독립 네이티브 테스트는 같은 루프 주소의 두 R10 문맥을 증명하고 미감사 경계가 먼저 검사됨을 확인한다. 일반 ABI 인증은 별도다.

`BinaryLowIRLoopInference.NativeSelectors*`는 두 레지스터 문맥, 프레임만으로 구분되는 문맥, 세 영역의 논리곱, 구분 불가능한 템플릿, 출처 및 네이티브 본문 변이, 추론과 증명의 독립적인 정확한 예산 및 하나 부족한 예산을 검사한다. 루프 횟수는 임의이며 진입 상수를 추가하지 않는다.

`NativeSelectorsGeneralize*`는 레지스터와 프레임의 교대 단계에 대한 자동 복구와 완전한 네이티브 증명을 검사하며, 상위 비트가 기호적인 바이트 마스크도 포함한다. `NativeSelectorState*`는 잘못된 순위/본문, 마스크 밖 비트 손상, 잘못된 대입 및 작업량/메타데이터의 정확한 예산과 하나 부족한 예산을 검사한다. 명시적인 유효 계획은 실제 빌더와 변환 전후의 완전한 네이티브 검사를 결합하여 겹치는 절단점과 분리된 절단점, 원본 접두 출처 보존, 대체 경로 스캔 비용 및 임시 오프셋 오버플로 거부를 검증한다. 이 명시적 계획 검사는 자동 추론 범위와 구분한다.

`DarwinIndirectRecordCalls`는 현재 MakeScale 계약과 22가지 가져오기/ABI 변경을 검사하고, 공유 값 복사 증명으로 완전한 48바이트 비공개 결과를 소비합니다. 정렬되지 않거나 이동, 겹침 또는 프레임 범위를 벗어난 결과는 거부됩니다. 완전한 반환 ABI를 유지하더라도 확정 쓰기 효과를 제거하면 거부됩니다.

`SourceFrameAnalysis.IncomingResultAddressNeedsCompleteEntryIdentity`는 진입·캐리어·쓰기 변경 열 가지와 진입 ABI 누락을 거부한다. `NativeSourceHints.IndirectResultTailCallRetainsExplicitOutputAddress`는 직접 꼬리 호출을 재리프팅하고 명시적 출력 매개변수, 쓰기 여섯 번과 게시 게이트를 확인한다.

`NativeSourceHints.FourDoubleCallerDemandNeedsEveryUnchangedCarrier`는 네 하위 레인, 독립적인 상위 쓰기와 선언·제어 변경 아홉 가지를 확인한다. `FourDoubleReturnRequiresEveryComputedLowLane`는 불완전한 결과나 무효 계약 열두 가지를 거부한다. `DarwinNativeRecordReturns.FourComputedDoublesExecuteAtO0AndO2`는 각 최적화 수준에서 2048개 사례의 32바이트 전체 결과를 독립 산술 오라클과 비교한다.

`DarwinIndirectRecordCalls.AffineInvertSnapshotsItsCompleteAliasedInput`는 O0/O2 각각 2560개 사례에서 동일·중첩·분리된 입력과 출력, 입력 비트 패턴, 한 번의 호출, 48바이트 전체 결과와 보호된 저장 공간 전체를 확인한다. 이는 물리 복사와 스냅샷 오라클이며 원본 기계 코드나 네이티브 SDK 실행은 아니다. 현재 행렬·아핀 계약 테스트는 계약마다 변경 22개의 거부를 유지한다.

`DarwinIndirectRecordCalls.AffineTranslatePreservesScalarBitsAndSnapshotsAliasedInput`은 O0와 O2에서 각각 2560개 사례를 실행한다. 두 스칼라의 비트 패턴, 여섯 입력 필드, 한 번의 호출, 전체 출력 바이트와 동일·중첩·분리 배치의 보호된 저장 공간을 검사한다. 스칼라 ABI 변경 네 가지와 공유된 임포트/ABI 변경 22가지를 거부한다. 비트 단위 스텁은 물리 인수와 사전 복사를 검증하며, 평행 이동의 수학적 판정이나 원래 기계어 실행은 아니다.

`NativeFloatingReturnProof.HFAResultFieldsNeedTheExactCompleteDefinedCall`은 아홉 필드 선택과 호출·캐리어·너비·오프셋·SSA 변경에 대한 열일곱 거부 사례를 다룬다. `HFAFieldExtractionNeedsADominatingCall`은 형제 경로의 생성자를 거부한다. `NativeSourceHints.HFAFieldTypeRequiresCurrentCallAndFrameProofForPublication`은 다섯 명령의 ARM64 호출자를 리프팅하고 추론된 스칼라 결과를 재리프팅하여 게시 조건을 확인한다. 잘못된 제공자나 LR/SP 복원 누락은 거부된다. 소스 타입과 투영 검증이며 원래 기계어 본문 실행은 아니다.

CPU0 명시적 선점, 가상 시계 의미와 현재 한계는 [드라이버 스케줄링](driver-scheduling.md)을 참조하세요.

`SwiftOnceSources.FoldedObjCGetterTailsExecuteOnceAndRetainsAtO0AndO2` 는 실제 ARM64/x64 반환 꼬리를 접고 결합 또는 분리된 retain 호출과 독립 또는 인라인 조건값을 다루며, 출력 C를 런타임 스텁으로 O0/O2에서 실행한다. 결과 비트, 한 번의 초기화, 호출 순서와 캐시값 변경을 검사한다. `FoldedObjCGetterTailsRevalidateCurrentStorageAndCalls`는 저장된 계획이 있어도 너비, 순서, 내장 연산, 저장소, 결과, 호출과 현재 가져오기 변경을 거부한다. 이는 통제된 소스와 스텁 검사이며 원래 WMF 기계어나 네이티브 Swift 런타임 실행은 아니다.

`SourceFrameAnalysis.CompleteOutput*`는 완전하거나 짧은 접두 영역, 모든 반환 경로의 병합, SDK 꼬리 호출 쓰기, 누락 바이트, 포인터 탈출 및 ABI 전달 위치 제약을 검사한다. 호출자 사례는 없거나 짧은 인증서, 정렬 오류, 프레임 경계 위반 및 저장 레지스터 겹침, 별칭, 후속 쓰기로 인한 무효화와 살아 있는 불투명 값의 겹침을 거부한다. `NativeSourceHints.CompleteNativeOutput*`는 조립한 ARM64 생산자와 소비자를 재검증하고 완전한 SDK 입력 범위를 요구하며 오래된 코드, CFG, ABI, 감사, 공급자 및 호출 위치 증거를 거부한다. 이는 바이트 초기화와 소스 허용 검사이며 원래 기계 코드 본문을 실행하거나 네이티브 논리 반환값을 인증하지 않는다.

`MedCallingConvValueFlow.FPInputsFollowOnlyAuthenticatedCallPrefixes` / `NativeSourceHints.PreservedFPPrefixesRetainAllEntryInputsAfterSDKCalls`: 보존 접두 영역 회귀는 유효한 읽기 세 가지와 전달 위치, 접두 영역, 호출 소유 정보 및 미사용 값에 관한 거부 사례 열아홉 가지를 검사한다. 조립한 ARM64 호출자는 SDK 호출을 거치면서 네 개의 진입 double 레인을 모두 유지하며 새 리프팅으로 완전한 매개변수 ABI와 소스 허용을 확인한다. 변경하지 않은 허용된 WMF `0x36350` 메서드는 독립적인 네이티브 CoreGraphics 뒤집기·이동·정규화·연결·적용 식과 비교하여 O0 및 O2에서 각각 2048 사례를 통과한다. 결과 32바이트 전체, 수신자/선택자 및 입력 보호 영역을 검사하며 0, 음수, 무한대와 NaN 크기를 포함한다. 원래 WMF 기계 코드 본문은 실행하지 않는다.

`SourceABI.SwiftEntryCapturesAndReturnsTheErrorRegisterOnEveryPath`는 ARM64/x64 진입 캡처, 두 반환 경로 및 누락되거나 변경된 전달 증명의 거부를 검사합니다. `NativeSwiftCallsKeepBothResultsAndPostCallErrorBranches`는 호출 결과, 갱신된 오류 레지스터와 후속 조건을 유지하고 내부 이름 충돌과 두 출력 순서를 검사합니다. 생성 C는 호스트 Darwin 대상에서 O0/O2로 실행하여 독립적인 성공/실패 기준과 비교합니다. `SwiftFunctionSymbols.RegularExpressionInitializerRetainsContextAndError`는 별칭, 전체 심볼 변경, 비코드 진입과 미지원 이미지 형식을 거부합니다. 원래 WMF 생성자를 실행하거나 상위 메서드의 완전한 복원을 입증하지는 않습니다.

`NativeSourceHints.SwiftErrorDeclaration*`는 관측으로 추정한 스칼라 ABI를 컴파일러 선언으로 바꾼 뒤 조립된 ARM64/x64 진입점을 다시 리프트합니다. 현재 감사가 없거나 불완전하면 교체를 거부하며, 옵션·MedIR·HighIR의 명시적 소스 계약은 우선권을 유지합니다. 진입점 테스트는 HighIR 변환 전에 MedIR 오류 출력 표식 누락이나 잘못된 피연산자 너비도 거부합니다.

모든 경로가 오류 레지스터를 덮어써도 진입점의 캡처 값은 라이브니스 루트로 남으며, once 바인딩 뒤의 최종 소스 정리에서도 유지됩니다. `NativeSourceHints.SwiftErrorCallsRequireCurrentDirectNativeProjection`는 없거나 null이거나 변경되거나 증명되지 않은 피호출 함수와 변경된 대상, 간접 호출, 불완전한 결과, 누락된 피연산자 및 호환되지 않는 효과를 거부합니다.


`SwiftFunctionSymbols.RepeatedDeclarationsKeepEveryRecordField`는 동일한 중복 레코드를 검사하고 변경된 이름, 크기, 경계 출처 또는 이름 출처를 거부합니다. `NativeSourceHints.SwiftErrorCallResults*`는 ARM64/x64 호출자 자동 추론을 검사하며 현재 피호출자 누락, 변경된 기계 연산, 오래된 감사, 불완전한 ABI와 누락되거나 좁아지거나 관련 없는 결과 추출을 거부합니다. 진입 소스 실행은 충돌하는 선택적 디버그 선언이 있어도 연결된 규약과 오류·컨텍스트 역할을 유지하는지 확인합니다.

Swift witness 생성기는 ARM64/x86-64 macOS와 Mac Catalyst에서 `CurrentValueSubject: Publisher`와 `Range<Bound: Comparable>: RangeExpression`을 검증합니다. `scripts.tests.test_generate_swift_witness_contracts`는 변경된 제네릭 입력, 메타데이터 응답 타입이나 멤버, 프로토타입, 내보내기 제공자와 불완전한 흐름을 거부합니다. `ObjCSourceBindings.SwiftWitnessUndefRequiresExactDescriptorContract` 및 `SwiftWitnessUndefRejectsUnprovedInputAndABI`는 두 설명자를 두 아키텍처에서 확인하며, 설명자와 아키텍처마다 runtime/가져오기 식별, 약한 또는 충돌하는 저장소, ABI와 부수 효과에 관한 33개 변형을 검사합니다. 이 카탈로그는 프레임 배치나 빌림 계약을 부여하지 않습니다.

`scripts.tests.test_generate_swift_data_declarations`는 완전한 `String.Index` 설명자 질의를 확인하고 기호 셀, 레시피 바이트나 길이, 메타데이터/캐시 흐름, runtime ABI 변경 및 중복되거나 누락된 정의를 거부합니다. `ObjCSourceBindings.SwiftRangeIndexDescriptorKeepsItsCompleteRecipe`는 두 아키텍처에서 선두가 아닌 오프셋 3의 설명자를 확인합니다. `SwiftRangeIndexDescriptorRejectsStaleIdentityAndRecipe`는 각 아키텍처에서 20개 변형을 거부하고 기존 주소 힌트와 helper 출력을 재검증합니다.

`ObjCSourceBindings.PrivateFramePointerTailRequiresExactStoreOnEveryPath`는 PHI 병합 후 객체 로컬의 순환과 같은 순환에 비공개 프레임 값이 들어가는 경우를 검증합니다. 객체 순환은 정확한 포인터 저장을 보존하지만 프레임 값이 있는 순환, 부분 덮어쓰기와 알 수 없는 프레임 유출은 증명을 거부합니다.

`ObjCCallHints.FoundationGenericNSRangeKeepsSixPointersAndTwoWords`는 두 아키텍처와 공급자, 모든 인자와 결과를 검증하고 약한 가져오기, 가산 오프셋, 다른 공급자, 오래된 심볼과 만들어낸 대여 효과를 거부합니다.

`scripts.tests.test_generate_swift_witness_contracts`의 String 리더는 완전한 흐름을 검증하고 저장소·ABI·흐름 변형 28개와 모호한 선언 7개를 거부하며 입력 예산을 적용합니다. 바인딩 테스트는 두 아키텍처의 네 서술자에 각각 33개 변형을 적용합니다. 서술자 식별은 프레임 레이아웃이나 대여를 허용하지 않습니다.

`PreparedFiniteKeys.*`는 문맥 소멸과 이름 변경, 투영 순서와 한도, 이동 후 명시적 무효화, 잘못되거나 불완전한 결과, 빈 도메인과 비단일 도메인, 정확한 용량 경계를 검사합니다. 기존 캐시와 프레임 회귀도 준비된 키 경로를 검사합니다.

`SourceABI.SwiftPointTransformKeepsTwoFloatingInputsAndResults`는 두 아키텍처에서 레지스터, 배치, 컨텍스트 역할 및 간접 결과 변경을 거부한다. `SourceABI.SwiftPointForwardingPreservesBothIEEECarriers`는 -O0/-O2에서 전달 소스를 실행하여 두 필드의 부호 있는 0, 비정규 수, 무한대와 NaN 페이로드를 검사한다. 선언 테스트는 컴파일러 및 이름 있는 인자 형태를 허용하고 변경된 서명과 모호한 이미지 식별을 거부한다.

MainActor 픽스처는 고정 메타데이터와 정적 테이블의 전체 흐름을 확인하고 저장소, ABI, 메타데이터 추출, 테이블 식별, 추가 효과, 누락되거나 중복된 선언 및 입력 예산 초과를 거부합니다. 두 카탈로그는 모든 대상에서 세 SDK 내보내기를 요구합니다. arm64/x64 witness 바인딩 시험은 네 설명자 각각에 대해 아키텍처별 33개의 입력, 가져오기 및 ABI 변이를 확인합니다. 호스트 런타임 시험은 다섯 인스턴스화 인수 비트 패턴으로 공개 테이블을 비교합니다.

`BitVectorEncodingClone.WatchMigrationAndGrowthOutliveTheSource`는 복사 후 원본 소멸, 리터럴 테이블과 공유 감시 목록 확장, 형제 복사본의 독립 변경, 감시 방문 한 번에서의 전파 중단을 검사합니다. 재개된 전체 모델을 원래 절과 독립적인 불리언 관계로 검증합니다.

`ObjCCallHints.SwiftPublishedAccessorsKeepOpaqueValueAndAllKeyPaths`는 ARM64/x86-64와 두 정식 Combine 제공자에서 두 접근자를 검증하며, 조합마다 ABI 변형 아홉 개와 가져오기 식별 변형 여덟 개를 거부합니다. 독립 SDK 검증은 ARM64 호스트에서 두 소스 아키텍처 구성의 생성 C를 O0/O2로 실행하고, 128회 호출에서 페이로드 24바이트 전체, 입출력 보호 영역 및 두 owner 식별을 비교합니다. 교차 컴파일 구성 여덟 개가 macOS/Mac Catalyst의 두 아키텍처를 확인합니다. 런타임 검증은 setter가 소비하는 참조를 보존하며 제품 코드의 빌림이나 소유권 생략을 허용하지 않습니다.

`ObjCCallHints.SwiftMainActorSharedKeepsObjectAndMetatypeContext`는 ARM64/x86-64의 전체 반환값과 swiftself 전달 위치를 검증하며, 아키텍처마다 ABI 변형 열 가지와 가져오기 식별 변형 열 가지를 거부합니다. 독립 SDK 검증은 두 소스 아키텍처 구성의 수정하지 않은 생성 C를 ARM64 호스트에서 O0/O2로 실행합니다. 128번의 호출에서 싱글턴과 메타타입 식별 및 참조 소유권 균형을 확인합니다. 여덟 가지 교차 컴파일 구성은 두 아키텍처의 macOS와 Mac Catalyst를 다루며, x86-64 네이티브 실행은 별도 검증 범위입니다.

`BitVectorEncodingClone.RootQueuePreservesDecisionsAcrossGrowthAndBudgets` 는 루트 할당 변수와 미결정 변수의 혼합, 비결정 루트 변수, 복사본의 재복사, 원본 소멸, 후속 변수 증가, 두 기본 극성, 예산 중단과 재개, 충돌과 재시작을 검사합니다. 전체 모델과 모든 검색 카운터는 새 인코딩과 같아야 합니다.

`ContextFiniteProofs.*`는 컨텍스트와 소유자 격리, 소유자 교체, 토큰 이동, 정확한 술어와 투영 순서, 노드 추가, 완료 및 미완료 결과, 저장 한도와 LRU 제거를 검사합니다. 프레임 테스트는 저장 전 마지막 유일성 질의와 캐시 적중 시 심볼릭 노드 한도를 확인합니다.

`LinuxPriorityTests.cpp`는 명시적인 작업 상태, 스레드 격리, 누락된 관찰값, 잘못된 JSON, 프로필 허용과 거부 효과를 검사합니다. 독립적인 x64/AArch64 원시 호출 프로그램을 O0/O2에서 실행하여 nice 제한, 시스템 호출 인수의 32비트 축소, CAP_SYS_NICE/RLIMIT_NICE 권한 경계와 커널 getpriority 인코딩을 검증합니다. `NeverDLinuxProcessTests`에서 `LinuxPriority.*`와 `Backends/LinuxPriorityProcess.*`를 실행하고, 공유 커널/JSON 변경 시 전체 Linux 프로세스, Android 네이티브 및 프로세스 공개 API 테스트를 실행합니다. 선택적인 네이티브 전송이 없으면 명시적으로 건너뜁니다.

`LinuxKernelAvailability.*`는 명시적인 부재 입력과 프로필 허용을 검증합니다. `Backends/LinuxKernelProcess.*`는 독립적인 x64/AArch64 O0/O2 원시 호출 프로그램으로 인수 검사 전의 ENOSYS 및 미지정/무관한 호출의 거부를 확인합니다. Android syscall 픽스처는 원시 SVC와 Bionic `syscall`을 비교하며 원시 반환값과 errno 효과를 구분합니다. 가용성 변경 시 이 집중 테스트, 전체 Linux 프로세스 및 공개 API 테스트와 Android syscall, 네이티브 진입 및 시그널 테스트를 실행합니다.

`CompletedQueryCache.*`는 전체 바이트 영역의 답, 모든 압축 위치, 확장, 컨텍스트와 소유자 격리, 잘못되거나 불완전한 입력, 정확한 저장 한도를 검사합니다. 네이티브 분기 회귀는 완료된 답으로 백엔드 작업을 생략해도 고정된 논리 질의 비용과 정확한 예산 및 하나 부족한 예산의 거부를 유지합니다.


`BinaryLowIRRefinement.NativeTargetDomainsKeepIndependentProjections` / `FrameOffsets.FrameAndJointTargetProjectionsKeepIndependentSearches` 는 분기 변경과 기호적 프레임 쓰기를 포함한 반복 네이티브 대상 체인, 고정 논리 비용, 정확하거나 한 번 부족한 질의 예산, 잘못된 대상 한도, 게이트 예산 소진 및 잘못된 종료 관측을 검사합니다. 교차하는 프레임 및 상관 대상 투영은 술어 교체 전후에도 완전한 튜플, 관측 순서와 불완전한 결과 거부를 유지합니다.
`FrameOffsets.Cached*`는 기준값의 상위 비트를 자유롭게 유지한 주소 평행 이동, 부호 없는 순환, 합의 형태 변경, 두 캐시 모드, 술어 분리, 용량 0, 쿼리／노드 예산 거부, 빈 집합과 비유일 집합의 구분을 검사한다. 최초 요청은 완전한 솔버 증명을 유지하며, 후속 평행 이동은 남은 쿼리 예산이 없어도 이미 완료된 증명을 사용할 수 있다.

## 출시된 Android GKI 커널 계약

`AndroidTestExecution.def`는 `FiniteRegistryRejectsBeforeSuccessAndCanBeReused`에 전체 CTest 제한 120초와 `RUN_SERIAL`을 설정합니다. 두 워크로드는 각각 30초 실행 한도를 유지하며, 직렬화는 용량 테스트의 경합을 방지합니다. O0/O2 및 재배치의 여섯 구성을 모두 포함합니다.

`LinuxPIDFD.*`는 계열 파싱, 잘못된 열거, GKI와 부재 관측 충돌, 잘못되거나 과도하거나 모순된 작업 목록을 로드 전에 검사합니다. `Backends/LinuxPIDFDProcess.*`는 독립적인 O0/O2 x64/AArch64 호출자로 여덟 계열의 플래그, 공유 할당, 제한, close/재사용, 닫힌 목록, 비리더 오류와 스칼라/벡터 순서를 확인합니다. 부재 대상과 비리더는 FD 소진 전에 검사하며 스레드 플래그와 암시적 self만 있는 빈 목록도 다룹니다. 벡터 사례는 앞선 음수 길이와 뒤의 접근 불가 메타데이터, 원래 범위가 사용자 한계를 넘지만 제한한 범위는 유효한 버퍼를 비교하여 pidfd와 두 캡처 스트림을 확인합니다. Android의 `ReleasedGKIProcessDescriptorsShareRawAndBionicOwnership`, `ReleasedGKIVectorImportRetainsRawAndBionicErrors`, `ReleasedGKICatalogueRetainsRawAndBionicLookupErrors`는 여섯 재배치 구성에서 원시 오류, Bionic errno, 목록과 소진 규칙을 유지합니다. 먼저 대상 테스트를 실행한 뒤 전체 Linux 프로세스, Android native, 공개 프로세스 스위트를 실행하세요. 모델을 실행하며 여덟 GKI 커널을 부팅하지 않습니다.[출시된 GKI 계약](android-gki-kernels.md)을 참조하세요.

`ProcessCPUClocksRetainIdentityAndIdleSeparation`, `ProcessCPUClocksKeepMissingObservationBoundaries`, `LinuxClock.ProcessCPUObservationsShareAliasesAndRemainFixedWhileIdle`: 여덟 고정 버전의 원시/Bionic 식별, PROF/VIRT/SCHED, 하위 32비트, 포인터 오류보다 앞선 대상 검증, 표본 누락, 별칭, 음수 CPU 시간 거부와 벽시계/CPU 유휴 분리를 확인합니다. `AndroidTimeTests.cpp`는 출력과 감시값을, 협력 syscall은 현재 비리더 TID를 확인합니다.

`ZeroTimeoutPollRetainsReadinessAndOrderedCopies`는 여덟 버전의 O0／O2 원시 호출에서 생존·음수·닫힌 설명자, 중복 개수, 인수 축소, 시간 제한／마스크 순서, 읽기 전용 0 timespec, 모든 메타데이터의 선행 반입 및 후속 오류에 유지되는 `revents`를 검증합니다. `ZeroTimeoutPollKeepsUnobservedBoundaries`는 미관측 커널, 한도, 마스크, 대기 및 준비 상태 경계를 유지합니다. Android의 `ReleasedGKIZeroTimeoutPollSharesRawAndBionicResults`는 여섯 패킹 프로필에서 공유 표와 errno 소유권을 확인합니다.

## 제한된 디렉터리 일괄 속성

bulk-attributes는 완전한 그룹, 이름/종류 집합, 미사용 바이트 보호, low32 FD, bitmap 워드, 네이티브 오류, dup 공유 진행, 독립 open, EOF와 0 rewind를 검사한다. 리터럴/미지원 모드는 가상 전용이다. 모델은 전체 stat와 무효화, NFD/255바이트 이름, 입출력 별칭, 전송/예산 실패, 이동/SWAP/삭제/재사용, 명시 권한도 검사한다. 필수 목록은 플랫폼별65개로 ARM64는195개, Intel은130개다. 로컬에서는 일치하는 ARM64 HVF만 검증했다. native5s, guest/Python5,000,000us/quantum1024, public10s는 그대로다.

## 범위가 제한된 Darwin 하드 링크

link는 마지막 심볼릭 링크 대상을 따라가며 linkat flags=0은 링크 객체, AT_SYMLINK_FOLLOW는 대상을 선택한다. low32 0/0x40만 허용하고 나머지 하위 비트는 입력 전에 EINVAL이다. 소스 조회와 디렉터리 EPERM이 대상 입력보다 먼저이며 기존 대상은 EEXIST다. 대상 수정 권한과 명시된 같은 마운트 영역이 필요하다. 초기 식별 별칭과 알려진 장치/모드/플래그 충돌은 미지원이다.

별칭은 항목 및 경로/NUL 비용만 추가하고 새 inode를 소비하지 않는다. 바이트, 속성 권한, 메타데이터 유효성과 매핑 임대는 공유 객체가 소유한다. 명시 정책이 링크 수와 ctime을 갱신하며 정책이 없으면 전체 stat는 미지다. 속성 변경은 stat를, 내용 변경은 속성 관찰을 무효화한다. 설명 및 마지막 매핑이 삭제 이름의 비용을 유지하며 교체는 즉시 해제 가능한 비용만 공제한다. 하위 트리는 정확한 식별과 부모로 이동하고 외부 별칭은 유지한다. 상대 심볼릭 대상은 선택 항목의 부모를 사용한다.

여러 이름을 가졌던 객체의 F_GETPATH/ATTR_CMN_NAME은 한 개 또는 0개가 남아도 미지원이다. APFS 캐시 모델을 일반화하지 않는다. bulk NAME은 실제 항목을 사용하며 같은 객체의 일반 rename/SWAP는 두 이름을 유지한다. EXCL 대소문자, O_SYMLINK, Intel HVF, 실제 iOS, ACL, 매핑 일관성/EOF 신호, dyld, Mach IPC, 스레드 및 전체 프레임워크는 별도 과제다. 이 계약 범위에서만 이전 제외를 확장한다.

```text
link(9), linkat(471), AT_SYMLINK_FOLLOW=0x40
DarwinFiles, FileEntry, LinkEntry, NameIdentity, Contents, LinkNode
LinkedNames, HadMultipleNames, DetachedNames
F_GETPATH, ATTR_CMN_NAME, getattrlist(220), fgetattrlist(228), getattrlistat(476)
getattrlistbulk(461), O_SYMLINK
hard-links
hard-links-values
hard-links-name-unsupported
hard-links-attributes-unsupported
HardLink*, HardLinksShareObjectsAndRetainExplicitNameBoundary
native5s / compile120s / drain1s / reap1s
guest/Python5,000,000us / quantum1024 / public10s
34 model cases / 20 guest cases / 20 public cases / 5 Python profiles
65 mandatory workloads per platform / ARM64 195 / Intel 130
```

bulk-attributes는 완전한 그룹, 이름/종류 집합, 미사용 바이트 보호, low32 FD, bitmap 워드, 네이티브 오류, dup 공유 진행, 독립 open, EOF와 0 rewind를 검사한다. 리터럴/미지원 모드는 가상 전용이다. 모델은 전체 stat와 무효화, NFD/255바이트 이름, 입출력 별칭, 전송/예산 실패, 이동/SWAP/삭제/재사용, 명시 권한도 검사한다. 필수 목록은 플랫폼별63개로 ARM64는189개, Intel은126개다. 로컬에서는 일치하는 ARM64 HVF만 검증했다. native5s, guest/Python5,000,000us/quantum1024, public10s는 그대로다.

`MaterializedRuntimePreservesOwnedObjectsOnNativeWindows`는 원본 모델 실행, 복원, 섹션 권한, 원본과 복원본의 Windows 네이티브 실행을 검사합니다. 힙 재할당·해제, 인코딩된 내부 포인터, FLS 콜백 재설정, 재귀 잠금, LastError, 가상 페이지 예약·커밋·보호를 포함합니다. `MaterializationRequiresKnownSupportedState`는 버전 누락과 동적 TLS를 거부하며 `RuntimeRestorationHasTheSameCAPIAndCLIContract`는 정확한 바이트와 보고서를 비교합니다. Linux 구성 검사와 Wine 관찰은 Windows 네이티브 수명 증거를 대체하지 않습니다.

`NeverDUnpackDriverTests`는 진입점, 커널 가져오기, 잔여 자원, ABI, 내보내기, 스케줄링, 요청 및 언로드, C API/CLI, PE 체크섬을 검증합니다. 필수 KVM/WHP 사례와 Windows ImageHlp 비교는 네이티브 커널 로드를 증명하지 않습니다. [UNPACK](unpack.md).

`NeverDKernelSnapshotTests`는 종결 메모리 오류와 지원하지 않는 명령 이후의 객체 진단 스냅샷을 검사합니다. 확정된 장치 및 디스패치 상태는 읽을 수 있지만 최초 오류는 유지되고 CPU 접근은 계속 금지됩니다. 손상된 소유 관계, 순환 장치 목록, 잘못된 드라이버 확장, 일부만 초기화된 디스패치 포인터는 계속 실패합니다. 네이티브 KVM/WHP 검증에는 해당 백엔드 사례가 필수입니다.

`KernelUnpackStateTests.cpp`는 풀 할당 계약, 독립적인 내용 사본, 해제된 객체의 수명, 누락된 메모리, 남은 의존성을 다루는 이식 가능한 사례 9개를 `NeverDKernelSnapshotTests`에 추가합니다. 종료 오류 사례도 살아 있는 풀을 캡처합니다. `UnpackDriver.StoppedViewOwnsLivePoolContentsAndContracts`는 세션 소멸 후의 공개 관찰 상태를 검증합니다. 이 사례들은 네이티브 드라이버 필수 게이트에 포함되며 네이티브 커널 복원을 인증하지는 않습니다.

쓰기 관찰 회귀 테스트는 다음 명령 전의 가시성, 쓰기 로그 없이 정확한 명령 계수, 관찰자 오류 전파를 검증합니다. 해당 KVM/WHP 백엔드에서는 legacy와 checked 계약 모두 필수입니다.

`UnpackDriver.CommittedWriteWatchesSuspendBeforeTheNextInstruction`; `UnpackDriver.CommittedWriteObserverFailuresRemainAPIErrors`.

## 불투명 상태 검사

`X86PreservedState.*`는 새 스칼라 형식, 정확한 별칭, 엄격한 초기화, 오래된 바이트/연산 구간/버전 거부를 검사한다. `OriginalBinaryUndefinedIndependence.*Opaque*`는 분기, 내부 호출, 완전한 간접 대상, 정확한 프로필, 독립 디코딩으로 계산한 메타데이터 예산의 정확/1 부족 경계를 다룬다. `BinaryLowIR*.*Opaque*`는 증인과 임의 미정의 선택, 여러 귀납 소스, 후반 순위/예산 실패, 실제 진입 스칼라 보존, LowIR이 같은 후속 소스 바이트 변경의 실행 해시 변경을 검사한다. `NativeUndefinedIndependence.*Opaque*`와 `NativeStackControl.*FreshMemoryCall*`는 그룹 내부, 절단점 전 경계, 오래된 기록, 스택 변경 전 대상 평가를 검사한다. `NeverDInterpreterLLVMRefinementTests`를 포함한 영향받는 메타데이터 사용자를 재빌드하고, sanitizer 및 컴파일한 결함 주입 결과는 일반 테스트와 별도로 보고한다.

`scripts/check_windows_nonlocal_finally.py`는 MSVC x86/x64 프로그램을 O0/O2 및 GS 활성·비활성 설정으로 컴파일하고 네이티브 실행합니다. 여섯 사례는 일반 호출과 예외 해제 중의 finally, 부모 함수로의 조건부 점프, 해제를 중단하는 return을 구분합니다. 반복 실행은 로컬 보호 영역과 x86 등록 체인을 검사하며, 정리 순서를 변경한 음성 대조군은 원래 기대값에서 거부되어야 합니다. Windows EH fixture 작업은 소스·이미지 해시, 컴파일러 출력, 링크 맵과 실행 관찰을 보존합니다. 해당 MSVC 환경에서 `--arch x86` 또는 `--arch x64`와 `--output`을 지정합니다. 이는 원본 런타임 기준이며 NeverD의 비지역 전이 지원을 입증하지 않습니다. 추가 네 사례는 부모 재개 직후 두 번째 예외를 발생시키며, 두 사례는 가드가 있는 호출자 카운터를 검사합니다. x86 체인은 각 호출 뒤와 재개 지점에서 확인합니다. 스키마 2가 필요하며 이전의 최종 체인 기록만으로는 부족합니다.

`scripts/check_windows_native_seh_resume.py`는 실험적인 Windows x64 LLVM/CRT 프로토콜을 O0/O2에서 별도로 검사합니다. `_local_unwind`의 물리 SP와 부모 재개 주소는 소스 프레임과 구분합니다. MASM은 보존 GPR 여덟 개, XMM6–XMM15, SP, 가드, 정상 호출 뒤의 연산과 비지역 경로의 연산 건너뛰기, 두 번째 예외를 검사합니다. 도구와 해시를 보존합니다. 성공은 NeverD 재구성 허가가 아니며 PE32, 이탈한 메모리 별칭, 임의 중첩, 두 C 경로는 미해결입니다. 네이티브 x64 MSVC에서 `--output`을 지정합니다. 워크플로 입력 `windows_eh_protocol_only`는 NeverD를 다시 빌드하지 않고 이 네이티브 실험을 실행하며 엔진 회귀 검증과는 별개입니다.

`scripts/check_windows_native_seh_bridge.py` 독립 고정 x64 프레임의 어셈블리가 재개 레이블과 unwind 정보를 소유하고 일반 ABI로 최적화 LLVM을 호출합니다. O0/O2마다 여덟 경로를 256회 실행하며 원시 예외 값, 실제 코드, 횟수 및 영구 오류를 검사하고 여섯 손상 반례를 실행합니다. 소스 해시, 최종 unwind/load-config 및 실제 CRT를 보존합니다. 메모리 권한, 임의 중첩, 동시 실행, EHCONT/CET 및 제품 재구성은 아직 증명하지 않았습니다.

`RegistrationTryLevel.EH4Publication*`와 `EH4CookieStoresMustOwnDistinctPrivateBytes`는 ADD/SUB 할당, 레지스터 저장, cookie PUSH 및 disp8/disp32 cookie 저장을 사용하는 PE32 EH4 직접 프레임을 검사합니다. 변경된 원본과 오프셋, 겹치는 cookie, 저장된 레지스터나 런타임 관리 영역을 덮어쓰는 접근은 거부하며, 공유 LowIR이 값과 수명을 독립적으로 검증합니다.

`PipelineOutcome.SourceEHRefusalsAgreeAcrossSingleAndShardedEmission`은 x86, x64, AArch64의 PE32, ELF, Mach-O에서 최적화 여부에 따른 소스 투영을 검사합니다. 단일 함수와 분할 LLVM 출력은 동일한 불완전한 네이티브 EH 계약을 명시적으로 유지하며 바이너리 재작성은 계속 이를 거부합니다.

`RegistrationCallNoReturn`은 변경된 명령 범위, 대상, 연산 범위, 조건부 호출 및 다른 아키텍처나 형식에서의 사용을 거부합니다. 정렬된 스택의 PE32 검사는 독립적으로 종료가 증명된 호출과 현재 증거로 제거해야 하는 일반 후속 간선을 모두 확인합니다. 메모리 효과 증거가 무효여도 이미 없는 일반 간선이 복원되지는 않습니다.

`SafeSEHReference.*`는 불변 SafeSEH 테이블 소속, 잘못되거나 모호한 저장 영역, 재배치, 다른 아키텍처와 형식, 분할 간 선언 순서를 검사합니다. `PipelineOutcome.NativeFinallyInputsRetainSourceLLVM`는 `NEVERD_NONLOCAL_FINALLY_INPUTS`로 네이티브 MSVC x86/x64, O0/O2, GS 및 소스 최적화 설정의 LLVM 조합 32개를 검사합니다. LLVM과 해석된 호출 시그니처를 검증하며 지원하지 않는 x86 네이티브 EH 재구성이 계속 거부되어야 합니다. Windows EH 전용 작업은 네이티브 fixture artifact를 내려받아 실행하며 입력 디렉터리가 없으면 테스트를 명시적으로 건너뜁니다.

`RegistrationPrologueSaves.*`와 `PipelineOptNone.*`는 소스 메모리 기록, 콜백 인수와 선택기 보호, 일반 코드 최적화를 검증합니다. 네이티브 MSVC 행렬은 x86 `/Od` (`/GS-`, `/GS`)의 `nonlocal_finally_return`을 독립 COFF 검증으로 확인합니다. `check_windows_finally_rewrite.py`는 두 강제 기준 주소와 두 패치 모드에서 원본/최적화 IR을 비교합니다. 관찰기 실행 24회, 호출 1536회, 체인과 스택 보호 및 음성 대조를 검사합니다. EXE를 DLL로 바꾸는 어댑터는 TLS 없는 입력의 헤더만 수정하고 원래 코드를 유지하며 외부 SEH 관찰기가 예외 검색을 제공합니다. 다른 MSVC 형태는 분석과 거부만 검사합니다.

`RegistrationEH4Wrapper.*`는 두 기준 주소, 가변 및 불변 런타임 데이터, MXCSR 분기, 모든 경로의 정의, 호출자 프레임 격리, 명령 및 저장소 중첩과 정확한 PE 재배치를 검사합니다. 두 MSVC 프로필에는 각각 독립 음성 대조가 있습니다.

`LocalUnwindInsideCheckedSEHHandlerCarriesTheParentFrame`은 인증된 Windows x64 SEH 처리기와 일반/예외 공유 진입의 로컬 해제 호출을 검사합니다. 반례에는 해제 할당 불일치, 불안정하거나 일부 폭의 SP, 독립 루트, 불완전한 입력, 누락되거나 위조된 예외 간선, 작업 한도 소진, 알 수 없는 스택 메모리, 외부 재배치 및 신뢰할 수 없는 런타임이 포함됩니다. LowIR 호출 증명과 모듈 증명서를 SSA 검증에 전달하며 일반 반환 연속 테스트는 별도 진입 규칙을 유지합니다.

`OrdinaryInternalReturnsRetainTheParentsReturnPC`와 `OrdinaryInternalWritesCanUseTheParentsPrivateAllocation`은 PE, ELF, Mach-O x64 및 ELF i386에서 부모 반환 주소 손상과 겹치지 않는 부모 지역 쓰기를 검사합니다. 피호출자 반환 주소 보존만으로 일반 호출을 허용할 수 없습니다.

`LLVMFrameSlotProof.RepeatedClosedQueriesDoNotRepeatProofWork`는 x86, x64, ARM, AArch64에서 반복된 긍정 및 부정 질의의 작업량을 제한합니다. 문맥 테스트는 바인딩 값, 진입 SP, 폭 및 예산 0의 거부를 유지하고, 임시 또는 재구축된 실행 가능 그래프와 함수 변경 후 이전 답을 폐기합니다.

`RegistrationState.LocalUnwindRetiresLevelsAfterCheckedFinallyEffects`는 경계 아래의 조기 중단, 센티널 종료, 요청 인덱스를 건너뛰는 부모 링크, 서로 다른 중단 단계의 병합도 검사합니다. 실제로 통과해야 하는 finally 본문이 없으면 계속 거부하며, 건너뛴 정리는 프레임 쓰기 효과를 제공하지 않습니다.

`RegistrationState.LocalUnwindRetiresLevelsAfterCheckedFinallyEffects`는 테이블 밖의 상수 상한, 부호 없는 값의 상위 절반과 -2도 검사합니다. 반복 없는 종료는 원래 단계와 프레임 메모리 사실을 유지하며, 동적 상한과 유효하지 않은 현재 단계는 계속 거부합니다.

`RegistrationState.MalformedSEHScopeGraphsPublishNoStateFacts`는 파싱 완료 후에도 잘못된 센티널, 순환, 전방/범위 밖 링크, 잘못된 초기 단계와 처리기/필터 역할을 검사합니다. 초기 활성 범위와 빈 테이블 대조 사례는 EH3/EH4의 유효한 센티널을 보존합니다. 포인터 폭을 넘는 처리기와 필터 주소도 사실을 공개하지 않고 거부합니다.

소스 등록 상태 솔버는 객체 대여, catch 객체 생성, local-finally 쓰기에 동일한 관리 영역 경계 검사를 적용합니다. `RegistrationState.SEHObjectBorrowsExcludeSavedStackAndExceptionPointers`와 `SEHObjectWritesCannotBorrowWholeOrPartialCookieCells`는 EH3/EH4의 SavedESP, 예외 포인터, cookie 슬롯에 대한 읽기, 쓰기 및 부분 겹침을 검사합니다. `RegistrationCallback.RealignedCatchObjectsCannotReplaceRuntimeAnchors`는 이후의 재로드에 의존하지 않고 저장된 진입 프레임을 보호합니다. 인접한 일반 객체는 계속 대여할 수 있습니다.

`RAMReservationTests.cpp`는 동일 값과 ABA 쓰기, 유지된 범위, 주소 재사용, 공유 매핑, 롤백, 취소, 오류 전에 커밋된 쓰기와 불투명 실행에서 공개 쓰기 증명을 검증합니다. `UnpackDriver.RelocationFactsRequireUninterruptedLoaderWrites`는 선호 주소, 낮은 주소와 커널 주소에서 소유된 로드 사실을 검사합니다. 바이트를 복원해도 출처 증명은 복원되지 않습니다. `DriverGuardExecution.SessionFixupsInvalidateOriginalLoaderFacts`는 활성 CFG 수정과 비활성 대체 포인터 유지를 구분합니다.

`UnpackDriver.SnapshotPreservesOnlyUnmodifiedLoaderRelocationFacts`는 PE 출력, 독립 DIR64 판독기, 모델 재배치와 다시 쓴 디버그 레코드 제외를 검사합니다. `UnpackDriver.SnapshotRelocationFactsBindSourceAndFormatWrites`는 입력·기준 주소·순서 불일치를 거부하고 바이트가 같아도 형식화 대체를 제외합니다. 이 검사는 진단 메타데이터를 검증하며 네이티브 복구를 인증하지 않습니다.

`OnlyCanonicalWaitPreservesLocalFinallyFrameEffects`는 아홉 intrinsic 형식, finally의 부모 프레임 쓰기 효과, 복원된 인자 ESP, registration 해제 및 예외 디스패치 진입점 보존을 검사합니다. 정규 FWAIT만 통과하며 나머지 여덟 잘못된 또는 다른 intrinsic 형식은 계속 거부됩니다.

`NeverDNativeFinallyInputTests`가 MSVC 입력 행렬을 별도로 담당합니다. 일반 `NeverDPipelineOutcomeTests`는 모든 CI 플랫폼에서 필수이며 선택적 네이티브 입력에 의존하지 않습니다. Windows EH 전용 작업은 검증된 이미지로 입력 대상을 빌드하고 실행합니다. macOS CI는 소스 교체용으로 Homebrew Clang 22를 명시적으로 선택하며 NeverD 빌드 컴파일러와 분리합니다. 지원하지 않는 스택 프로브 방식은 계속 거부합니다.

MSVC 단위 테스트 대상은 `/bigobj`를 사용하여 GoogleTest와 LLVM 템플릿 인스턴스의 많은 COFF 섹션을 지원합니다. 다른 컴파일러 설정은 변경되지 않습니다. 구성 검사는 생성된 컴파일 명령을 확인하고 네이티브 Windows CI가 컴파일과 실행을 검증합니다.

검사 모드의 이중 시프트 거부는 결과와 플래그가 정의되지 않을 때 마스크 적용 후 개수와 피연산자 너비를 보고합니다. `X64DoubleShift`는 형식화된 종료와 기존 오류 API가 이유를 유지하고 레지스터와 RAM을 변경하거나 메모리 관찰을 발생시키지 않는지 확인합니다. 드라이버 픽스처는 시나리오 전달 전에도 같은 이유가 유지되는지 확인합니다.

## 소스 및 네이티브 오브젝트 패치

현재 확장 목록은 `unittests/Inputs/source-patch-expansion.json`에 있습니다. CPU 행렬 283개, 배치 14개, 콜백 16개, 예외 계약 265개와 정확한 호스트별 C API 목록을 포함합니다. `scripts/qualify_source_patch_expansion.py`는 수정 없는 정확한 소스 커밋에서 전체 목록의 실패·건너뛰기 0을 요구합니다. `scripts/check_source_patch_expansion_runtime.py`는 네이티브 OS 로더로 콜백·의존성·결합 IR/객체를 별도 실행하며 호스트당 기능 84회, 예외 84회와 라이브러리·심볼 누락 대조 2개를 검사합니다. 실제 신구 공유 라이브러리, 부동소수점·스택 인자, 반복 원래 본문 호출, 정확히 한 번의 정리, 로더 메타데이터와 게시 해시를 확인합니다. CPU, 호환 계층, 네이티브 OS 프로세스 증거는 구분합니다.

선택한 여섯 네이티브 OS/ISA 작업은 실패·건너뛰기 없이 통과했습니다. GoogleTest 실행 3669회, 네이티브 프로세스 관측 1008회(기능 504회, C++ 예외 504회), 실제 로더 거부 12회, 이미지 96개, 게시 영수증 84개입니다.

| 호스트 | 소스 | Harness | CI 작업 | 테스트 | 관측 / 거부 |
|---|---|---|---|---|---|
| Linux x64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [197126208b6](https://github.com/gmh5225/test_mac_intel/commit/197126208b665bec0db5c6dc74278931300229af) | [116845056048](https://github.com/gmh5225/test_mac_intel/actions/runs/38861651227/job/116845056048) | 626 | 168 / 2 |
| Linux ARM64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [197126208b6](https://github.com/gmh5225/test_mac_intel/commit/197126208b665bec0db5c6dc74278931300229af) | [116845055863](https://github.com/gmh5225/test_mac_intel/actions/runs/38861651227/job/116845055863) | 600 | 168 / 2 |
| macOS Intel | [b7a180c7ac3](https://github.com/NeverSight/NeverD/commit/b7a180c7ac35fc2f05be3568a86104d42fc32800) | [cba0906a114](https://github.com/gmh5225/test_mac_intel/commit/cba0906a11461d6e29bbe68f9337515fe084b610) | [117185095063](https://github.com/gmh5225/test_mac_intel/actions/runs/38963782346/job/117185095063) | 624 | 168 / 2 |
| macOS ARM64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [f6311a611e0](https://github.com/gmh5225/test_mac_intel/commit/f6311a611e095bcffb7537c7ae3b40c826d1e2e1) | [116879179194](https://github.com/gmh5225/test_mac_intel/actions/runs/38872352550/job/116879179194) | 624 | 168 / 2 |
| Windows x64 | [76ce83e138d](https://github.com/NeverSight/NeverD/commit/76ce83e138de639b8d75206c78bd5ccbb9cfd8dd) | [a42b117681f](https://github.com/gmh5225/test_mac_intel/commit/a42b117681f81d922e09d98ccb1a1c4525055947) | [116908799030](https://github.com/gmh5225/test_mac_intel/actions/runs/38881414688/job/116908799030) | 598 | 168 / 2 |
| Windows ARM64 | [76ce83e138d](https://github.com/NeverSight/NeverD/commit/76ce83e138de639b8d75206c78bd5ccbb9cfd8dd) | [cba0906a114](https://github.com/gmh5225/test_mac_intel/commit/cba0906a11461d6e29bbe68f9337515fe084b610) | [117014878954](https://github.com/gmh5225/test_mac_intel/actions/runs/38913475295/job/117014878954) | 597 | 168 / 2 |

각 산출물은 아래 표의 정확한 소스와 harness 커밋만 검증합니다. 이후 dev 통합과 문서 커밋에는 별도의 로컬·문서 검사를 적용합니다. 과거 실패·취소 작업은 실패로 보존합니다. 과거의 보충 관측 216회, PE ARM32 및 구형 32비트 Apple CPU/호환 계층 결과는 새 기능의 네이티브 하드웨어나 C++ 예외 증거가 아닙니다.

Windows ARM64 검증은 고정 서브모듈과 검증된 LLVM-MinGW 도구 체인으로 실제 빌드한 네이티브 ARM64 Unicorn C DLL, MSVC 임포트 라이브러리, 명시적 CMake 대상 재정의를 사용합니다. 격리된 빌드 복사본은 비 SEH 점프 함수 쌍, 명령 캐시 동기화를 포함한 ARM64 페이지 커밋 콜백, Windows LLP64용 64비트 즉시값 마스크라는 세 호스트 수정을 인증합니다. 서브모듈 소스와 리비전은 그대로입니다. 이는 CPU 행렬의 테스트 호스트를 검증하며 기본 MSVC ARM64 JIT 지원을 입증하지 않습니다. 다섯 호스트 복구 검사는 패치 프로세스의 네이티브 실행 및 C++ 예외 증거와 별도로 기록합니다.

[source-patching.md](source-patching.md): `CPU` — source / IR / object, 283 checks.

`NeverDSourcePatchTests` · `NeverDSourcePatchMatrixTests` · `SourcePatchPE` · `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` · `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1`.

`sourcePatchTargetTriple`은 이미지에서 ARM 모드, ELF 부동소수점 ABI와 Mach-O CPU 하위 유형을 선택합니다. `COFFPatchObject`와 `MachOPatchObject`는 객체 자체 심볼, 보조／섹션 정의와 언와인드 기록으로 범위를 검증하며 MC ID를 만들지 않습니다. 형식별 설치기가 실제 테이블을 등록합니다. 154개 CPU 검사는 소스／IR／객체, 네 아키텍처, 세 형식, 상태, 부동소수점／스택 인수, 두 비영점 주소 변경을 요구합니다. 구형 32비트 Mach-O 컨테이너는 실제 컴파일러 코드를 유지하지만 OS 인증은 아닙니다.

[소스 및 네이티브 오브젝트 패치](source-patching.md)

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDSourcePatchMatrixTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDSourcePatchMatrixTests)$' \
  --output-on-failure --parallel 4
```

`OriginalBinaryUndefinedIndependence.KernelPackedFlags*`는 CPL0 IF 해제/설정과 CPL3 대조, profile 일치와 다이제스트 분리, TF/AC/IOPL 거부, 일반 관찰을 끈 뒤에도 필수인 최종 IF 의존성, 복원과 정확/한 연산 부족 예산을 검사합니다. `InterpreterMachineStateModel.GenerationRefusesUnsupportedOrMalformedInput`도 사용자 소스 ABI가 암묵적으로 선택되지 않음을 확인합니다. 운영 미정의 명령 admission 및 드라이버 복구 guards는 바뀌지 않습니다.

`NeverDX86X87IntegerLoadTests`는 원본 `FILD m16/m32/m64`를 Codegen, HighC, LLVMC의 default/NoOpt 및 C O0/O2와 비교합니다. binary80, 보호 바이트, 제어 워드, 정의된 C1을 모든 RC, 유효 PC, 예외 마스크에서 검사하며 모든 16비트 입력과 넓은 정수의 2의 거듭제곱 경계를 실행합니다. 순수 변환의 상태/패딩 보존, 대기/알 수 없는 예외, 정확한 메모리 범위, 잘못된 메타데이터 및 분기, 균형/불균형 루프, 알 수 없는 호출 뒤의 빈 슬롯 증명을 검사합니다. 함수 진입은 호출 규약이 정한 빈 레지스터 스택(슬롯 값은 정의되지 않음)에서 시작하며, 그 밖에서 알 수 없거나 사용 중인 목적지는 완전한 함수 게시를 거부합니다. 네이티브 oracle은 x64 GCC/Clang이 필요합니다. 전체 x87 TOP/태그/상태, 스택 오버플로 에뮬레이션, 네이티브 예외/메모리 오류 우선순위 또는 Linux/macOS/x86-32 네이티브 실행을 인증하지 않습니다. `NeverDLLVMCIntrinsicSemanticTests`는 64비트까지 스칼라 `llvm.abs`를 C O0/O2와 정의되지 않은 동작 트랩으로 실행하여 정의된 부호 있는 최솟값과 단일 평가를 검사합니다.

```sh
cmake --build build-release --target NeverDX86X87IntegerLoadTests NeverDLLVMCIntrinsicSemanticTests
ctest --test-dir build-release -L '^(NeverDX86X87IntegerLoadTests|NeverDLLVMCIntrinsicSemanticTests)$' --output-on-failure
```

검증된 KVM x64 실행은 `withExecutionOwner`로 전체 명령 루프를 전용 vCPU 스레드에 위임합니다. 명령 승인, RAM 트랜잭션, 훅과 예산은 루프가 관리하며 각 네이티브 실행의 제어와 예외 우선순위를 유지합니다. 호출자는 활성 실행을 감시하고 취소 완료를 확인한 뒤 반환합니다. CPU 훅은 전용 스레드에서 실행되므로 호출자의 스레드 로컬 상태에 의존할 수 없습니다. 독립 네이티브 실행의 완료 콜백은 기존 호출자에서 실행됩니다. `ExecutionOwnerKeepsAdmissionAndTransfersOnOneThread`과 `OwnedLoopDeadlineAcknowledgesAnActualNonExitingVCPU`가 소유권과 실제 취소를 검증하며, 이 변경은 복원 드라이버 인증이 아닙니다.

소스 patch Windows 워크플로는 `scripts/check_source_patch_pe_runtime.py`도 실행합니다. x86/x64/ARM64 원본 3개와 교체 결과 27개를 생성하고 아키텍처마다 프로세스 실행 30회를 관측합니다. x86/x64는 Windows x64, ARM64는 `windows-11-arm`에서 실행하며 커밋, PE 아키텍처, 파일 해시, 전체 사례가 일치해야 합니다. 이 C 프로파일은 ARM64 C++ 예외를 검증하지 않습니다. `NEVERD_TEST_MATRIX_NEVERC=/path/to/neverc`는 일반 NeverC를 선택합니다. 3389.1.5의 66개 검사는 x64/ARM64와 ELF, PE, Mach-O를 다루며 x86/ARM32는 지원하지 않습니다. 컴파일러를 자동으로 바꾸지 않습니다. PE 어댑터는 `-fno-autolink`를 사용하며 외부 `.drectve` 객체는 계속 거부합니다.

행렬은 컴파일된 객체와 외부 네이티브 객체의 `target` 기록을 독립적인 ABI 목록과 비교합니다. 잘못된 객체를 검사한 뒤에는 수정하지 않은 객체를 설치하고 실행하여 유효한 입력의 대조 결과도 확인해야 합니다.

선택적 `NeverCProfiles/*`는 여섯 x64/ARM64 프로필에서 C IR, C 객체, C hosted DynCode, 비인라인 헬퍼와 재귀, C++ 거부 등 30개를 확인합니다. `SourcePatch.NeverCRejectsCppBeforeStartingTheCompiler`는 NeverC 설치 없이 실행 전 거부를 검증합니다. `SourcePatchException.NeverC*`는 C 결과와 두 hosted C 프레임을 통과하는 예외 콜백을 실행하며 Clang C++ 예외는 별도로 검증합니다. Swift 레지스터 및 메모리 스칼라 변환은 두 최적화 수준에서 결과 비트와 MXCSR를 검사합니다. 모바일 파서는 C 백엔드의 정확한 반올림 pragma 접두사만 허용하며 조건부 선언과 변경된 지시문은 계속 거부합니다.

```sh
NEVERD_TEST_MATRIX_NEVERC=/path/to/neverc build-source-full/bin/NeverDSourcePatchMatrixTests --gtest_filter="NeverCProfiles/*"
```

네이티브 검증은 NeverC `182fd2c5dc`, 독립 원본 및 현재 NeverD 설치기를 사용합니다. `check_source_patch_hosted_pe_runtime.py`는 Windows 아키텍처마다 C IR/객체/hosted 결과와 두 C 프레임의 예외 전달을 36회 관측합니다. `check_source_patch_elf_runtime.py`는 Linux 아키텍처마다 C, hosted 전달과 아홉 Clang C++ 예외 시나리오를 120회 관측합니다. 영수증, 해시, 실제 호스트 아키텍처가 일치해야 하며 CI 호스트에서 NeverC 실행 파일을 실행했다는 뜻은 아닙니다. Linux x64와 ARM64에서 Clang IR, Clang 네이티브 객체, GCC 네이티브 객체 각각의 아홉 예외 시나리오를 검증합니다. NeverC는 계속 C 전용입니다.

이전 변환 프로필의 204회 관측은 과거 기록이며 현재 C 전용 계약의 근거가 아닙니다. 현재 세 NeverC 경로는 C를 사용하고 Clang C++ FH3는 별도로 검증합니다. macOS x64는 Rosetta 2를 사용하며 Unicorn/QEMU CPU 결과는 네이티브 OS와 언와인더 검증을 대신하지 않습니다.

`InterpreterSpecialization.HighAddress*` 및 `BinaryLowIRRefinement.HighAddress*`는 상위 주소, 겹치는 명령 범위, CALL 반환 바이트, 스택 복원, 레이블과 같은 값의 데이터, 잘못되거나 누락된 코드, 정확하거나 부족한 예산을 검사합니다. 독립 바이트 실행기와 반환 워드를 바꾼 음성 대조로 실행 값과 CFG 레이블을 구별합니다.


`NeverDRawEnvironmentRequirementTests`는 LowIR 복사, 정상 및 잘못된 형식, 엄격/비엄격 에뮬레이션, 기호 step/run, Low-to-Med 변환, 직접 C/LLVM 출력, 머신 상태 래퍼 및 재특수화를 검사합니다. 일반 성공 대조와 도달 불가능한 마커의 거부 사례로 정적 독립성, 정제 관계 양쪽, 원본 바이너리에서 후보로의 정제를 검증하며 거부 시 인증서를 발행하지 않아야 합니다.

`PEFixedImageTest.RawCode*`는 두 주소 영역의 외부 반환 함수, 실제 반환 주소, 전체 레지스터와 바이트 메모리, 미지의 가변 데이터, 전체 슬롯 읽기, 누락 코드, 이미지 배제, 잘못되거나 미사용인 선언, 정밀화, 명시적 별칭 계약 및 증거 변조를 검사합니다. 정확한 한도와 한 단위 부족 테스트에는 다수 매핑, 여러 바인딩과 종단 출구가 포함됩니다. `PipelineRefusesUnusedRawEnvironmentDomains`는 복원 전 소스 거부를 검사합니다.

`RawCodeNativeReturn*`은 두 물리적 반환 주소, 별칭이 가능한 틈, 버려지는 미증명 셀, 좁은 주소 거부, 전체 레지스터·메모리 효과 및 정확한 증명 예산을 검사합니다. `SymStorePreservation.Additional*`과 `SymStorePreservation.AbsentAdditional*`은 두 바이트 순서의 범위 합집합, 쓰기 후 메모리 세대, 없는 바이트, 잘못된 범위 및 예산 부족 시 상태 불변을 검사합니다.

`FrameOffsets.*Normalization*`은 정확한 항등식, 추가 입력, 루트 식별, 증인을 캐시하지 않는 도달 불가능 조건, 기본 동작, 구조 및 측정 비용, 호출 후 노드 한도 거부를 검사합니다. `FrameNormalizationPreservesStoresAndNativeReturns`와 `RawCodeFrameNormalization*`은 독립 바이트 판정기로 원래 메모리 효과와 실제 반환 주소, 해당되는 양쪽 바이트 순서, 정확하거나 부족한 연산 예산 및 영수증 변조를 확인합니다. `FrameNormalizationStrategyBindsIndependentProof`는 두 바이너리 증명 식별을 검사합니다.

`NormalizationRetryReusesOriginalTranslatedQuery` · `IncompleteNormalizationRetryNeverSuppliesCachedEvidence` · `NormalizationTheoremsNeverPopulateFiniteDomains`.

`NormalizationFeasibilityCachesExactTranslatedTheorems` · `NormalizationFeasibilityRejectsIncompleteAndUnrelatedProofs` · `NormalizationFeasibilityRetainsStorageAndWorkLimits`.

`MachineExitRetReadsAliasedBytesBeforePhysicalPop` · `MachineExitCallCapturesTargetBeforeAliasingPush` · `MachineExitJumpRetainsDynamicAndOriginalDirectTargets` · `MachineExitKeepsInternalCallsAndReturnProofs` · `MachineExitRequiresExactDomainBytesAndTransferKind` · `MachineExitIntegrityBudgetsAndOrdinaryConsumers` · `MachineExitProvesLiveInternalReturnCells`.

`ConstantAddressesReuseOnlyCompletedPredicateProof` · `ConstantPredicateReuseStillRequiresEachReadCertificate` · `ConstantPredicateReusePreservesInfeasibleControlEdges`.

`NormalizationChargesOnlyTheUncachedReadabilityPrefix` / `ReadabilityPrefixInspectionPreservesLazyAndCopiedCaches` 는 캐시된 이력을 다시 청구하지 않고, 추가된 넓은 상수는 계속 청구하며, 작업 및 노드 예산 부족은 거부하고, 복사된 가독성 캐시가 독립적으로 유지되는지 확인합니다.

## 네이티브 Lift 검증

`Lift native qualification` 워크플로는 이전에 검증하지 못한 108개 사례(실패 62개, 건너뜀 46개)를 담당합니다. 네이티브 Linux x86-64 실행기에 Clang 23 이상, GNU GCC, i386 개발 라이브러리를 설치하고 고정된 바이너리 코퍼스를 초기화합니다. `unittests/Inputs/lift-qualification.json`은 원래 테스트 식별자를 모두 유지합니다. `scripts/run_lift_qualification.py`는 누락, 중복, 비활성화, 건너뜀, 실패와 0이 아닌 프로세스 종료를 거부합니다. `qualification.json`은 개별 통과 결과, 소스 및 코퍼스 리비전, 컴파일러 버전과 바이너리 해시를 기록합니다.

이 구성은 i386/x86-64 네이티브 대조, x87 확장 정밀도와 두 최적화 수준에서 생성된 Swift SSE 결과·상태·마스크 해제 예외 검사를 실행합니다. AArch64 일치성 검사는 고정된 Rust 런타임의 실제 `.text`를 디코딩합니다. 다른 대상의 디코딩은 해당 대상의 네이티브 실행을 입증하지 않습니다. Windows/Linux x64/ARM64에는 별도 소스 패치 네이티브 프로세스 작업을, macOS에는 로컬 검증을 사용합니다.

```bash
python3 scripts/run_lift_qualification.py \
  --binary build-release/bin/NeverDLiftTests \
  --neverd build-release/bin/neverd \
  --output build-release/lift-qualification
```

네이티브 구성은 LLVM-C 넓은 정수 상수·저장 검사와 i386 합성 테이블의 네이티브 실행도 요구합니다. Swift 신호 관찰기는 독립적인 원시 저장 공간을 사용하며, 두 최적화 수준에서 미기록 정상 대조와 상태·결과의 조기 기록을 각각 검출하는 음성 대조를 검증합니다. 신호 처리기가 활성 Swift `inout` 변수를 읽으면 배타적 접근 오류가 발생하여 예외 관찰이 무효가 됩니다.

`NeverDFPParameterMaskTests`는 공통 ABI와 `FPParameterMask.*`를 실행하며 유효 바이트, 앞선 저장, 모호한 정의와 마스크되지 않은 반환 경로를 유지하고 완전히 지우거나 대체한 바이트만 제외합니다. D0 중간 전달, D16-D31 임시 레지스터와 FP 반환 합류의 두 경로를 검사합니다. `NeverDARM32ObjectImmediateTests`는 ARM32 호스트 C 차분 5개를 별도로 실행하고 Windows EH CI는 Clang 23과 다른 NEON zip/mask 형태도 Clang 18로 확인합니다. ABI 피연산자가 복구되지 않은 직접/간접 CALL은 명시적으로 준비한 FP 레지스터를 유지합니다.

네이티브 Linux x64 작업은 Clang IR, Clang 네이티브 객체, GCC 네이티브 객체의 세 C++ 예외 패치도 필수로 검증합니다. XML과 프로세스 종료 상태를 별도로 감사하며 실패나 건너뛰기는 검증 실패입니다. 이 C++ 입력에는 NeverC를 사용하지 않습니다.

네이티브 검증 작업은 x64 PLT/AArch64 지정자 범위 수정을 포함하는 고정 LLVM 포크를 소스에서 빌드합니다. r4 사전 빌드 패키지만으로는 Clang IR 예외 경로의 기능 검증을 완료할 수 없습니다.

## Darwin dylib 가져오기 오프셋

`StartupDylibAddendsPreserveDataAndTLSAliasing`은 +8/-4, TLS 포인터 변경, 새 프로세스의 초기 상태를 확인합니다. C, CLI, 실제 Python 통합이 모든 프로필을 검사합니다. 필수 목록은 프로필별101개 메서드와 일치하는 ARM64 사례303개이며 공통 네이티브 목록은82개입니다. 사용할 수 없는 하드웨어는 네이티브 실행으로 계산하지 않습니다.

[Darwin](../darwin-emulation.md#explicit-startup-dylibs-and-main-thread-tls)

## Darwin 일반 파일 전체 잠금 검증

`DarwinAdvisoryLockOptions`와 `DarwinAdvisoryLockTest`는 파일 전체 잠금을 다룹니다. 초기 객체와 예산, 두 페이지 크기, 동작 우선순위, 업그레이드/다운그레이드, FD/종류 순서, dup/fcntl/dup2 수명, 하드 링크, 이름 변경, 열려 있는 이름 없는 객체의 unlink, 생성 거부가 포함됩니다. 엄격한 C/CLI/Python과 SDK 없는 워크로드는 다섯 개 소프트웨어 구성과 세 개의 일치하는 HVF 구성에서 실행되며, 일치하는 ARM64 네이티브 237개 항목이 모두 통과해야 합니다. Intel 네이티브, 실제 iOS 기기, 외부 피어, 대기 수명 주기는 미검증입니다.


## Darwin 일반 파일 동기화 검증

`DarwinSynchronizationOptions`와 `DarwinSynchronizationTest`는 초기 권한, 공유 예산, 두 페이지 크기, 설명자 접근 모드, 없는 제공자와 빈 제공자, FD/종류 순서, dup/fcntl/dup2/재사용, 링크, 이름 변경, 열려 있는 이름 없는 객체의 unlink, 다시 만든 객체의 거부를 다룹니다. SDK 없는 워크로드와 C/CLI/Python은 다섯 개 소프트웨어 구성과 세 개의 ARM64 HVF 구성에서 실행되며, 일치하는 ARM64 249개 항목이 모두 통과해야 합니다. Intel, 실제 iOS 기기, 내구성, 완전한 취소, 비동기 대기는 미검증입니다.


## Darwin 일반 파일 데이터 동기화 검증

`DarwinDataSynchronizationOptions`와 `DarwinDataSynchronizationTest`는 초기 수락, 두 페이지 크기, FD/종류/제공자 순서, 없는/빈 환경, dup/fcntl/dup2/재사용, 재생성, 커밋된 쓰기/잘라내기 기록을 다룹니다. `DarwinSynchronizationTest.DataGrantCannotSupplyFileCompletionProvider`와 `FileGrantCannotSupplyDataCompletionProvider`는 어느 용도도 상대의 권한을 공급하지 못함을 보여 줍니다. 일치하는 ARM64 249개 항목이 모두 통과해야 합니다. Intel, 실제 iOS 기기, 내구성, 취소, 비동기 대기는 미검증입니다.


## Darwin 새 일반 파일 완료 검증

`DarwinCreatedSynchronizationOptions`와 `DarwinCreatedSynchronizationTest`는 정책 전제 조건, 독립된 용도와 기본값, 초기/생성 분리, 링크, 이름 변경, 열려 있는 삭제, 재생성, 재사용, 실패한 수락을 다룹니다. `CreatedRegularSynchronizationKeepsIndependentProvidersAndState`는 사용할 수 있는 일치하는 모든 ARM64 전송에서 필수이고, 프로세스 보고 사례는 `NeverDLinuxProcessTests`에서 실행되며, 기대값은 쓰기 후 `F_GETFL` 상태 전체를 보존합니다(65538, 기존 `FileWasWritten`(`0x10000`) 소유자에서 유래). Intel, 실제 iOS 기기, 내구성, 제공자/대기 수명 주기는 미검증입니다.


## Darwin 새 일반 파일 권고 잠금 검증

`DarwinCreatedAdvisoryLockOptions`와 `DarwinCreatedAdvisoryLockTest`는 정책 전제 조건, 독립된 기본값, 기존 `O_CREAT`, 초기 및 새로 만든 description의 지속 상태, `F_SETFL` 이력 왕복, 마지막 description의 해제를 다룹니다. `CreatedRegularAdvisoryLocksKeepProviderAndDescriptionStatus`는 사용할 수 있는 일치하는 ARM64 전송에서 필수이고, 엄격한 프로세스 테스트는 `NeverDLinuxProcessTests`에서 실행되며, `SymbolicDescriptorTruncateAndControlShareOnlyDescriptions`는 인식된 이력에 대한 `ENOTTY`(25)와 불투명 스트림에 대한 제로를 고정합니다. Intel, 실제 iOS 기기, 외부 피어, 대기/제공자 수명 주기는 미검증입니다.


## Darwin 새 일반 파일 속성 검증

새 일반 파일은 명시적 선언으로 모드 변경과 소유자 변경 권한을 각각 받습니다. 두 플래그의 기본값은 false이며 활성화하려면 완전한 생성 정책이 필요합니다. 기존 권한은 이름 재사용으로 이전되지 않습니다. 성공한 변경은 mutation_time을 가상 ctime으로 사용합니다. 소유자와 그룹을 변경하지 않는 요청도 제공자가 필요하며 모든 바이트를 보존합니다. 알 수 없는 메타데이터와 그룹 소속은 계속 미지원입니다.

`DarwinCreatedAttributeOptions`와 `DarwinCreatedAttributeTest`는 수락 사례 3개와, 4096/16384바이트 페이지 각각에 13개 사례를 등록합니다. 내용은 독립된 플래그와 초기 시간, 기존 `O_CREAT`, 대체, 모든 mode/owner 경로, 비활성 ID와 같은 값의 활성 ID, 알 수 없는 보안 정보나 그룹, 열려 있는 unlink, 실패한 수락, 무효화된 메타데이터입니다. `CreatedRegularAttributesKeepIndependentProvidersAndObjectState`는 사용할 수 있는 일치하는 ARM64 전송에서 필수이고, 엄격한 JSON은 `NeverDLinuxProcessTests`에서 실행되며, 일치하는 ARM64 252개 항목이 모두 통과해야 하고, 네이티브 타임스탬프는 가상 ctime의 리터럴 값이 아닙니다. Intel, 실제 iOS 기기, 전체 프레임워크, root 권한, 일반적인 DAC는 미검증입니다.


## Darwin 일반 파일 전체 동기화와 배리어 완료 검증

명시적인 전체 동기화와 배리어 동기화 제공자는 일반 파일 작업을 독립적으로 완료합니다. 기존 객체와 새 객체의 권한은 별개이며 생성 플래그는 기본적으로 false이고 true에는 완전한 생성 정책이 필요합니다. 완료는 모델의 모든 관측을 보존하고 사용하지 않는 인수를 무시합니다. 배리어는 마운트 승격이나 대체 처리 없이 직접 지원됩니다. 호스트 저장소를 플러시하거나 물리적 내구성을 입증하지 않습니다.

`DarwinFullSynchronizationOptions`와 `DarwinFullSynchronizationTest`는 수락 사례 3개와, 4096/16384바이트 페이지 및 명령 51/85에 걸친 매개변수화 사례 12개를 등록합니다. 내용은 기본값, 정책 전제 조건, 접근 모드, 캐리어, 잘못되었거나 닫힌 FD, 없는/빈/다른 용도의 권한, dup/fcntl/dup2/재사용, 링크, 이름 변경, 열려 있는 삭제, 재생성, 실패한 수락입니다. `FullAndBarrierSynchronizationKeepIndependentObjectState`는 사용할 수 있는 일치하는 각 ARM64 전송에서 필수이고, 일치하는 ARM64 255개 항목이 모두 통과해야 합니다. 네이티브 대조는 관측된 완료만 보여 줄 뿐 barrier 지원이나 내구성을 보여 주지 않습니다. 고갈된 가상 inode 수락은 추측한 `ENOSPC`(28)가 아니라 미지원입니다.


## 명시적 일반 파일 타임스탬프 변경

명시적인 시간 변경 제공자는 일반 파일을 독립적으로 승인합니다. 기존 객체와 성공적으로 새로 만든 일반 파일의 권한은 별개입니다. 생성 플래그는 기본 false이며 true에는 완전한 생성 정책이 필요합니다. NULL 요청은 별도로 선언한 현재 시간 샘플만 사용합니다. 요청 시간 저장 규칙과 고정 가상 ctime은 서로 다른 관측입니다. 호스트 시계나 파일 시스템을 읽지 않으며 전체 macOS/iOS 프레임워크 환경은 아직 미완성입니다.

`DarwinTimestampMutationOptions`와 `DarwinTimestampMutationTest`는 초기/생성 권한, 공유 카탈로그 한도, 명시적 요청과 `NULL` 요청, 포화, birth time 경계, 오류 순서, 유효 소유권과 그룹 권한, 가드가 있는 stat 레코드 전체, 하드 링크, 이름 변경, 열려 있는 unlink를 다룹니다. C++ 프로세스, 엄격한 JSON, C/CLI와 Python 메서드 하나가 다섯 개 소프트웨어 구성과 세 개의 필수 ARM64 HVF 구성을 다루며, 일치하는 모든 ARM64 항목이 통과해야 합니다. 네이티브 캡처는 해당 파일 시스템에서의 증거일 뿐 보편적인 저장 규칙이 아닙니다. Intel, 실제 iOS 기기, 일반적인 `setattr` 수명 주기는 미검증입니다.

## 명시적 파일 시스템 관측

명시적인 파일 시스템 스냅샷은 일반 파일과 디렉터리의 용량, 유형, 마운트 이름을 독립적으로 제공합니다. 0과 빈 이름도 유효하며 호스트 파일 시스템을 읽지 않습니다. 바인딩은 복제된 설명자, 이동, 삭제 후에도 열린 실제 객체에 유지되고 대체 이름은 이를 상속하지 않습니다. 새 일반 파일은 명시적인 생성 플래그와 완전한 생성 정책이 있을 때만 실제 부모의 바인딩된 스냅샷을 받습니다. 파일 환경 조회는 사용할 수 있지만 전체 macOS/iOS 프레임워크 환경은 아직 미완성입니다.

`DarwinFileSystemOptions`와 `DarwinFileSystemTest`는 정확한 넓은/부호 있는 필드, UTF-8/빈/최대 길이 이름, 가드가 있는 전체 레코드, 경로/FD/출력 순서, 효과 없는 부분 출력, 그룹 검색, root/특수/알 수 없는 조상, 암시적 디렉터리, 따라간 링크, dup/fcntl, 같은 ID의 비상속, 이름 변경, 열려 있는 unlink, 재사용, 명시적/기본/바인딩되지 않은 생성을 다룹니다. C++ 프로세스, 엄격한 JSON, C/CLI와 Python 메서드 하나가 공통 모드와 독립 가상 모드를 다섯 개 경량 구성에서 실행하며, 일치하는 ARM64 HVF 항목 세 개가 모두 필수입니다. Intel, 실제 iOS 기기, 기본적으로 치명적인 자식 프로세스 정리, 완전한 Apple 프레임워크는 미검증입니다.

`DarwinCreatedAttributesPublic.PreserveProvidersAcrossCAndCLI` 는 플랫폼 다섯 개를 별도로 등록하고 기존 사례별 30초 제한에서 C API/CLI 실행 180회를 모두 유지합니다. `DarwinCreatedRegularAttributesRejectMalformedProvidersBeforeLoading` 은 잘못된 입력 열 개를 유지합니다. 모바일 회귀는 원문 보존과 수정된 지시문 거부를 확인합니다. 스칼라, 호출/Blocks, Swift 복구의 열두 구성을 다시 컴파일하고 실행한 뒤 `test_mobile_ios_single_session.py` 를 실행합니다.

## 선언된 마운트 열거

선언된 마운트 목록은 순서가 있는 캐시와 명시적인 갱신 결과를 제공합니다. 각 프로세스는 자체 캐시를 유지하며 중복 기록을 보존하고 빈 목록과 알 수 없는 목록을 구분합니다. Apple 앱의 파일 시스템 조회가 추가되었지만 dyld, Mach IPC 및 전체 Objective-C/Swift와 Foundation/UIKit 환경은 아직 미완성입니다.

`DarwinMountEnumerationOptions`와 `DarwinMountEnumerationTest`는 두 페이지 크기, 공유 항목/바이트 예산, 중복 순서, 부호 있는 크기 캐리어와 상위 비트 크기 캐리어, 알 수 없는 테이블과 빈 테이블, `NULL` 및 짧은 출력, 플래그 우선순위, 부분 레코드, 늦게 발생하는 갱신 누락과 오류, 캐시 초기화, 독립된 `statfs`/`fstatfs` 관측을 다룹니다. 엄격한 JSON 테스트는 중첩된 두 스냅샷 파서에 모두 도달하며 별도의 64 KiB 엔벨로프를 유지합니다. 일치하는 ARM64 HVF 항목 세 개가 필수입니다. Intel 하드웨어, 실제 iOS 기기, 기본적으로 치명적인 자식 프로세스 정리, 전체 Apple 프레임워크는 미검증입니다.

## Swift 스칼라 명령 완성

복원된 x86_64 Swift는 레지스터 및 메모리 스칼라 ADD/SUB/MUL/DIV, 부호 있는 32/64비트 정수의 Float32/Float64 변환, Float32/Float64 양방향 변환과 VEX 형식을 지원합니다. 결과 비트와 전체 입력/출력 MXCSR를 함께 보존합니다. 패킹 연산, SQRT/MIN/MAX, FMA, 반올림 전용 연산과 근사 연산은 거부하며 완전한 macOS/iOS 프레임워크 환경은 아직 미완성입니다.

기존/일반 및 기존/VEX 혼합은 수치/상태 계약마다 헬퍼가 하나인지 확인합니다. 독립적인 원본 SSE 관측과 리터럴 값을 사용해 Onone/O에서 반올림, 고정 플래그, DAZ/FTZ, 비정규 수, 부호 있는 0, NaN과 모든 스칼라 변환 방향을 비교합니다. 마스크 해제 산술/변환 트랩은 네이티브 Linux x64 또는 Intel macOS와 변경되지 않은 결과/상태 감시값이 필요합니다. Rosetta가 예외를 마스킹하므로 ARM64 호스트에서는 명시적으로 건너뜁니다.

## 명시적 일반 디렉터리 모드

명시적인 mode provider가 일반 디렉터리와 파일을 지원합니다. 초기 디렉터리 권한과 새 디렉터리의 독립 설정은 이름 공간 변경 권한을 대신하지 않으며 자식 객체에 권한을 전달하지 않습니다. 전체 dyld, Mach IPC, Objective-C/Swift, Foundation/UIKit 환경과 iOS 실기기 검증은 아직 미완성입니다.

`DarwinModeTest`는 두 페이지 크기, 완전하고 독립된 stat 레코드, 바뀐 권한과 같은 권한, 엄격한 권한, 별칭 수락, 독립된 초기/생성 권한, 캐리어, 오류, 커서, 이동/교환, 이름 공간/mode 양쪽 순서를 다룹니다. `DirectoryModesPreserveIndependentObjectAndNamespaceState`는 사용할 수 있는 일치하는 ARM64 HVF 구성 세 개 모두에서 필수이고, 경량 소프트웨어 구성 다섯 개는 프로세스, C/CLI, Python을 통과합니다. 전체 Darwin 소유자는 서로 겹치지 않는 직렬 샤드의 합성으로 검증되며, 샤드로 나누지 않은 단일 타이밍 안정성 주장이 아닙니다. Intel 하드웨어, 실제 iOS 기기, 전체 Apple 프레임워크 환경은 미검증입니다.

## 명시적 일반 디렉터리 타임스탬프

명시적 디렉터리 시간 제공자는 독립적으로 허용된 초기 및 새 디렉터리의 utimes/futimes를 지원합니다. 이름 공간, 모드, 소유권 권한은 독립적으로 유지됩니다. 전체 Apple 런타임과 프레임워크, 실제 iOS 기기 검증은 아직 완료되지 않았습니다.

디렉터리 타임스탬프 사례는 두 페이지 크기, 가드가 있는 전체 리터럴 `stat` 레코드, 초기/생성 권한, 모든 시간/이름 공간 순서, 별칭, 소유자/비소유자 판정, 이동/교환, 열려 있는 삭제/재사용, 영구 무효화를 다룹니다. 경량 소프트웨어 구성 다섯 개와 일치하는 ARM64 HVF 구성 세 개 모두 통과하며, 전체 Darwin 소유자는 서로 겹치지 않는 직렬 샤드 네 개에 걸쳐 대조됩니다(샤드로 나누지 않은 타이밍 안정성 주장이 아닙니다). 실제 Intel/iOS 기기, 비소유자/특수 네이티브 보안, 전체 Apple 런타임은 미검증입니다.

## 명시적 일반 디렉터리 소유권

명시적 소유권 제공자는 독립적으로 허용된 초기 및 새 일반 디렉터리의 chown/fchown/fchownat를 지원합니다. 그룹 변경은 자식 생성에 쓰는 실제 부모 디렉터리 정보도 갱신합니다. 이름 공간, 모드, 시간 권한은 독립적으로 유지됩니다. 전체 Apple 런타임과 프레임워크, 실제 iOS 기기 검증은 아직 완료되지 않았습니다.

디렉터리 소유권 사례는 두 페이지 크기, 가드가 있는 전체 리터럴 `stat` 레코드, 독립된 초기/생성 권한, 3개 경로 전부와 3가지 자식 종류 전부에 대한 부모 그룹 상속, 별칭, 활성/비활성 ID, 그룹 정보 유무, 이동/교환, 열려 있는 삭제/재사용, 영구 무효화를 다룹니다. 소프트웨어 구성 다섯 개와 일치하는 ARM64 HVF 구성 세 개가 통과하며, 전체 Darwin 소유자는 서로 겹치지 않는 직렬 샤드 네 개에 걸쳐 대조하고 처음의 게스트 시간 제한 실패는 따로 재실행했으며, 이는 샤드로 나누지 않은 타이밍 안정성 주장이 아닙니다. 실제 Intel/iOS 기기, 비소유자/특수 네이티브 보안, 전체 Apple 런타임은 미검증입니다.

## 심볼릭 소유권 회귀 검증

`DarwinSymbolicOwnershipTestData.h`는 직접 작성한 144바이트 전체 `stat` 레코드(8바이트 가드 두 개 포함)를 제공하고, `DarwinOwnershipTests.cpp`는 정확한 초기/생성 권한, 자격 증명과 그룹, 설명자와 SEARCH의 오류 순서, 끊어진/순환 대상, 별칭/dup/이동/교환/열려 있는 unlink/재사용, 영구 무효화를 다룹니다. 엄격한 JSON 검사는 Boolean, 기본값, 생성 전제 조건을 유지합니다. `SymbolicOwnershipKeepsVnodeAndTargetGrantsSeparate`는 `scripts/NativeDarwinTests.def`를 통해 일치하는 모든 네이티브 플랫폼에서 필수입니다. 소프트웨어 구성 다섯 개 전부, 일치하는 ARM64 HVF 항목 세 개 전부, C/CLI/Python 경로를 실행합니다(건너뛰기는 네이티브 합격으로 치지 않습니다). Intel 하드웨어, 실제 iOS 기기, 전체 Apple 런타임은 미검증입니다.

## 새 디렉터리의 파일 시스템 스냅샷

독립적인 생성 플래그로 새 디렉터리를 실제 부모에 선언된 파일 시스템 스냅샷에 연결할 수 있습니다. 이동과 삭제 후에도 열린 설명자는 원래 연결을 유지합니다. 전체 Apple 런타임과 실제 iOS 검증은 아직 완료되지 않았습니다.

새 디렉터리 스냅샷 사례는 두 페이지 크기와 경로, 2200바이트 가드 리터럴 레코드, 독립된 플래그, 제로 스냅샷과 바인딩되지 않은 부모, 초기/심볼릭 제외, 이동/교환 뒤 부모 바인딩, 열려 있는 `rmdir`/이름 재사용, 실패했거나 inode가 고갈된 생성, 영구 무효화를 다루며, 소프트웨어 구성 다섯 개와 일치하는 ARM64 HVF 구성 세 개에서 실행됩니다. 네이티브 비교에서 제외하는 것은 동적 uint64 카운터 다섯 개뿐입니다. 전체 Darwin 소유자는 서로 겹치지 않는 직렬 샤드 네 개에 걸쳐 대조됩니다(샤드로 나누지 않은 타이밍 안정성 주장이 아닙니다). Apple 런타임/프레임워크, Intel 네이티브, 실제 iOS 기기는 미완료입니다.

## 심볼릭 vnode의 파일 시스템 스냅샷

명시적 파일 시스템 스냅샷은 대상이 없거나 순환하는 심볼릭 링크 설명자도 지원합니다. 경로 조회는 계속 대상을 따릅니다. 새 링크의 실제 부모 연결은 독립적인 플래그로 지정합니다. 전체 Apple 환경과 실제 iOS 검증은 아직 완료되지 않았습니다.

심볼릭 vnode 스냅샷은 두 페이지 크기와 경로 및 FD 두 경로를 사용합니다. 내용은 2200바이트 가드 리터럴 스냅샷 전체, ID가 같은 링크와 대상 선언, 알 수 없는/빈/제로 스냅샷, 끊어진/순환/UTF-8이 아닌 대상, 생성 플래그 조합 8가지 전부, 이동, 교환된 부모, 열려 있는 unlink, 대체, 정확한 예산입니다. 네이티브 비교는 동적 uint64 카운터 다섯 개만 가립니다. 소프트웨어 구성 다섯 개와 일치하는 ARM64 HVF 구성 세 개가 통과하며, 전체 Darwin 합성은 자기 자신에 대해서만 검증된 것이지 샤드로 나누지 않은 타이밍 안정성 주장이 아닙니다. Intel 네이티브, 실제 iOS 기기, 전체 Apple 런타임은 미검증입니다.

`LLVMCValues.NativeBlockAddressesCannotBecomeZeroConstants`는 전체 모듈과 선택 함수 출력에서 블록 주소 반환, 정수 변환, 주소 연산 및 중첩 테이블 초기화를 거부합니다. 32/64비트, 두 바이트 순서 및 ELF/COFF/Mach-O 설정을 검사합니다. 지원하지 않는 심볼 상수도 널 포인터로 바꾸지 않고 명시적으로 거부합니다. 이는 출력 거부 계약이며 이식 가능한 네이티브 재개의 구현은 아닙니다.

`X86_64_PipelineE2E.DecompileC_InteriorCodeAddressRefusesWithoutReplacingOutput` 두 최적화에서 전체 및 선택 함수의 CLI 거부와 기존 출력 보존을 검사합니다. 다른 원자 함수는 C 출력을 요구합니다. 주소 하위 비트 관찰은 미지원이며 LLVM 검증은 그 의미를 증명하지 않습니다.


### 명시적 물리 메모리 목록

`KernelPhysicalInventoryTests`는 바이트 단위, 종료 항목, 독립 할당, 부작용 없는 거부, 선언 복사, 캡처 의존성, 고정, 물리 식별, 부족을 검증합니다. `DriverPhysicalInventoryTests`는 엄격한 전송과 Unicorn/KVM/WHP의 기본/재배치 전체 수명, 동적 조회, 해제 후 읽기를 검사합니다. 미사용 선언 UNPACK 대조군도 거부를 유지합니다. 네이티브 백엔드마다 13개가 필수이며 로컬에서 불가능한 플랫폼 실행은 건너뜁니다.

### 명시적 커널 VA 섀도 상태 조회

`KernelVaShadowQueryTests`는 독립 플래그, 짧은/정확한/페이지 경계 출력, ULONG 절단, 두 대상, 중첩, 권한, 별칭, 객체, 문맥, IRQL 및 의존성을 검사합니다. `DriverVaShadowQueryTests`는 엄격한 전송과 Unicorn/KVM/WHP 재배치 수명 주기의 가져오기 및 동적 조회를 검사합니다. 미사용 선언도 UNPACK 복원을 거부합니다. 각 네이티브 백엔드에서 19개 항목이 필수이며 실행 불가능은 명시적으로 건너뜁니다. 기존 버전 조회 검사도 공통 버퍼 검증을 확인합니다.

## 통합 후 소스 패치 검증

Linux 네이티브 검증은 `HighSwiftEmitter` 전체도 실행하여 레지스터와 메모리 변환, legacy/VEX 헬퍼 공유, 원래 SSE와의 비교, 마스크되지 않은 예외를 확인합니다. 수정된 LLVM 소스를 빌드해야 합니다. r4는 i386 PIC의 GOT 기준 주소를 잘못 인코딩할 수 있으며, 이제 잘못된 변위가 있으면 패치 출력을 거부합니다. Linux/ELF 전용 `SessionCAPITest` 10개는 macOS와 Windows에서 명시적으로 건너뜁니다. 감사는 정확한 이름, 소유자 라벨, 원래 이유를 확인하며 Linux 네이티브 실행을 계속 요구하고 건너뛴 항목을 통과로 집계하지 않습니다. 호스트에서 컴파일한 no-return 테스트는 Mach-O 심볼 표기와 복원된 인자 폭을 고려합니다.

### 제한된 커널 호출자 문맥 캡처

`KernelContextCaptureTests`는 전체 바이트, 가드, 스택, 플래그, 별칭, 겹침, 객체, 권한, IRQL과 주입 실패를 검사합니다. `DriverContextCaptureTests`는 실시간 GPR/FPCW/MXCSR/XMM, 재배치 진입/요청/해제, 가져오기/동적 호출과 의존성을 검사합니다. 12개 레코드 바이트 비교에는 명시적 400000 명령 테스트 예산을 쓰며 초기 FPCW 외에 독립 collector가 값을 바꿉니다. 각 네이티브 backend의 17개가 필수이고 Linux의 WHP 불가 상태는 명시적으로 건너뜁니다. 기존 x64/ARM64 사용자 테스트도 유지합니다.

### 0을 가로지르는 기호 영역 좌표

`SymRegionWrap.*`는 두 바이트 순서, 상대 좌표 0을 가로지르는 전체 및 부분 접근, 순환하지 않는 입력 출처, 복사된 미지 상태 세대, 정확하거나 부족한 보존 예산, 절대／스칼라 범위 오버플로 거부를 검사합니다. `InterpreterSpecialization.NativeReturnCellProofKeepsStoreAcrossRelativeZero`는 기호 주소가 `base - 1` 형태를 유지하는지 확인하고, 독립적인 바이트 참조 실행으로 전체 STORE 효과, 네이티브 반환 주소 워드, 복원된 스택 상태를 검사합니다. 분리 증명이나 진입 정렬이 없으면 계속 거부해야 합니다.

### 순차 raw 실행의 비교 교환

`SymAtomicCmpxchg.*`와 `InterpreterSpecialization.AtomicCmpxchg*`는 전체 바이트 효과, 두 바이트 순서, 이전 값 출처, 입출력 별칭, 네이티브 반환 셀, 병합을 가로지르는 아핀 스필 무효화, 순서 지정 연산의 발생 유지, 엄격한 허용과 정확한/부족한 예산을 다룹니다. 독립 바이트 오라클은 순차 값 의미론만 모델링합니다. 소스 래핑 대조군은 초기화되고 구조적으로 유효한 그래프에 대해 순서 지정 메모리 경계의 거부를 요구합니다. 독립 LowIR 대조군은 완전한 sidecar도 결합하며 인증서가 없어야 합니다. 네이티브 바이너리 증명은 LOCK CMPXCHG의 아키텍처 미정의 출력 감사가 완전하지 않아 더 이른 단계에서 거부될 수 있습니다. raw 영수증 검사는 순서, 주소 공간과 새 값 피연산자를 결합합니다. 지원을 선언하기 전에 소유 테스트 모음을 실행해야 합니다. 테스트 정의만으로 실행 증거가 되지는 않습니다.

`InterpreterSpecialization.AtomicUpdates*`는 ADD/XCHG의 모든 스칼라 폭과 두 바이트 순서, 이전 값 출력 겹침, 네이티브 반환 범위, 값이 바뀌지 않는 연산 유지, 노드 간 이전·새 메모리 출처, 명시적 실행 영역 거부, 프레임 보존의 정확한 예산과 부족한 예산을 검사합니다. 전체 인터프리터 특수화, 조건부 저장, 원자 기호 테스트와 함께 실행합니다. 바이트 오라클은 순차 값만 모델링합니다.

`InterpreterSpecialization.WideIntegerConcat*`는 두 바이트 순서, 상하위 워드, 상수 입력, 겹치는 출력, 상위 워드 제어, 잘못된 형태, 정확한／부족한 예산, 알 수 없는 메모리 출처 보존을 검사합니다. 엄격히 디코딩한 `PSHUFD`의 256개 선택값과 동일／다른 목적지를 독립적인 더블워드 인덱스로 대조합니다. `BinaryLowIRRefinement.WideIntegerConcatCompletesOnlyRawRecovery`는 네이티브 증명과 두 소스 배치의 거부를 유지합니다.

`InterpreterSpecialization.Timestamp*`는 독립 값/상태 오라클로 전체 표본, 상위 절반 초기화, 독립/반복 읽기, 레지스터/플래그/메모리/세그먼트 기준 주소 보존, 정확한/부족한 예산, 잘못된 묶음과 알 수 없는 주소 출처를 검사합니다. `BinaryLowIRRefinement.TimestampCompletesOnlyRawRecovery`는 raw 완료와 네이티브 증명/소스 배치 거부를 확인합니다. 기존 `X86_64_Intrinsics` 시계 사례는 소스 출력과 단일 읽기의 전체 비트를 검사하며 `DriverTimestamp`는 Unicorn/KVM/WHP 공통 시계 정책, 상태 보존, 예산, 오버플로를 별도로 검사합니다. 플랫폼 건너뛰기는 해당 백엔드 실행을 입증하지 않습니다.

`KernelObjectTests.cpp`는 알려진 ID, 형식/권한/모드 실패, 핸들 정보, 출력 실패 시 참조 누수 방지, 언로드와 스택 재사용을 검사합니다. `DriverObjectTests.cpp`는 원본 `driver_objects.c`를 사용 가능한 Unicorn/KVM/WHP/HVF, Legacy/CheckedX64, 기본/재배치 주소 및 협력/17 명령 스케줄링에서 실행합니다. `NativeDriverTests.def`는 KVM/WHP 결과를 요구하며 누락과 건너뜀은 검증 공백입니다. ACL, 일반 프로세스 종료 또는 미구현 객체 형식은 입증하지 않습니다.

`KernelDataExportTests.cpp`는 ID, 가용성, thunk 용량, 읽기 전용/NX, 미선언 디버거 및 복구를 검사합니다. `DriverDataExportTests.cpp`는 원본 `driver_data.c`의 실제 DATA 가져오기를 사용하여 가용 백엔드, 두 계약과 기준 주소에서 실행, 언로드 및 쓰기/실행 거부를 검사합니다. 시나리오, C ABI, CLI와 Python은 불리언과 보고서 전달을 검증합니다. `NativeDriverTests.def`가 네이티브 결과를 요구하며 사용할 수 없는 백엔드는 검증 공백으로 남습니다.

`KernelNamespaceTests.cpp`는 형식, 상대 이름, 대소문자, 크기/복사 순서, 꼬리 바이트, 권한, 프로세스 범위, IRQL, 실패 출력 및 보유 중 삭제를 검증합니다. `DriverNamespaceTests.cpp`는 독립 `driver_namespace.c`를 가용 Unicorn/KVM/WHP/HVF, 두 계약과 로드 주소, 협력/17 명령 스케줄링으로 실행합니다. `NativeDriverTests.def`는 네이티브 결과를 요구합니다. 미가용 백엔드와 미지원 정보/보안 클래스는 여전히 검증 공백입니다.

`KernelRegistryTests.cpp`는 독립 열기, 형식 참조, 복제 핸들, 프로세스 범위, 일반 권한, 삭제 ID, 짧거나 홀수인 버퍼, 출력 별칭과 실패/용량 경계를 검사합니다. `DriverRegistryObjectTests.cpp`는 독자 작성한 `fixtures/driver_registry_objects.c`를 사용 가능한 백엔드, 두 계약과 두 베이스에서 협력형 및 17명령 스케줄링으로 실행합니다. 의도적인 포인터 누수로 언로드 거부를 확인하며 네이티브 수용에는 네 조합 모두가 필요합니다.

`KernelDeviceStackTests.cpp`는 현재 이웃, 빌린 결과와 보유한 결과, 입력 또는 이웃 장치의 삭제, 마지막 참조 해제, 잘못되거나 손상된 입력, 참조 추가 전 IRQL 거부를 검사합니다. 자체 `fixtures/driver_device_queries.c`는 `DriverDeviceQueryTests.cpp`를 통해 사용 가능한 백엔드, 두 계약과 로드 주소, 협력 및 17명령 선점 스케줄링에서 실행됩니다. detach/delete 후 저장 공간 유지와 의도적 참조 누수 시 언로드 거부를 검증하며 네 가지 네이티브 계약/주소 결과가 필수입니다.

KernelFileObjectTests와 KernelObjectTests는 형식 검사, 형식 불일치 시 출력 초기화, 일반 권한, 프로세스별·전체 핸들 수, 콜백 재열기 거부, 잘못된 경로 재시도, 요청자 종료, 반복 정리 및 대기 CLOSE를 확인합니다. KernelPnpRequestTests는 지연 CLEANUP의 하위 응답을, KernelFrameworkFileTests는 콜백 프로세스와 LOCK_CONTROL을 확인합니다. driver_file_objects.c의 포인터 수명 검증도 유지됩니다. 독자적인 driver_file_handles.c는 협력 실행과 17명령 스케줄링에서 동기·대기 CLEANUP과 CLOSE, 시스템 작업자 해제, 번호 재사용과 누수를 검증합니다. 실제 WDK driver_kmdf_file_handles.c는 시스템 정리, 호출자 문맥 복원 및 정리 콜백이 없는 경로를 검사합니다. NEVERD_KMDF_FILE_HANDLES_FIXTURE와 선택적 NEVERD_KMDF_FILE_HANDLES_CFG_FIXTURE를 설정합니다. DriverFileObjectTests는 가능한 백엔드, 두 계약과 주소를 사용하며 없는 WDK 산출물이나 백엔드는 명시적으로 건너뜁니다. 파일 시스템은 별도 검증이 필요합니다. 시나리오에서 시작한 KMDF CLEANUP/CLOSE는 호출 프로세스, 스레드와 PreviousMode를 유지합니다. F 모드는 다른 파일의 CLEANUP에서 보유 핸들을 닫고 반환 후 컨텍스트 복원을 확인합니다.

`KernelFileQueryTests.cpp`는 빌린/독립 패킷, 즉시/보류 공개, IOSB 별칭과 패딩, 작업자 완료, 수명, 로컬 클래스, 핸들 범위와 IRQL/APC 거부를 검증합니다. `KernelFileCreateTests.cpp`, `DriverFileSystemTests.cpp`는 여섯 메타데이터 클래스와 이름 경계를 검증합니다. driver_file_queries.c와 driver_filesystem_provider.c는 가능한 백엔드, 계약, 기준 주소와 협력/17명령 스케줄링에서 실행합니다. 실제 일반/CFG 이미지는 NEVERD_WDM_FILE_QUERIES_FIXTURE, NEVERD_WDM_FILE_QUERIES_CFG_FIXTURE, NEVERD_WDM_FILESYSTEM_FIXTURE, NEVERD_WDM_FILESYSTEM_CFG_FIXTURE를 사용합니다. C API/CLI/Python은 출처, 전체 바이트와 처리된 실패 상태를 확인합니다. 원본 커널의 제한된 생성 156건/완료 18건은 할당, 디스패치와 알림 경계를 명시하며 전체 파일 시스템이나 범용 APC를 입증하지 않습니다. 없는 하드웨어와 외부 이미지는 명시적으로 건너뜁니다.

`KernelIRPStack.ReadWriteCompletionPreservesStoredFilePosition`은 독립적인 64비트 위치로 동기／비동기 파일, 즉시／대기 완료, 성공／경고／오류 및 0／비0 길이를 확인합니다. 정식 일반／CFG `driver_wdm_stack.c` 픽스처는 READ, WRITE 및 정리 사이에서 위치를 다시 읽습니다.

프로세서 회귀는 출력 경계, NULL, 중첩 복원, 잘못된 IRQL 및 가져오기 식별을 확인합니다. 독자적인 `driver_processors.c`는 백엔드, 계약, 기준 주소, 스케줄링별로 진입점, 작업자, DPC를 실행합니다. 선택 항목 `NEVERD_WDM_PROCESSORS_FIXTURE`와 `NEVERD_WDM_PROCESSORS_CFG_FIXTURE`는 실제 WDK 일반/CFG 이미지의 인라인 호출과 동적 내보내기를 검증하며, 사용할 수 없는 백엔드는 명시적으로 건너뜁니다.

정수 변환 회귀 테스트는 전체 비트 너비, 지원 진수, 용량 경계, 잘못된 진수의 처리 순서, 출력 별칭과 종료 문자 오류를 검증합니다. 독자적인 `driver_int64_strings.c`는 진입점, 작업 항목, 언로드에서 가져오기와 동적 조회를 확인하고 높은 IRQL의 거부도 검증합니다. 선택적 `NEVERD_WDM_INT64_STRINGS_FIXTURE` 및 `NEVERD_WDM_INT64_STRINGS_CFG_FIXTURE`는 실제 WDK 일반/CFG 드라이버를 사용 가능한 백엔드, 계약, 로드 주소와 스케줄링에서 검증합니다.


`DriverFileSystemTests.cpp` / `KernelFileSystemTests.cpp` / `DriverFileSystemExecutionTests.cpp` / `DriverScenarioPublic` / `test_driver_filesystem_integration.py`: 선택적 `filesystem`은 DriverEntry 전에 세션 볼륨을 선언합니다. 생략은 가용성 미상, `[]`는 공급자 없음을 뜻하며 각 볼륨은 루트를 명시해야 합니다. 기존 노드는 `ZwOpenFile` 및 `ZwCreateFile`, `IoCreateFile`의 FILE_OPEN을 통해 실제 CREATE 요청으로 열 수 있습니다. 이름 조회, 게스트 필터, 공유, 핸들과 포인터 수명은 공통 소유자를 사용하며 호스트 파일을 읽지 않습니다. 생성, 덮어쓰기, 삭제, 메타데이터 조회, 데이터 I/O, 열거 및 제어는 아직 지원하지 않습니다. `NEVERD_WDM_FILESYSTEM_FIXTURE`, `NEVERD_WDM_FILESYSTEM_CFG_FIXTURE`, `NEVERD_TEST_DRIVER_FILESYSTEM_FIXTURE`, `NEVERD_TEST_LIBNEVERD`. `UnusedFileSystemDeclarationCannotAuthorizeRuntimeRecovery`: `configuration.filesystem`은 입력이며 최상위 `filesystem`은 독립 상태에 `device_object`와 노드 `end_of_file`을 추가합니다. 실행 또는 투영 검증 중지 후에도 상태는 남습니다. `devices`는 게스트 장치만 포함합니다. 언로드 후 세션 볼륨은 남을 수 있지만 게스트 참조, 핸들, 연결 및 IRP는 해제해야 합니다. `[]`를 포함한 선언은 복원되지 않은 의존성을 남기며 실행 가능한 UNPACK 복원을 막습니다. 구형 Unicorn은 중지 전 거부된 쓰기를 반영할 수 있으며 진단에 투영 오류가 남습니다.

`KernelFileCreateTests.cpp`는 패킷 유지, 공유 실패, 비동기 상대 루트 유지, 명시적 취소, 실패／별칭 출력 및 언로드를 검증합니다. `DriverFileSystemExecutionTests.cpp`는 양쪽 계약과 기준 주소, 사용 가능한 백엔드에서 원본 및 실제 WDK 일반／CFG 드라이버를 협력형과 명령 시계 스케줄링으로 실행합니다. C API／CLI／Python도 동일한 식별자를 유지합니다. 사용할 수 없는 백엔드는 건너뛰며 이벤트와 APC 탐침 경계는 전체 커널을 입증하지 않습니다.

`KernelFileTransfers`는 패킷 필드, 특수 오프셋, 추가 전용 핸들, 길이 0, 출력 별칭, 즉시·보류 상태, 작업자 알림, 공개 전 거부를 검사합니다. `OriginalBufferedNativeFileTransfers` / `GenuineWdkBufferedNativeFileTransfers`는 백엔드, 계약, 적재 주소, 스케줄링별로 가져오기 및 동적 해석 호출을 실행합니다. 실제 WDK 일반/CFG 이미지에는 `NEVERD_WDM_FILE_TRANSFERS_FIXTURE` / `NEVERD_WDM_FILE_TRANSFERS_CFG_FIXTURE`를 설정합니다. 사용할 수 없는 백엔드는 명시적으로 건너뜁니다.

CRT 회귀는 모든 바이트/UTF-16 단위, 인수 폭, 변경이 없는 읽기 전용 버퍼, 개수/용량, 잘림, NULL 순서, 순차 별칭, 부분 오류, 해제된 저장소와 탐색 한도를 확인합니다. 원본 `driver_crt_strings.c`와 실제 WDK `NEVERD_WDM_CRT_STRINGS_FIXTURE`/`NEVERD_WDM_CRT_STRINGS_CFG_FIXTURE`는 진입점, 작업자, 언로드에서 가져오기와 동적 조회를 passive/dispatch IRQL 및 두 스케줄링 방식으로 검증합니다. 네이티브 게이트는 두 계약과 적재 기준 주소를 요구하며 사용할 수 없는 백엔드는 명시적으로 건너뜁니다.

메모리 회귀는 전체 용량 지우기와 오류 시 보존, 0 길이, 전체 폭, 겹침, 페이징·해제·읽기 전용 저장소와 한도를 구분한다. 헤더 검사는 부호 없는 DOS 오프셋, 64비트 결과, 주소 경계, 서명만의 승인과 오류 순서를 검증한다. 독립 및 실제 WDK CRT 픽스처는 진입·작업자·언로드에서 가져오기와 동적 호출을 실행한다. 고정 WDK 헤더에 `RtlImageNtHeader` 선언이 없어 로컬 ABI 선언을 사용하지만 PE 형식과 가져오기 라이브러리는 실제 키트를 사용한다. 고정 WDK의 ntoskrnl.lib는 memcpy_s를 게스트 코드로 연결한다. 독립 픽스처는 직접 가져오기를 검증하고 두 픽스처 모두 동적 내보내기 호출을 검증한다.

`KernelFileTransfers`는 플러시 권한, 모든 장치 전송 방식의 버퍼 없는 패킷, 64비트 Information, 디스패치 반환 전 게시·해제, 작업자/보호 영역 알림 및 비동기/동시 요청 거부를 검증합니다. 기존 자체 및 실제 WDK 전송 픽스처도 사용자 IOSB와 아홉 완료 조건에서 가져오기 및 동적 조회 플러시 호출을 실행합니다.

`KernelFileTransfers`는 제어 패킷, ULONG 잘림, 길이 0 포인터, 읽기 전용 입력 복사, IOSB 별칭, 독립 입출력 한계, 지연 완료와 원래 스레드 알림을 검증합니다. 기존 원본 및 실제 WDK 전송 픽스처는 두 API의 가져오기와 동적 조회를 네 가지 버퍼 형태와 아홉 완료 모드로 실행합니다.

회귀 테스트는 출력 별칭, 좁은 인수, 홀수 길이, 설명자 재읽기, 순차 겹침, 할당 실패, NLS 거부, 부분 오류, 수명과 APC_LEVEL을 확인합니다. 시간 테스트는 기준점의 소수 초, ULONG 상한, 입력/출력 별칭을 확인합니다. 자체 및 실제 WDK CRT 드라이버가 진입점, 작업자, 언로드에서 정적/동적 호출을 실행하며 진입점에서는 APC_LEVEL도 검증합니다.

회귀 테스트는 ASCII와 NLS 독립 와이드 범위를 상위 비트와 조합해 전수 검사하고 확장 값 거부, 정확한 인수 수와 APC_LEVEL을 확인합니다. 자체 및 실제 WDK CRT는 진입점, 작업자, 언로드에서 세 정적/동적 호출을 검증합니다. WDK ctype.h의 wint_t는 16비트이며 기대값은 호스트 CRT에 의존하지 않습니다.

디버그 회귀는 세 진입점의 short 규칙, 게스트 경계 읽기, 단계별 버퍼, 내장 NUL, 해제되거나 페이징된 입력 및 IRQL을 검사합니다. 원본 및 실제 WDK CRT 픽스처는 진입, 작업자, 언로드에서 정적 및 동적 호출을 두 스케줄링 모드, 계약 및 로드 기준 주소로 실행합니다. 사용할 수 없는 백엔드는 명시적으로 건너뜁니다.

회귀는 유지되거나 만료된 스레드, 요청자/작업자/연결 컨텍스트, 모듈 경계와 구멍, 출력 너비, 수명, 권한, IRQL을 검사합니다. 원본 및 실제 WDK CRT 픽스처는 정적/동적 KernelMode 조회를, 파일 조회 픽스처는 UserMode 호출자도 검사합니다. 두 WDK 계열 모두 일반/CFG 이미지를 포함하며 누락된 두 선언은 실제 kit 타입의 로컬 ABI로 보완합니다. 사용할 수 없는 백엔드는 건너뜁니다.

레거시 MDL 검증에는 실제 WDK 정적·동적 호출, 프로세스에 연결된 작업자, 자체 이미지 별칭, 모드 축소, IRQL, 프로세스 전환, 만료된 설명자, 중복 시스템 매핑과 주입된 별칭 예산 소진이 포함됩니다. 커널 부족은 MDL을 보존하고 미지원 bugcheck를 보고하며 사용자 부족은 예외 처리할 수 있습니다. 원본 래퍼 탐침은 인수 전달과 반환 폭만 검증하고 주입된 매퍼는 검증하지 않습니다.

`KernelFileQueries.BaseDevice*`는 기본 장치와 두 필터 계층, 참조 유지, 확장 포인터 무시, 생성／정리／닫기 상태, 손상된 기록 및 IRQL을 검사합니다. 자체 및 실제 WDK 일반／CFG 파일 쿼리 픽스처는 기존 백엔드, 재배치, 스케줄링과 호출자 수명 조합에서 정적／동적 기본 쿼리를 실행합니다.

`KernelDevicePointer.*`는 참조 유지, 출력 겹침, 실패/정보 상태 열기, 대기 CREATE/CLEANUP 후 호출자와 APC 복원, 인수 폭, 공유, 출력 오류의 쓰기 순서, 진입 조건과 언로드를 검사합니다. 원본 및 실제 WDK 파일 시스템 픽스처에 즉시 완료, 작업 항목 CREATE/CLEANUP 완료, 언로드까지 참조 유지와 동적 조회를 추가합니다. `KernelFileSystemExecution.*OpensExistingFiles`는 두 스케줄링 방식, 계약과 로드 주소를 검사하며 사용할 수 없는 전송은 명시적으로 건너뜁니다.

`KernelMDLUserMapping.ProcessProbe*`는 인수 너비, 작업 정규화, IRQL, 살아 있는 프로세스 허용 조건, 검사 중 스레드 식별, 중첩 복원, 예외 후 재시도, 연결/복원 메모리 부족을 검사합니다. 실제 WDK 사용자 매핑 픽스처는 정적/동적 호출, 해제 후 실제 예외 처리기, 연결 상태의 같은 프로세스 호출, 공유 물리 페이지 및 완전한 잠금 해제를 실행합니다. 원본 래퍼와 종료 처리기 검사는 명시적으로 주입한 보조 호출 경계 사이의 제어 흐름만 입증하며 전체 커널 동작을 입증하지 않습니다.

`KernelObjects.FilterVersion*`는 정확한 인수 개수, 호출자와 무관한 결과 및 페이징 IRQL 경계를 검사합니다. 자체 및 실제 WDK CRT 픽스처는 진입점, 작업 스레드, 언로드에서 정적/동적 호출을 수행하며 진입점의 APC_LEVEL도 검사합니다. 원본 두 명령어 검사는 보조 함수를 주입하지 않고 전체 반환 레지스터와 데이터 메모리 부작용 없음을 확인합니다.

`KernelPhysicalRAM.AddressQueries*`와 `KernelMDLUserMapping.PhysicalQuery*`는 별칭, 주소 공간 식별, VA 재사용, 경계, 전체 폭 PFN, IRQL, 페이지 잠금 및 해제된 매핑을 검사합니다. 실제 WDK 사용자 매핑 픽스처는 정적·동적 `MmGetPhysicalAddress`를 MDL PFN과 비교하며, 읽기 전용 사용자 뷰, DPC 수준 시스템 뷰 및 이전 고정 별칭이 남은 재매핑을 실행합니다.

`KernelMDLUserMapping.PrimaryQuery*`는 정확한 할당 바이트, 같은 페이지의 인접 소유자, 전체 폭 주소, IRQL, 해제, 별칭, 매핑 교체, 읽기 보호 및 지원되지 않는 기본 매핑을 검사합니다. 실제 WDK 픽스처는 정적·동적 `MmGetVirtualForPhysical`, DPC 수준 시스템 뷰, 이전 고정 별칭이 남아 있는 사용자 VA 재매핑을 실행합니다.

`DriverKernelModel.StackQuery*` / `KernelMDLUserMapping.StackQuery*`는 활성화, 해제, 중첩 컨텍스트 복원, 전체 폭 경계, IRQL, 프로세스 연결, 출력 중복 및 High→Low 오류 쓰기 순서를 검사합니다. 자체 및 실제 WDK CRT 픽스처는 진입점, 작업자, 언로드에서 두 API를 정적·동적으로 호출하고 지역 변수 범위와 DISPATCH_LEVEL의 경계를 확인합니다.

`KernelMDLChain.CreateMdl*` 및 `KernelMDLUserMapping.CreateMdl*`는 인수 폭, 보존 바이트, 빈 범위와 순환, 풀 및 스택 수명, 잠금, 별칭, 해제 실패, 부분 재사용, IRP 거부와 IRQL을 검사합니다. 실제 WDK 픽스처는 정적·동적 생성, 소유 풀, 호출자 풀 내부 및 스택 기술자, 물리 동일성과 완전한 언로드를 실행합니다. 원본 탐침은 필드 쓰기, 풀 플래그 변환과 주입된 할당／해제 경계를 구분합니다.

`KernelMDLChain.AdvanceMdl*`과 `KernelMDLUserMapping.AdvanceMdl*`은 반복 페이지 이동, 꼬리, 끝 거절, 인수 폭, 전체 매핑, 정리 실패, 권한과 저장소/프로세스 수명을 검사합니다. 실제 WDK는 정적/동적 호출과 명시적 매핑 해제 및 자동 잠금 해제를 실행합니다. 원본 검사는 전체 진행, 복원 도우미, 매핑 종류/PTE 해제 경계를 주입한 래퍼를 구분하며 OS 페이지 데이터베이스 실행을 주장하지 않습니다.

## 기존 정렬 벡터 이동

`NeverDX86LegacyAlignedMoveTests`는 MOVDQA, MOVAPS, MOVAPD의 레지스터 보존과 메모리 접근 전 16바이트 정렬 검사를 확인합니다. 주소 폭에 따른 순환과 명시적 FS/GS 기준 주소도 포함합니다. 정렬되지 않은 접근은 대상 레지스터와 메모리를 보존해야 하며, 세그먼트 기준 주소가 없으면 거부합니다. 이 검증은 리프팅과 에뮬레이터에 해당합니다. 정확한 기호 복원은 유지된 정렬 조건을 별도로 증명해야 합니다.

```sh
cmake --build build-release --target NeverDX86LegacyAlignedMoveTests
ctest --test-dir build-release -L '^NeverDX86LegacyAlignedMoveTests$' --output-on-failure
```

`InterpreterSpecialization.Alignment*`와 `PEFixedImageTest.RawAlign*`는 독립적인 나머지 증명, 잘못된 입력, 정확한 예산, 원래 검사 보존 및 증명 기록 변조를 검사합니다. 레거시 이동 명령 감사는 정렬 검사를 포함한 전체 연산 범위를 연결하며 불투명한 기계 상태의 보존을 증명하지 않습니다.

```sh
cmake --build build-release --target NeverDInterpreterSpecializationTests NeverDPEFixedImageTests NeverDX86UndefinedEffectsTests
ctest --test-dir build-release -L "^(NeverDInterpreterSpecializationTests|NeverDPEFixedImageTests|NeverDX86UndefinedEffectsTests)$" --output-on-failure
```

`NeverDX86NativeStateAuditTests`는 표준 x64 REP MOVSQ와 레거시 LDMXCSR의 명령 바이트 및 디코더 세부 정보를 엄격히 검증합니다. 전체 연산 범위는 정의되지 않은 출력 증명 기록에 연결됩니다. 독립적인 전체 상태 및 순차 복사 오라클은 겹침, 0회 복사, 주소 형식, 누락 바이트, 예약 비트를 검사합니다. 실행에는 기존 횟수/방향, 메모리, 유효 MXCSR 마스크 및 값의 유효성 증명이 필요합니다. 이 감사는 부분 오류 후 재시작이나 불투명 상태 보존을 증명하지 않습니다.

```sh
cmake --build build-release --target NeverDX86NativeStateAuditTests
ctest --test-dir build-release -L "^NeverDX86NativeStateAuditTests$" --output-on-failure
```

`NeverDX86ScalarMoveAuditTests`는 원본 바이트와 완전한 디코더 세부 정보를 기준으로 레거시 MOVSS/MOVSD의 엄격한 허용 여부를 검사합니다. 독립적인 바이트 오라클은 레지스터 병합, 메모리 로드의 0 확장, 스칼라 저장, 모든 정렬 나머지, 16/32/64비트 주소 지정과 전체 레지스터·플래그·MXCSR 보존을 검증합니다. 메모리 바이트 누락이나 읽기 전용 메모리 저장은 아키텍처 출력을 확정해서는 안 됩니다. 문자열, VEX/EVEX, 세그먼트 및 잘못된 형식은 계속 거부하며 기록은 전체 연산 범위를 결속하지만 불투명 상태 보존 권한을 부여하지 않습니다.

```sh
cmake --build build-release --target NeverDX86ScalarMoveAuditTests NeverDX86LegacyAlignedMoveTests NeverDX86UndefinedEffectsTests
ctest --test-dir build-release -L "^(NeverDX86ScalarMoveAuditTests|NeverDX86LegacyAlignedMoveTests|NeverDX86UndefinedEffectsTests)$" --output-on-failure
```

`SymStorePreservation.Independent*`, `RepeatedRegionsFormAUnionAndChargeEveryScan`, `EmptyIndependentRegionsKeepOriginalWorkAccounting`, `ExecutorUsesIndependentRegionsForOnlyOneStore`는 한 번의 STORE로 독립적인 현재 루트 두세 개를 보존하는 동작, 두 바이트 순서, 상대 좌표 0을 지나는 부분 구간, 중첩 선언, 보호되지 않은 간격, 쓰기 이후 미지 값 세대를 검사합니다. 정확한 예산과 한 단위 부족한 예산으로 전체 비용을 확인하며, 없는 영역은 구체화하지 않아야 합니다. 잘못되거나 범위를 벗어난 참조, 좁거나 상수인 기준 주소, 빈 구간이나 역방향 구간, 실제 쓰기 자체의 기준 주소는 상태 변경 없이 거부합니다. 비어 있는 `AdditionalRegions`는 기존 단일 루트 및 `AdditionalRanges` 비용을 유지합니다. 실행기는 단일 이벤트, 같은 영역의 인접 바이트, 이후 일반 쓰기의 무효화를 검사합니다. `SymAtomicCmpxchg.IndependentRegionsShareTheWritePhaseAndItsBudget`는 비교 일치·불일치, 정확·부족 예산, 보호 루트 두 개, 이전 값 출력, 기존의 보수적 거부 경로를 검사합니다.

`NeverDSymConditionalStoreTests`는 절대·기호 메모리의 제한된 바이트 효과, 양쪽 바이트 순서, 겹침, 순환, 알 수 없는 세대와 정확한 예산을 검증한다. 실행기 검사는 STORE, 스칼라 원자 ADD/XCHG/CMPXCHG, 주소·값·출력 레지스터 겹침, Old의 지연 공개, 잘못된 형식과 거부 시 havoc을 포함한다. `SymStorePreservation`은 명시적인 프레임 보존 계약 및 정확한 예산과 한 단위 부족한 예산으로 같은 원자 쓰기 경로를 검증한다. 설명자 없는 일반 실행은 기존 동작을 유지하며 접근 권한이나 전체 프로그램 복구를 인증하지 않는다.

`NeverDSymConditionalStoreTests`는 증명된 보존과 선택한 조건부 영역을 함께 사용할 때의 부분 바이트 별칭, 미추적 영역의 미지 세대, 정확한 예산과 한 단위 부족한 예산, 잘못된 영역, 원자 연산 이전 값의 공개 또는 거부도 검사한다.


`AbsoluteMemoryFactsTests.inc`는 노드 간 절대 대상, 합류 충돌, 부분 중첩과 미지의 별칭 쓰기, 두 바이트 순서 및 연결 활성화/비활성화에서 스택 분리를 검사한다. 독립 바이트 실행기가 효과를 확인하며 제외 범위 누락과 예산 부족은 거부해야 한다. `SymStorePreservation.Absolute*`와 `SymState.AbsoluteProjections*`는 영역 공존, 높은 주소, 순수한 유한 투영, 미지 세대 및 원자적 거부를 검사한다. `NeverDInterpreterSpecializationTests`, `NeverDSymbolicIntegerIntrinsicTests`, `NeverDSymMemoryKnowledgeTests` 실행 후 네이티브 독립성과 LowIR 정제 모음을 실행한다.

절대 메모리 회귀 테스트는 제한된 연속 및 희소 배치, 전체 쓰기와 셀의 포함 관계, 프레임 및 제외 경계 양끝의 구체적인 별칭 반례를 다룹니다. 정렬 및 역순 범위 합집합은 같은 셀을 보존하고 간격을 폐기하며 보존 예산이 작업 단위 하나만큼 부족하면 상태를 변경하지 않아야 합니다.

## 유한 일반 RAM 읽기 회귀 테스트

`LowIRReadTrace.*`는 공유 입력, 양쪽 바이트 순서, 주소·폭·순서·횟수 변경, 모든 분기, 이전 프레임 쓰기와 부분 중첩, 미정의 값, 반복 읽기의 독립성, 정확하거나 부족한 예산 및 루프 거부를 검사합니다. `OriginalBinaryUndefinedIndependence.OrdinaryReadTracePreservesNativeMemoryInputs`는 원본 기계어 독립성, 기계어에서 LowIR로의 정제와 포인터 변경 거부를 검사합니다. `NeverDLowIRRefinementTests`, `NeverDLowIRUndefinedIndependenceTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDPEFixedImageTests`, `NeverDInterpreterSpecializationTests`를 실행합니다. 이 증명만으로 컴파일된 C나 구체적 CPU 백엔드를 인증하지는 않습니다.

## 네이티브 스칼라 질의 회귀 테스트

`NativeQueryTrace.*`는 독립 결과, 네 가지 0 확장, 인자·횟수·순서 변경, 미정의 인자, 일반 읽기 교차, 모든 분기, 보존 상태, 인코딩·세부 감사, 잘못된 묶음, 예산, 다이제스트, 정적·귀납 거부를 검사합니다. `NativeScalarQueryDescriptor.*`는 공통 기술 제한과 실제 기록의 결합을 검사합니다.

`NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDInterpreterSpecializationTests`, `NeverDLowIRRefinementTests`, `NeverDLowIRUndefinedIndependenceTests`, `NeverDX86NativeStateAuditTests`, `NeverDX86LegacyGSRecoveryTests`, `NeverDPEFixedImageTests`.

트랩 회귀는 CC, F1, CD 03의 정확한 유지, 위조 메타데이터 거부, 후속 경로 없는 영역 출구, 정확한 연산 예산과 부족한 예산을 검사합니다. 일반 공급자의 트랩은 같은 명령 또는 다음 명령의 RETURN으로 진행할 수 없습니다. 원본 증명은 UD2도 포함하며, 도달 불가능한 트랩의 Missing 감사를 유지하고 예외 종류, 바이트 또는 감사 불일치를 거부합니다. 도달 가능한 트랩은 원본 증명 및 일반 반환 후보에 대한 정제를 거부하게 합니다.

`NeverDInterpreterSpecializationTests`, `NeverDPEFixedImageTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDLowIRRefinementTests`.

`NativeStackControl.TrapExit*` · `InterpreterSpecialization.TrapIntrinsicsCannotFallThroughWithoutAnAuthenticatedExit` · `PEFixedImageTest.MachineTrapExitEndsRegionAtDeclaredTrap` · `PEFixedImageTest.UndeclaredTrapRemainsUnsupported` · `PEFixedImageTest.MachineTrapExitRejectsNonTrapInstruction` · `NativeUndefinedIndependence.UntakenTrapStillRequiresExactEvidence`.

`NativeStackControl.JumpExit*`는 직접·레지스터·메모리 대상, 역방향 및 비정렬 슬롯, 오래된 증거와 임시 값 중첩을 검사합니다. `InterpreterMachineRegionSourceTest.MemoryJumpExitsReadCurrentGuestSlots`는 선택된 값 및 fresh 미정의 값 모델 모두에서 HighC와 LLVMC를 O0/O2 및 UBSan으로 실행합니다. 전체 상태와 메모리, 슬롯 내용 변경, 앞선 별칭 쓰기를 검사합니다. 고정 주소 테스트에는 Linux x64가 필요하며 해당 PE 주소는 ASan 섀도 메모리 간극에 있습니다. `NeverDInterpreterSpecializationTests`와 `NeverDInterpreterMachineStateTests`를 실행하세요.

이 검사는 선언된 영역을 검증하며 예외 처리나 소스/native 동등성을 증명하지 않습니다.


`PEFixedImageTest.EntryObject*`, `InterpreterSpecialization.EntryObject*`, `FrameOffsets.DisjointRelativeRangesKeepEqualRootsAndBoundaryBytes`.

진입 객체 회귀는 기호 복사, 저장 슬롯과 슬롯 복사, 런타임 루프, 잃어버린 바인딩과 합류, 객체 별칭, 전체 넓은/원자/세그먼트 쓰기, 상대 경계, 잘못된 선언, 영수증 변조, 준비·연산 예산의 정확한 한계와 부족한 한계, 노드 예산 소진을 검사한다. 독립적인 바이트/레지스터 오라클이 유지된 효과를 확인한다. 담당 테스트와 raw 소비자 거부 테스트를 함께 실행한다. 이 검사는 전체 함수, 컴파일된 C 또는 일반 ABI 인증서를 제공하지 않는다.

`NeverDInterpreterSpecializationTests`, `NeverDPEFixedImageTests`, `NeverDRawEnvironmentRequirementTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDLowIRRefinementTests`.

`NeverDObjCSourceCallTests`의 `SourceFrameAnalysis.*`와 `NeverDCSourcePresentationTests`를 실행하여 바이트 출처, 경로 일치, 덮어쓰거나 이탈한 저장소, 불변 이미지 범위, 예산, 인코딩 및 메타데이터 경계를 확인합니다. `NeverDWorkerStackText`는 공개 x64/ARM64 PE 사례를 컴파일하고 알 수 없는 덮어쓰기를 포함하여 두 C 경로를 검증합니다. Clang과 lld-link가 필요하며 Windows 네이티브 실행은 별도로 검증해야 합니다.

검증된 포인터 호출 인수는 LLVM이 주소를 정수로 보관해도 같은 이미지 문자열 주석을 사용합니다. x86/x64/ARM64의 COFF, ELF, Mach-O에서 거부된 선언, 같은 숫자를 가진 정수, 동적 주소, 쓰기 가능한 저장소, 주석 비활성화와 이스케이프를 검사합니다. 인수는 원래 주소를 유지하며 초기 바이트 표시는 불변성을 증명하지 않습니다.

반환 형식 분석은 호출 ABI 복원과 같은 유한한 임포트 슬롯 증명을 사용하여 임포트 주소와 로드한 대상의 복사를 추적합니다. x86/x64/ARM32/ARM64의 COFF, ELF, Mach-O에서 숫자 충돌, 동적 주소, 순환, 세그먼트 재정의, void가 아닌 선언을 검사합니다.

<!-- i18n-section: desktop-gui-workflow -->
## Windows, Linux, macOS 데스크톱 검증

`NeverDGuiBytecode`는 드롭과 명령어 위치를, `NeverDWorkerScriptSession`과 `NeverDWorkerWebDocument`는 읽기를 검사합니다. `NeverDGuiNativeUi`의 `documentChatPreviewsAndRevealsTheSelectedLine`은 로컬 모의 응답으로 여섯 형식의 근거와 이동 버튼을 클릭합니다. `NeverDHarness.Handoff`는 파일 교체 후 이동 거부를 확인합니다.

`NeverDGuiBytecode`는 표시된 줄과 정확한 PC로의 이동, 명령어 사이의 빈 위치 거부, 탐색 기록도 확인합니다. 작업자 테스트는 필터링된 페이지, 유니코드 발췌문과 검색된 줄의 재확인을 다룹니다. `NeverDHarness.Appearance`의 `scriptSearchReadsTheExactSavedHit`는 키보드 탐색, 탭 전환, 저장된 결과로 돌아가기를 확인합니다.

`NeverDGuiController`에서 빠른 시작, 검토 탭 네 개와 놓기 순서를 확인합니다. 실제 작업 프로세스로 `reviewInputsShareTheDesktop`을 실행할 때 `NEVERD_REVIEW_CAPTURES`에 빈 디렉터리를 지정하면 다섯 가지 테마를 확인할 수 있습니다. 각 도구는 `NeverDGuiObjectInspector`, `NeverDGuiWebReview`, `NeverDGuiComparison`, `NeverDGuiLineage`로 확인합니다.

검토할 브랜치로 `BRANCH`를 바꾸고 `gh workflow run gui.yml --ref BRANCH`를 실행합니다. 두 옵션을 모두 끄면 테스트용 SDK로 전체 데스크톱 테스트를 실행합니다. 백그라운드 테스트가 띄운 시스템 대화 상자가 부동 창의 클릭을 가로채지 않도록 오프스크린 CTest 전에 네이티브 마우스 동작을 검증합니다. CTest 결과와 네이티브 도킹 로그를 모두 확인하세요. 창을 최대화해도 스크롤 막대의 트랙은 클릭에 반응하므로 크기를 조절하려면 같은 가장자리의 노출된 부분을 드래그합니다. `handoff_only`만 켜면 Windows, Linux, macOS에서 실제 엔진으로 인계 과정을 검증합니다.

이 저장소의 브랜치에서 `dev`로 보내는 PR에 [대상 경로](../../.github/workflows/harness-handoff-pr.yml) 변경이 포함되면 인계 테스트가 자동으로 요청됩니다. 요청 성공 여부만 보지 말고 PR의 최신 커밋에서 세 작업이 모두 통과했는지 확인하세요. 수동 실행 시에는 `handoff_head`를 비워 둡니다.

Linux의 두 네이티브 테스트에서는 `run_x11_desktop.py`가 Openbox의 `--startup` 신호와 X11 화면 관리 권한을 모두 확인합니다. Openbox가 식별 정보를 공개해도 첫 창을 처리할 준비가 아직 끝나지 않았을 수 있습니다.

첫 도킹 테스트에서는 워크벤치 창이 화면에 표시된 뒤에 패널을 분리합니다. 두 창이 모두 표시될 때까지의 제한 시간은 합계 30초입니다.

테스트 게이트웨이는 경로 구분자까지 등록 당시의 인수를 그대로 사용해 실행합니다. `NeverDGuiUnits`는 소유 프로세스가 저장된 페이지를 읽는 동안 탐색 완료 알림을 다시 보냅니다. 이 알림만으로 분석 복제본을 시작해서는 안 됩니다.

편집 결과에 현재 페이지가 즉시 포함되어야 하는 테스트에서는 처음 읽기 전에 `indexReady()`를 기다립니다. 색인 작성이 끝나면 이전에 읽은 페이지가 무효화될 수 있습니다. 폴더 선택기에서는 새 경로가 그려진 뒤 상위 폴더를 클릭하고 버튼 눌림과 이동한 위치를 모두 확인합니다.

`ChatReplayWorkspace`에서는 테스트 서버가 재시도 요청을 받은 뒤에 `retry.json`을 읽고, 비정상 종료를 재현할 때까지 응답을 보류합니다. Windows에서는 파일을 읽기 위해 열어 두면 예약된 재시도 기록을 교체하지 못할 수 있습니다.

`ChatReplayEnvelopes`에서는 테스트 서버가 응답의 일부를 보내기 전에 파일 메타데이터를 기록합니다. `conversation.json`이 변경된 후에만 파일을 열고, 생성 중인 응답과 초안(있는 경우)을 같은 스냅샷에서 확인합니다.

오프라인 채팅 검증에는 `ChatDiagnostics`(기본 채팅 및 공통 테스트)와 `ChatSideDiagnostics`(사이드 채팅)를 모두 실행합니다. 각 그룹은 세 프로토콜을 모두 다루며 두 그룹을 합치면 서로 다른 913개 사례입니다.

<!-- i18n-section: interactive-byte-patches -->
## 대화형 패치의 책임

`NeverDBytePatchTests`는 바이트 오버레이, 재배치 거부, PC 상대 어셈블리, PE 서명과 체크섬을 검사합니다. `NeverDWorkerPatch`는 미리 보기, 오래된 입력, 실행 취소와 다시 실행, 일괄 복원, 읽기 전용 복제본, 다시 열기, 독점 내보내기를 검사합니다.

`NeverDWorkerNativePatch`는 실제 SDK에서도 같은 동작을 검증합니다. `NeverDWorkerSourceBytePatch`는 Linux에서 소스 증명, 독립된 미리보기, 스택 프레임 심볼 및 네이티브 C 함수 교체를 검증합니다.

`NeverDGuiPatchKeys`는 `QWindow` 단축키 처리로 모든 두 번째 키, 로딩 중인 메뉴, 취소 및 편집기 입력을 검증합니다. `NeverDGuiNativePatchKeys`는 실제 SDK 바이트, Hex, 분리 창, 실행 취소·다시 실행·복원을 검증합니다. 같은 실행 파일을 X11에서 실행하면 네이티브 팝업 처리도 확인합니다.

```sh
cmake --build build-gui --target neverd-gui-patch-tests
ctest --test-dir build-gui -R 'NeverDGui(Native)?PatchKeys$' --output-on-failure
NEVERD_PATCH_NATIVE_WORKER="$PWD/build-gui/bin/neverd-worker" \
  python3 tools/neverd-gui/tests/run_wayland_docking.py \
  build-gui/bin/neverd-gui-patch-tests
ctest --test-dir build-release/unittests/patch --output-on-failure
ctest --test-dir build-gui -R 'NeverDWorker(Patch|NativePatch|SourceBytePatch)$' --output-on-failure
PYTHONPATH=pluginsdk/python NEVERD_TEST_LIBNEVERD="$PWD/build-release/bin/libneverd.so" \
  NEVERD_TEST_CLI="$PWD/build-release/bin/neverd" \
  python3 -m unittest discover -s pluginsdk/python/tests -p test_byte_patch_integration.py -v
QT_QPA_PLATFORM=offscreen build-gui/bin/neverd-gui-unit-tests patchShortcutsDoNotTakeHexRaysKeys patchMenuUsesEngineChoicesAndFixedKeys cancelledPatchMenuDiscardsItsPendingKey
QT_QPA_PLATFORM=offscreen NEVERD_PATCH_NATIVE_WORKER="$PWD/build-gui/bin/neverd-worker" \
  build-gui/bin/neverd-gui-tests nativePatchValueAndLargePreview
```

`NeverDSourceCallABITests`는 Windows ARM64 고정·가변 인자의 전달 위치, 폭, 레지스터 소진과 스택 오프셋을 검사한다. `NeverDWorkerCallSiteTypes`는 이름 있는 float, 레지스터·스택 double, 정수와 부동소수점 반환을 두 C 경로에서 독립된 C 함수와 O0/O2로 실행한다. 승격되지 않은 가변 인자와 불완전한 스택 쓰기는 거부하고 분석 스냅샷을 유지한다. Windows ARM64 네이티브 실행 검증은 아니다.

worker 회귀에는 레지스터와 스택에 나뉜 인자 18개, 부동소수점 반환값, 절반만 기록된 스택 인자의 거부도 포함한다.

`SourceCallABI`와 `CallRegisterConstant`는 만료된 임시 값, 불투명 효과, 바이트 범위, 호출 위치 모호성과 정확한 예산 경계를 검사한다. worker는 뺄셈으로 가변 인자 벡터 개수를 계산하는 호출자를 두 C 경로에서 실행한다.

`LowScalarConstant.SelfDifference*`는 알 수 없는 입력의 복구를 1~8바이트의 구체적인 바이트 패턴 실행과 비교하고 서로 다른 값, 메모리 피연산자 및 잘못된 형태를 거부합니다. `ConstantBranch.SelfDifferenceRecoversTheActualInstructionBoundary`는 ELF, COFF, Mach-O의 x86, x64, AArch64를 다룹니다. worker는 복구한 분기와 자기 뺄셈으로 얻은 System V 벡터 수를 HighC와 LLVMC의 O0/O2에서 실행합니다.

`X86CarryArithmeticFlags.SelfSubtract*`와 `APXSelfSubtract*`는 결과 비트, 산술 플래그와 보존된 레지스터 상태를 확인합니다. worker 스칼라 분기 테스트는 자기 뺄셈 및 비교 플래그 분기를 포함하여 네이티브 실행과 O0/O2 HighC/LLVMC를 비교합니다.

NeverSight LLVM fork의 `BinaryRewriteRelocationTest`는 x64 PLT, i386 GOT, Mach-O GOTPCREL 및 AArch64 PAGE/PAGEOFF의 최종 바이트를 확인합니다. NeverD 통합 빌드는 기록된 fork를 직접 컴파일합니다. 이 MC 검사는 네이티브 예외 실행을 검증하지 않습니다.

`MedCachedCallTarget.HighIRCallsTheCapturedValueAfterTheSlotChanges`는 레지스터 캡처와 비공개 스택 저장을 확인합니다. `I386CallContract.AStoreWiderThanASlotFillsEachSlotItCovers`는 Linux x86에서 서로 다른 두 스칼라 인수로 메모리 및 레지스터 대상의 HighC/LLVMC를 O0/O2로 실행합니다. Python ABI 목록과 GUI 소스 문자열 검사는 분석 섹션 인터페이스와 메시지를 포함합니다.

`NeverDSelfCompareFlagTests`는 x86, x64, ARM32, AArch64의 원본 함수와 재구성한 함수를 실행하여 비교합니다. 기본 기계어 경로, `NEVERD_SEMANTIC_HIGHC=1`, `NEVERD_SEMANTIC_LLVMC=1`을 각각 실행합니다. 자기 CMP/SUB의 플래그, 분기, 조건 값을 논리 테스트 및 시프트된 피연산자 대조군과 검증하고 기존 부호 있는 오버플로 회귀도 실행합니다.

자기 비교 행렬은 인수가 없는 동등 비교 및 뺄셈 오버플로 사례도 실행합니다. 입력 레지스터 값이 필요하지 않으므로 두 C 경로 모두 알 수 없는 상태의 트랩을 추가하면 안 됩니다.

HFA 임포트 슬롯 테스트는 엄격한 C 프로토타입을 컴파일하고 헤더 및 로컬 선언의 완전한 인수와 반환값을 실행 검증합니다. 두 C 경로 모두 float 및 double 구조체, 연속 호출, AArch64 실행을 다룹니다.

## 선택한 함수 선언 검사

`Win64CallContract.AddressOnlySymbolsDoNotInventCallableTypes`는 주소 출력을 정수, 포인터, 부동소수점, void 구현과 결합한다. `AddressOnlyCallbackConvertsToItsKnownParameterType`는 형식이 지정된 콜백을 실행한다. `SelectedWordCalleesKeepTheirPointerDeclarations` / `PipelineOutcome.OmittedPointerDeclarationsStayInSourceModules`는 개별 선택과 전체 단위 및 콜드·웜 캐시를 비교한다. x64/ARM64 PE, ELF, Mach-O 모델이 생성한 C를 호스트에서 O0/O2와 UBSan으로 실행한다. 모든 대상의 네이티브 실행을 검증한 것은 아니다. 경계 변경 후 호출 계약, 포인터 투영, 소스 ABI 및 피호출 함수 캐시 검사를 실행한다.

메모리 사후 조건을 변경할 때는 보존 값, 조건부 결과, 새로운 미지 상태, 호출 전 대상 및 잘못된 입력 거부를 확인하는 `NeverDSymbolicCallEffectTests`, `NeverDSymbolicIntegerIntrinsicTests`, `NeverDSymMemoryKnowledgeTests`를 함께 실행합니다.

`NeverDSymbolicCallEffectTests`는 양쪽 분기, 이전 호출 효과, 반복 호출 및 경로 병합 후의 전체 조건이 제공자에게 전달되는지도 검사합니다. 모순된 효과는 후속 연산과 제공자 호출을 중단합니다. 이는 솔버 없이 수행하는 탐색 회귀 검사이며 외부 API 계약 검증은 아닙니다.

`MemoryAdditionReturnsItsSnapshotThroughBothRoutes`와 교환 대조 검사는 O0/O2 및 UBSan에서 두 C 경로를 실행하여 x64의 네 폭, 비정렬 주소, 이전 값과 인접 바이트를 확인합니다. `LLVMCIntrinsicSemantics.NativeAddition*` / `NativeExchange*`는 원래 LLVM IR도 실행하고 미사용 결과의 쓰기를 보존하며 변경된 어셈블리 계약을 거부합니다. FS/GS는 호스트 TLS 접근 없이 컴파일만 합니다. 실행에는 x64 호스트가 필요하며 경합이나 하드웨어 오류를 인증하지 않습니다.

`X86LegacyAtomic.LockedArithmetic*`는 x86/x64 너비, 독립 산술 플래그, 원본 레지스터와 캐리 보존, 부호 있는 즉시 값, 비정렬 인접 바이트, 읽기 전용·잘린 매핑, FS/GS 및 잠금 없는 대조군을 검사합니다. 지원하지 않는 잠금 연산은 일반 저장을 게시할 수 없습니다. `InterpreterLLVMRefinement.RawAtomicsStopBeforeLLVMProof`는 네 가지 잠금 산술의 특화와 순서 메모리 증명 거부를 확인합니다.

`X86LegacyAtomic.NeutralLogic*`는 각 너비와 FS/GS에서 메모리, 정의된 플래그와 DF를 보존하고 쓰기 거부, 불완전한 접근, 다른 즉시 값과 HLE를 검사합니다. `NeverDX86NeutralAtomicSourceTests`는 x64 호스트에서 COFF/ELF/MachO의 두 C 경로를 O0/O2 및 UBSan으로 실행하며 상위 비트와 여덟 바이트 오프셋을 다룹니다. 선언 타입 변경에는 `NeverDHighControlFlowTests`와 `NeverDHighCIntegerWidthTests`도 실행합니다.

## 스칼라 분기 검증

`NeverDConstantBranchTests`는 x86/x64/ARM64 및 PE, ELF, Mach-O에서 직접 선행 간선, 모든 경로가 일치하는 합류, 불변 읽기를 검사합니다. 증명되지 않은 후보, 미정의 입력, 호출에 의한 값 손실, 독립 진입점은 동적 분기로 남습니다. `NeverDConstantBranchSourceTests`는 최적화 활성/비활성, O0/O2 및 UBSan으로 x64/ARM64의 두 C 경로를 컴파일하고 실행합니다. 순수 정수 함수 본문에는 호스트 표준 헤더를 사용하며, 이는 네이티브 ARM64나 Windows 드라이버 검증이 아닙니다. worker의 독립 ELF x64 기계어 대조는 콜드 탐색, 참조, 건너뛴 E9 바이트도 확인합니다.

먼저 현재 기본 블록만으로 증명할 수 있는 대상을 검사하여 무관한 선행 경로가 작업 예산을 소모하지 않도록 합니다. 긴 선행 경로 회귀 테스트도 이 경계를 검증합니다.

MedIR 상수 전파와 복사 전파는 `canPropagateConstantToOperand`를 공유합니다. 계산된 간접 호출 대상은 SSA 값으로 유지하며, 상수가 된 비트를 포인터 저장 주소로 해석하지 않습니다. 직접 호출과 일반 인수는 계속 접습니다. `NeverDImageAnalysisBoundaryTests`는 x86/x64/ARM32/ARM64 변환을, `NeverDIndirectCallValueSourceTests`는 세 네이티브 형식에서 x64/ARM64의 두 C 경로를 검증합니다. 원본 이미지 뷰는 구문과 불필요한 메모리 읽기가 없는지 확인하며, 이미지 제공자 없이 실행하지 않습니다.

`NeverDReadOnlyProtectionSourceTests`는 PE, ELF, Mach-O의 x64/ARM64 입력을 HighC와 LLVM C로 생성하고 호스트 Clang의 O0/O2 및 UBSan으로 전역 변수 읽기와 쓰기를 실행한다. 두 파이프라인 최적화 모드와 오해를 유발하는 상수 섹션 이름을 포함한다. `NeverDReadOnlyBytesTests`는 매핑 권한, 완전한 RELRO 범위와 잘못된 범위를 검사하며 포인터 경계 모음은 동일 ELF를 relro와 norelro로 링크한다. 재구성 C의 호스트 실행은 네이티브 ARM64나 Windows 커널 실행 검증이 아니다.

`RelroKeepsPartialPagesAndStaticStartupWritable`는 x86, x64, ARM, ARM64의 페이지 경계와 명시적인 로더 보장을 검사합니다. 네이티브 포인터 테스트는 독립적인 Linux x64 부분 RELRO 및 로더 없는 정적 예제를 실행하여 전역 변수 쓰기 후 읽기를 검증합니다. `NeverDDataSymbolBindingTests`는 전체 포인터 보호와 두 C 경로를 검사합니다. 실제 ARM 페이지 구성의 인증을 의미하지는 않습니다.

`NeverDLowScalarConstantTests`와 `NeverDIndirectCallValueSourceTests`는 블록 간 호출과 거부 조건을 두 C 경로의 실행으로 확인합니다. `NeverDLLVMCSourcePointerTests`는 포인터, 콜백, 별칭과 외부 선언을 O0/O2 및 UBSan으로 실행합니다. 네이티브 경계 테스트는 공개 MinGW 예제를 컴파일하고 MSVCRT/UCRT 배치 불일치를 거부합니다. 커널 또는 ARM64 네이티브 실행 인증은 아닙니다.

`X86RepState.ImageCopiesRetainEveryAccessedByte`는 x64 COFF, ELF, Mach-O에서 양방향 복사와 같은 저장소를 채운 뒤 복사하는 경우를 검증합니다. 두 C 경로를 O0/O2 및 UBSan으로 컴파일하고 실행하며, 독립적으로 계산한 결과로 복사한 모든 바이트를 확인합니다. x64가 아닌 호스트에서는 실행 검사를 명시적으로 건너뜁니다.

`NeverDFiniteScalarBranchTests`는 x86/x64/AArch64와 COFF/ELF/Mach-O의 테이블 없는 산술 분기, 희소 마스크, 모듈러 연산, 부분 쓰기, 값 손실, 임시값 수명, 예산, 외부 진입점과 새 간선을 검사합니다. `NeverDFiniteScalarBranchSourceTests`는 최적화 켜기/끄기, O0/O2, UBSan에서 두 C 경로의 모든 사례를 실행하고 동시에 저장되는 코드 포인터의 정체성과 SSA 생략 시 거부를 확인합니다.

`NeverDCalleeSourceCLI`는 독립적으로 인코딩한 x64 PE/ELF 호출 체인을 실제 CLI로 검사합니다. 주소/이름 선택, 전이적 정의, 무관한 함수 제외, 단일 함수 출력, 깊이 한계와 초과, 순환, 루트/피호출 함수 거부를 다룹니다. 호출 폐쇄 실패 시 기존 출력을 보존합니다. 완전한 세 함수 C 단위를 O0/O2로 컴파일하고 실행해 독립적인 예상 결과를 확인합니다. 재귀 사례는 검사만 합니다. 언와인드 메타데이터나 심볼 없이 NOP 패딩으로 구분된 직접 호출 리프 함수와, 함수 검색 완료 후 숫자 주소로 해당 리프를 선택하는 경우도 검사합니다.

반복 이미지 접근 회귀는 같은 데이터 영역의 무관한 함수 포인터 재배치, 이미지 목적지, 주소처럼 보이는 정수 채움 값, 완료된 소스 변위와 갱신된 두 레지스터를 통한 후속 읽기도 검사한다. `ConstantAddressFactsExcludeUnprovedAndNonAddressResults`는 x86/x64에서 동적 입력, 세그먼트, 축소 폭, 잘못된 인터페이스 및 주소가 아닌 출력을 배제한다. `ZeroCountAndOffsetFormsKeepTheirNumericInputs`는 입력 유지를 검사하며 자연 폭의 횟수 0 사례만 호스트에서 실행한다. 전체 범위 검사는 잘린 매핑과 횟수 오버플로를 거부한다. 설치된 LLVM에 해당 네이티브 intrinsic이 없으면 관련 검사는 명시적으로 건너뛴다.

## 반환 슬롯의 중립 원자 연산

`NeverDMedPrologueSavesTests`는 폭, 오프셋, 사용 중인 값, 플래그/PHI 읽기, 본문 변경 후 증거 무효화를 검사합니다. `NeverDPipelineOutcomeTests`는 기계 및 패치 요청의 분리를 검사합니다. `NeverDX86NeutralAtomicSourceTests`는 독립적으로 작성한 원본 명령과 COFF/ELF/MachO의 두 C 경로를 비교하며, 조정된 스택 포인터도 O0/O2 및 UBSan으로 실행합니다. 실행 대조에는 Linux x64가 필요하며 i386 증명 테스트는 네이티브 i386 실행 검증을 의미하지 않습니다.


## 표준 감독 모드 읽기 감사

`InterpreterSpecialization.SupervisorRead*`는 실제 엄격한 리프트를 사용하고 `Missing`으로 낮춘 감사를 거부합니다. `BinaryLowIRRefinement.SupervisorReadCompletesOnlyRawRecovery`는 원본 바이트 복원 경계 및 네이티브 증명과 소스 래핑의 지속적인 거부를 확인합니다.

## OR/XOR 식의 상수 비트 포함

`SymExprMask.ConstantCover*`는 모든 4비트 마스크와 입력, 8–257비트 값, 유효한 상위 비트, 깊은 공유 원본, 워드 및 항 예산 거부를 검사합니다. `FrameOffsets.ConstantCoveredBitsExposeOffsetsWithoutSolverQueries`는 솔버 질의 없는 고정 변위와 입력 의존 반례를 검사합니다. `NeverDSymbolicTests`와 `NeverDInterpreterSpecializationTests`를 실행합니다.

## 이동하는 커서가 참조하는 이미지 저장소

`CImageObjects.AdvancingCursorsKeepTheWholeMutableImageObject`는 COFF/ELF/Mach-O의 정방향/역방향 루프, 중간 복사, 동일 너비 변환, 읽기/쓰기 및 쓰기 전용 경로를 O0/O2와 ASan/UBSan으로 실행합니다. `CursorStorageNeedsAnAddressPreservingMemoryPath`는 스칼라 상수, 로드된 포인터, 너비 축소 및 메모리 사용 없는 산술을 거부하며, `DirectBoundedTablesKeepTheirExtent`는 제한된 직접 인덱스 범위를 유지합니다. `NeverDLiftTests`를 빌드한 뒤 `ctest --test-dir build-release -R '^CImageObjects[.]' --output-on-failure --parallel 4`를 실행합니다.

`CImageObjects.EscapingUnsizedAddressesKeepTheirImageStorage` 는 COFF/ELF/Mach-O에서 이름이 있거나 없는 주소와 내부 주소를 통한 호출자의 읽기를 O0/O2와 ASan/UBSan으로 실행합니다. 지역 읽기나 심볼 크기가 없어도 원본 바이트 전체, 주소 별칭 및 다음 심볼 경계를 보존합니다. 크기가 알려진 스칼라는 기존 형식을 유지합니다.

`CImageObjects.SharedAddressUsesKeepStorageInEitherFunctionOrder` 는 로컬 1바이트 읽기와 주소를 반환하는 함수가 공유하는 주소 노드를 두 함수 순서에서 실행하며, 같은 형식·이름·최적화·새니타이저 조합을 사용합니다.

`CImageObjects.EscapingUnsizedStorageBeyondTheEmbedLimitIsRefused` 는 함수 밖으로 전달되는 크기 미지정 객체가 공유 임베딩 한도를 초과하면 거부합니다. COFF, ELF, Mach-O, 이름 유무, 목록 이름 및 ELF 재배치에 의한 허용을 검사하며, 거부 시 출력은 비어 있습니다.

LLVM C의 합성 스택 슬롯은 실행 중 선택한 64비트 절반을 읽기 전에 128비트 정수 저장 전체를 유지합니다. `LLVMCValues.WideFrameStoreRetainsBothRuntimeSelectedWords`는 문서화된 `-fno-strict-aliasing` 계약과 ASan/UBSan을 사용하여 O0/O2에서 덧셈 및 정렬 기반 OR 주소 계산을 검증합니다. `NeverDLLVMCValueTests`와 관련 프레임, 벡터, 표시 레코드 테스트를 실행하세요.

`MedLLVMDirectData.OriginalImageCursorsIgnoreUnrelatedPointerRelocations`는 x64/AArch64 및 COFF/ELF/Mach-O의 가변 커서 루프를 LLVM C의 O0/O2와 ASan/UBSan으로 실행합니다. 명시적 원본 이미지 소스 모드에서는 관련 없는 포인터 재배치 옆에서도 확인된 주소가 공유 실행 이미지에 연결됩니다. 숫자가 같은 일반 정수는 스칼라로 유지되며 독립 포인터 미러의 기존 검증도 유지됩니다. `NeverDMedLLVMDirectDataTests`와 포인터 재배치 경계 테스트를 실행하세요.

<!-- i18n-section: mutable-alignment-guards -->

`MedMutableSource.AlignmentChecks*`는 정렬된 입력과 비활성 가드를 두 C 경로의 O0/O2에서 실행하고, 활성 가드의 비정렬 입력이 트랩을 발생시키는지 확인합니다. 잘못된 너비, 정렬, 출력과 주소 공간도 거부합니다.

`InterpreterMachineRegionSourceTest.ArchitecturalChoiceSource*`는 두 C 경로의 O0/O2 출력을 ASan/UBSan으로 실행합니다. 압축 회귀 검사는 양쪽 분기의 실패와 루프 재방문 후 전체 상태, 메모리 및 레코드를 비교합니다. 48개 명령 시퀀스는 초기·중간·마지막 레코드의 성공, 부족 및 불일치를 확인합니다. 별도 3300개 명령 사례는 이전 래퍼의 블록 용량을 넘으며 생성 코드를 컴파일하지 않고 두 C 출력을 검사합니다. `NeverDInterpreterMachineStateTests`를 실행하세요. 자체 픽스처는 임의의 네이티브 함수를 인증하지 않습니다.

`MedMutableSource.SharedRejectionChainsPreserveEveryCommittedPrefix`는 두 공통 실패 출구를 가진 2048단계 조건 분기 체인을 정방향과 역방향 블록 배치로 검사한다. 두 C 경로를 O0/O2와 UBSan으로 실행하여 초기·중간·마지막 실패 및 성공의 반환값과 이미 반영된 게스트 메모리 접두 부분을 비교한다.

`NeverDX86UndefinedEffectsTests`의 `X86ArithmeticUndefinedAudit`는 기존 레지스터 PADDB/W/D/Q 및 PSUBB/W/D/Q의 정확한 인코딩, 독립적인 레인 순환, 플래그 보존과 전체 512비트 레지스터를 검사합니다. 표준 x64 즉시값 IMUL은 부호 확장한 imm8/imm32와 독립적인 미정의 플래그 네 개를 연결합니다. 메모리, MMX/VEX 및 바이트와 디코더 정보가 불일치하는 형식은 별도 허용 증명이 필요합니다. `ArchitecturalChoiceSourcePackedArithmeticAndImmediateProducts`는 O0/O2와 ASan/UBSan에서 두 C 경로를 실행하여 입력 부족이나 불일치 시 명령 전체의 대상과 커서가 아직 반영되지 않았는지 검사합니다.

`X86PackedSelectionAudit`는 정규 레지스터 형식 PSHUFD, PCMPEQD, PAND, PACKSSDW/PACKSSWB, PUNPCKLQDQ, MOVMSKPD를 검사합니다. 256개 셔플 제어값, 부호 있는 포화 경계, 부분 일치, 레지스터 별칭, 전체 벡터 레지스터와 플래그 보존을 다룹니다. 기존 메모리 PAND는 읽기나 대상 변경 전에 [Intel 정렬 요구 사항](https://cdrdv2-public.intel.com/671436/253665-sdm-vol-1.pdf)을 유지합니다. `X86LegacyAlignedMove.PackedAnd*`는 주소 순환, 명시적 FS/GS 기준 주소, 사용할 수 없는 메모리, 실패 시 상태 보존을 검사합니다. 선택값 소스 예제는 ASan/UBSan과 O0/O2로 두 C 경로를 실행하고 동적 정렬 검사를 유지합니다. 불투명한 프로세서 상태를 인증하지는 않습니다.

`InterpreterMachineRegionSourceTest.SegmentedChoiceSource*`는 명시적 FS/GS 기준 주소를 두 C 경로의 O0/O2에서 ASan/UBSan과 함께 실행합니다. 독립 바이트 예상값으로 전체 상태, 겹치는 메모리와 반환 주소, 주소 순환, 질의 및 선택 기록 예약, 변경되지 않은 기록을 비교합니다. 인증, V1, 연산 예산, 미지원 상태 거부도 확인합니다. `NeverDInterpreterMachineStateTests`를 원시 환경, 고정 이미지, 연속 실행 소스 테스트와 함께 실행합니다. 자체 프로그램 검증은 네이티브 커널 실행을 보장하지 않습니다.

`X86NativeStateAudit.CR4*`는 허용된 CR4 전송 인코딩 48개와 바이트 및 디코드 정보가 불일치하는 입력 34개를 검사합니다. 임의의 산술 플래그 6개를 기록하고 기존 네이티브 내장 연산을 유지하며 불투명 상태 보존 인증을 부여하지 않아야 합니다. `CR4FlagCoverageDoesNotAuthorizeMachineRegionExecution`는 제어 상태 계약이 없으면 소스 복원을 계속 거부합니다. 테스트는 자체 명령 바이트를 디코드하고 IR로 변환할 뿐 특권 명령을 실행하지 않습니다.

`PageGlobal*`는 알 수 없는 상위 비트, 양쪽 분기, 읽기 및 쓰기 관계, 금지된 63개 비트 변경, 다른 상태 보존, 잘못된 피연산자, 예산과 환경 식별을 검사합니다. `NeverDInterpreterSpecializationTests`, `NeverDInterpreterMachineStateTests`, `NeverDLowIRRefinementTests`, `NeverDInterpreterLLVMRefinementTests`를 실행하세요. 값 모델 검사이며 특권 명령은 실행하지 않습니다.

`NeverDInterpreterMachineStateTests`의 `KernelPageGlobalSource*`는 HighC/LLVMC, O0/O2, ASan/UBSan에서 전체 상태, 반환 스택, CR4, 모든 기록 부족/불일치와 커널 POPFQ/CLI/STI를 검사합니다. 도메인, 이전 레이아웃, 예산 거부도 검사하며 생성된 스칼라 C만 실행합니다.

`AtomicSourceRequiresAnUnmodifiedSupportedReceipt`는 누락되거나 변경된 원자 증거와 미지원 CMPXCHG를 거부합니다. `ScalarAtomicsRetainTransactionsAndPhysicalState`는 독립적인 전체 상태·플래그·바이트 기대값으로 1/2/4/8바이트 XCHG, LOCK XADD, 비정렬 메모리와 반환 주소 별칭을 검사합니다. 사용자 및 커널 상태에서 두 C 경로를 O0/O2와 ASan/UBSan으로 실행합니다. `NeverDInterpreterMachineStateTests` 및 원시 환경, 특수화, 연속 소스, 소스 백엔드 테스트를 실행하세요. 경합이나 오류 동작을 인증하지는 않습니다.

`InterpreterSpecialization.AlignmentProducersPrecedeWideGuardContexts` / `RuntimeValidityStillRefinesAnEnclosingGuard`: 정렬 회귀 검사는 독립 산술 오라클과 비교하여 두 정렬 경로, 모든 하위 비트 나머지, 넓은 카운트, 임계값 양쪽 및 부호 없는 래핑을 확인합니다. 잘못 정렬된 루프의 거부, 생성자 정밀화가 멈춘 뒤의 바깥 조건 정밀화, 정확한 한도와 하나 부족한 연산·쿼리 예산도 검사합니다. 일반 소스 ABI 복구나 네이티브 오류 동작을 증명하지는 않습니다.

ReadPrefetch 회귀는 정확한 바이트와 피연산자 정보, 독립적인 미정의 출력·불투명 상태 증거, 잘못된 스칼라 계약과 변조된 원시 증거를 검사합니다. 두 C 경로는 네 종류와 반복 힌트를 보존하며 O0/O2 및 검사기로 독립적인 전체 상태·메모리 예상값과 비교합니다. 매핑되지 않은 주소, 32비트 주소 래핑과 실제 반환을 포함하며 캐시 배치와 시간은 비교하지 않습니다.

StreamingStore 회귀는 명령 바이트, 피연산자 정보, 정렬, 전체 쓰기 가능 범위, 잘못된 계약과 변조된 증거를 검사합니다. 실제 반환 주소를 덮어쓰는 저장을 포함해 전체 상태와 메모리를 독립적인 예상값과 비교합니다. 두 C 경로는 사용자 및 커널 상태 프로필에서 O0/O2와 검사기를 사용해 실행됩니다. 이 검사는 원시 커널, 동시 실행 또는 결함 발생 시 실행을 인증하지 않습니다.

`InterpreterSpecialization.RepeatedCounts*`; `InterpreterMachineRegionSourceTest.FiniteRepeatedCountsPreserveFullState`; `InterpreterMachineRegionSourceTest.FiniteCopyAndPaddingPreserveLoopState`.
완전한 분기, 서로 다른 선행 집합, 명령 내부 쓰기, 탐색 비활성화, 불완전한 집합과 정확하거나 한 단위 부족한 예산을 검사합니다. 두 C 경로를 O0/O2 및 ASan/UBSan으로 실행합니다. 독립적인 전체 상태와 바이트 비교는 제한된 횟수, 양방향, 중첩, 횟수 0의 무효 포인터, 조기 종료와 루프의 0 채우기를 다룹니다. 일반 ABI 복원을 입증하지는 않습니다.

## 이후 스위트 추가

`AnUnobservedSpillCanForwardTheReturnedAddress`는 x86, x64, ARM, AArch64에서 두 경로가 고른 포인터를 두 번째 스택 슬롯으로 복사하고, 관찰자, 겹치는 읽기, 호출, PHI 입력, 내부 주소 탈출을 확인합니다.

`RegistrationRealignedLayout.EH3OwnsItsRecordAfterASeparateCleanup`와 `RegistrationRealignedLayout.EH3MayPrecedeEveryKnownFunction`는 PE32 EH3 설치를 확인합니다.

`ExceptionCFGEdge.AGuardedFaultKeepsTheFrameBeforeItsReturn`는 반환 순서가 RBX를 복원하기 전에 로드, 저장 또는 나눗셈이 해당 패드에 도달하는지 확인합니다. Clang과 GCC로 `ItaniumSourceEH.APadSeesNoRegisterAWayOutRestored*`를 실행하세요.

`SEHSourceRuns.OutOfLineFiltersReadOnlyTheirInstallersFrame`는 Win32용 `seh_filter_entry.c`를 빌드합니다.

호출자 기본 워드 검사는 바인딩된 인수, 항등 복사, 바인딩되지 않은 레지스터, 수치 사용과 함께 있는 재배치 반환을 다룹니다.

`commandPaletteUsesListSelection`, `findInViewUnfoldsHiddenMatchesAndHonorsOptions`, `calculatorKeepsTheExpressionAndCopiesOneValue`는 데스크톱 명령 팔레트, 보기 내 찾기, 계산기를 다룹니다. `general` 모양 행은 연산 코드 바이트 열을 넓히고 목록 자체는 바꾸지 않습니다.

`quickStartKeepsReturnDistinctFromHover`, `copyLogSelectionKeepsTheDraft`, `columnFeedbackFollowsOnlyClickableHeadings`는 빠른 시작의 Enter 기본 동작, 출력 로그 복사, 정렬 가능한 열 제목을 확인합니다. `pseudocodeToolbarFollowsLanguage`, `foldedPageFollowsLanguage`, `jumpDialogFollowsLanguage`, `codeModesFollowDockWidth`는 언어 전환 뒤의 F5 도구 모음, 접힌 요약, 이동 대화 상자, 창이 좁아질 때의 단추 배치를 확인합니다.

`NeverDReturnContractTests`는 Win32 필터 설치가 반환하는 32비트 워드 쌍을 확인하고 처리기와 디스패처 출구를 구분합니다. `MedFrameRegions.OutgoingWordsBelowARealignment`는 재정렬 뒤에도 읽기, 빠져나간 주소, 구멍에 해당하는 저장을 남기고 정확한 프레임 배치를 게시하지 않는지 확인합니다.

`titleBarControlsTheWindow`, `toolbarCommandsKeepTheirVisualHierarchy`, `dockTabTitleFollowsPaneFocus`, `crowdedDockTitles`, `navigationHoverPreviewsWithoutMovingTheCursor`, `statusBarKeepsTheFileWithTemporaryMessages`는 제목 표시줄, 도구 모음 계층, 창 포커스, 붐비는 탭, 탐색 띠 미리 보기, 상태 표시줄 파일 요약을 확인합니다.

직접 CRT throw 또는 rethrow의 경우, 중첩 검색 테스트는 SSA 이전에 두 워드 가져오기 선언도 제공합니다. 그 선언의 유무와 관계없이 두 try 영역이 남아야 합니다. 워드, 너비, 스택 위치, 바인딩 또는 호출 식별이 바뀌면 선언된 호출 계약이 무효가 되어야 합니다.

`SEHSourceRuns.AFilterReturnsOneWordAndItsParentReturnsTwo`는 같은 이중 필터 사례를 Win32용으로 세 최적화 수준에서 빌드합니다. 정상 반환과 장애 시 8바이트 값의 두 선택을 확인합니다. 안쪽 필터는 5번째 바이트를 쓰고 EAX에 0을 반환합니다. 바깥 필터는 새 상위 워드를 관찰하고, 부모는 그 값을 EDX로 반환하며 바뀌지 않은 하위 워드를 EAX에 남겨야 합니다. 각 C 경로에서 두 이미지 베이스를 확인합니다. `X86SEHDisplay.OnlyPrivateRealignedLocalsMoveIntoTheDisplayFrame`는 진입 좌표와 런타임 좌표를 따로 확인합니다. 접근, 재적재, 호출을 한 번에 하나씩 바꾸고, 실패한 증명이 원래 정렬 할당을 남기는지 확인합니다. 필터가 저장한 레지스터에 대한 부분 접근과 그 스택 슬롯의 전체 교체도 다룹니다. 필터는 프레임 포인터가 있든 없든 지역 변수 하나를 리프에 넘길 수 있습니다. 주소와 리프가 건드린 바이트를 확인합니다. 반환되거나 저장된 포인터, 빠진 워드, 들어오는 레지스터, 인덱스 접근, 저장된 부모에 닿는 바이트는 원래 배치를 남겨야 합니다.

`SEHSourceRuns.AFilterCanBorrowBytesInAnAlignedParent`는 8바이트 Win32 지역 변수를 필터로 전달합니다. 다른 경로는 먼저 보호된 본문 안의 리프에 그것을 넘깁니다. 필터는 그 리프가 쓴 바이트로 새 바이트를 계산하고, 핸들러가 세 번째 바이트를 바꿉니다. 또 다른 필터는 주소 두 개를 받아 한 지역 변수의 바뀐 바이트를 다른 지역 변수로 복사합니다. 보호된 본문의 호출은 장애를 일으킬 수 있는 연산 전에 같은 바이트를 복사합니다. 두 경우 모두 리프는 그 바이트를 쓰기 가능한 이미지 저장소에 기록합니다. 세 수준에서 정상 반환과 장애 뒤의 결과 전체와 기록된 바이트를 비교합니다. 다른 사례는 각 경로에서 지역 포인터를 다시 로드해 바이트를 저장하고, 합류점에서 워드를 읽습니다. `X86SEHDisplay.APrivatePointerCanSurviveTheProtectedCall`는 포인터와 그 대상의 기록된 변위를 확인합니다. 부분 덮어쓰기, 필터의 포인터 쓰기, 활성화 뒤의 변경, 호출이나 핸들러의 이후 주소 사용은 이 변환을 막습니다. `X86SEHDisplay.ALeafMayRecordTheByteButNotItsAddress`는 두 절대 저장 인코딩을 확인합니다. 모호하거나 불완전한 목적지, 읽기 전용 저장소, 가져오기 슬롯, 간접 저장, 살아남은 부모 포인터 일부는 이 프레임 변경을 막습니다. `X86SEHDisplay.AProtectedCallKeepsTheOrderOfBorrowedWords`와 `X86SEHDisplay.AFilterKeepsTheOrderOfBorrowedWords`는 push, 예약 슬롯, 뒤바뀐 포인터, 별칭을 확인합니다. 간격, 부분 쓰기, 범위 밖 접근, 맞지 않는 정리, 출력 인수 재적재는 이 프레임 변경을 막습니다.

선택과 PHI 모두에서 호출자 포인터를 두 번 복사하고, 런타임 갈래가 인수 자체를 사용하도록 요구합니다. 복사 전에 자르고 영 확장하면 이 증명이 실패해야 합니다.

또한 인수를 통해 포인터를 로드하고 선택 전에 그 슬롯을 덮어씁니다. 반환이 유일한 로드를 사용하고 좁은 읽기는 여전히 증명을 실패시키는지 확인합니다. PE 픽스처에서는 호출이 저장된 포인터를 바꾸고 옛 포인터 또는 읽기 전용 배열 원소를 선택합니다. 두 호출 뒤에 옛 객체와 새 객체를 바꿉니다. 두 신원, 서로 다른 값, 배열 원소, 호출 횟수를 확인합니다.

어느 간선에서든 바이트 갱신이 있으면, 가변 인수 합류 테스트는 호출 시점에 초기화된 워드를 한 번만 읽도록 요구합니다. 없거나 바뀐 초기 저장, 지정되지 않은 바이트, 두 워드에 걸친 쓰기, 이후의 지역 사용은 그 읽기를 막습니다. PE 실행은 두 경로에서 그 인수의 바뀐 바이트와 바뀌지 않은 바이트를 확인합니다.

`UnreadPushes.Win32AllocationCanCrossAProvenLeaf`는 프롤로그 push가 예약한 지역 변수를 확인합니다. 직접 리프 호출 뒤에 모든 바이트를 바꿉니다. 없거나 간접이거나 중첩된 피호출자, 해제된 워드, 이전 읽기, 부분 교체, 탈출, 예외 간선에서는 push를 남깁니다. 매핑된 절대 주소는 4바이트 또는 8바이트를 차지할 수 있습니다. 잘린 주소, 범위 밖 주소, 숫자 우연은 별도 저장소를 확립할 수 없습니다.

쓰기 가능한 이미지 슬롯을 통해 교환을 반복합니다. 정적 배열, 저장된 포인터, 호출 결과는 서로 다른 간선으로 도착합니다. 슬롯이 바뀐 뒤 각각의 신원과 값을 확인합니다. 직접 IR 검사는 선택과 PHI 모두에서 로드가 하나여야 한다고 요구합니다. 0이 아닌 초깃값과 슬롯 바로 앞에서 시작하는 재배치도 다룹니다. 어느 쪽도 프로그램이 채운 셀을 확립하지 않습니다.

스케줄러 테스트는 작은 호출자 스택에서 두 동기 요청을 겹치고, 각 호출이 자기 스레드, 지역 값, 예외 전달을 유지하는지도 확인합니다.

`releaseNotesFitWrappedText`는 줄바꿈된 한 단락과 더 긴 단락을 비교합니다. 후자만 스크롤해야 합니다. `loadFileKeepsItsChoicesAndFeedbackTogether`는 형식 목록, 필드에 대한 오류 위치, 헤더와 원시 바이트 사이를 오가도 초안이 남는지를 확인합니다. `loadListKeepsFiveCompleteRows`는 중간 행에 더 큰 글꼴을 두고 다섯 번째 행을 확인한 뒤 키보드로 다음 행에 도달합니다. `loadGroupsFitTranslatedOptions`는 커진 제목과 확인란을 확인합니다. `commandPickerUsesOneSurface`는 명령 선택기가 한 표면만 사용하는지 확인합니다. `findRangeFollowsLanguageWithoutStepping`는 검색 경계에 도달한 뒤 선택을 바꾸지 않고 안내도 잃지 않은 채 언어를 바꿉니다.

반환된 선택이나 PHI는 전체 너비 복사를 두 번 거칠 수 있습니다. 좁은 추출 뒤 제로 확장이 수치로 남는지 확인합니다. 주소 및 정의되지 않은 동작 검사기로 ELF 투영을 `-O0`과 `-O2`에서 컴파일합니다. 이전 주소 자체를 런타임 워드로 전달합니다. 그 가지는 원래 비트를 유지하고, 정적 가지는 재구축된 객체에서 같은 바이트를 읽습니다.

`FastLibraryRecords`는 같은 이미지의 읽기 쪽이 수정되지 않은 슬롯 선언을 빌리고, 편집을 사적으로 유지하며, 없는 슬롯을 의존으로 기록하는지 확인합니다. 동시 첫 읽기를 독립적인 지역 호출과도 비교합니다.

`ALeafCallbackCanFollowTheFrameThatPassesIt`는 Win64가 레지스터를 호출로 복사하는지 확인하고, 잘린 호출, 부분 언와인드 범위, 핸들러, 덮어쓴 레지스터, 프레임 안 점프를 대조합니다. `SEHSourceRuns.ACallbackCanReplaceThePointerInItsCallersFrame`는 Win32와 Win64에서 별도 번역 단위를 통해 슬롯과 교체 값을 전달합니다. 가리키는 객체는 겹칠 수 있습니다. 이전 포인터, 반환된 포인터, 다시 로드한 슬롯을 비교한 뒤 두 객체의 모든 바이트를 확인합니다. `Win64CallContract.ForwardedStackWordsKeepTheArgumentsBeforeThem`는 전달된 스택 접미를 확인하고, 덮어쓴 원본, 바뀐 첫 레지스터, 간격, 불완전한 복원을 거부합니다.

`SEHSourceRuns.AWin64FilterSeesTheSlotAtTheFaultingLoad`는 보호된 호출 안에서 같은 전달을 확인합니다. 로드는 콜백이 아무것도 쓰기 전, 또는 바이트 하나를 바꾸고 슬롯을 교체한 뒤에 장애를 일으킬 수 있습니다. 필터는 읽은 내용을 기록하고 다른 바이트를 바꿉니다. 핸들러는 같은 슬롯을 통해 씁니다. 복구 후와 정상 반환 후에 두 완전한 워드와 포인터 신원을 확인합니다.

`SEHSourceRuns.AFilterReadsTheSlotTheCallbackReplaced`는 Win32와 Win64에서 호출자로부터 그 두 워드를 빌립니다. 정상 반환과 두 장애 지점은 별도의 보고 함수에 도달합니다. 최적화된 Win64 빌드는 상태를 R8로 전달합니다. 이 테스트는 두 C 경로의 세 최적화 수준에서 상태, 선택된 워드, 모든 바이트를 비교합니다.

`UnreadPushes.Win32ASelectorMayReturnEitherImageWord`는 밀어 넣은 워드를 계수된 인수, 리프 호출, 어느 반환 주소를 통한 읽기와 분리합니다. 알 수 없는 배치, 이동한 슬롯, 겹치는 인수, 불완전한 객체, 다른 레지스터나 확장은 원래 저장을 유지해야 합니다.

`requested`의 조건 호출과 `after_request`의 무조건 호출을 비교합니다. 둘 다 반환 포인터와 읽기 전용 기본값 사이에서 고릅니다. 두 경로의 호출 횟수를 확인하고, 피호출자의 워드를 바꾼 뒤, 각 포인터와 그것이 지금 읽는 값을 비교합니다. `MedLLVMDirectData.AReturnedChoiceKeepsEachAddressInItsImage`는 선택이나 PHI에서 같은 SSA 호출 결과를 확인합니다. 원래 주소와 같은 정수를 반환하고, 단일 호출을 유지하며, 잘린 결과와 전체 포인터를 구분합니다.

`Win64CallContract.AFormatReadsTheArgumentsTheCallerForwards`는 진입 레지스터를 그대로 Windows CRT에 넘기는 래퍼를 확인합니다. 진입 읽기, 형식 레지스터, 4바이트 `long`, 별표 변환의 너비 인수, 첫 스택 슬롯을 확인합니다. 외부 DLL, 쓰기 가능하거나 불완전한 바이트, 겹치는 수정, 패치된 종료 문자, 지원되지 않는 변환은 호출을 바인딩하지 않은 채로 남겨야 합니다. `SEHSourceRuns.OnlyOnePrintfPathPassesAStackWord`는 긴 형식이 다섯 번째 인수를 읽는 Win64 래퍼를 실행합니다. 짧은 경로는 널 포인터를 받고 그 로드를 건너뛰어야 합니다. 출력과 두 형식의 반환 개수는 세 최적화 수준에서 원본과 일치해야 합니다. `SysVCallContract.EachPathToASharedCallPassesWhatItsFormatNames`는 LLVM C가 두 인수 목록을 보고 기계 리프팅이 호출 하나를 유지하는지 확인합니다.

`HighControlFlowSemantics.StoreEntryMayBypassThePrecedingLoad`은 점프가 앞선 로드 없이 도달할 수 있는 스토어를 남기며, 일반 대상과 메모리 대상을 모두 확인합니다. 선택된 간선은 지역 변수의 이전 값을 저장하고, 폴스루 경로만 읽은 바이트를 되씁니다. `HighControlFlowSemantics.EqualAddressCallsStillExecuteTwice`는 주소 평가가 여전히 함수를 호출할 때 두 평가를 모두 남깁니다. `HighControlFlowSemantics.UninterruptedStoreBackKeepsOnlyTheRead`은 로드된 워드의 끊기지 않은 되쓰기 연속을 없애고 그 읽기를 남깁니다. `HighControlFlowSemantics.StoreEntryCanAlsoBeAnExceptionHandler`은 예외 처리기가 앞선 로드 없이 들어갈 수 있는 스토어를 남깁니다. `HighControlFlowSemantics.NarrowViewDoesNotRestoreTheLoadedWord`은 로드된 워드를 복원하지 않는 좁은 스토어를 남깁니다. `HighControlFlowDAG.StoreBackBoundsSharedAddressComparison`은 공유 주소 비교가 방문 한도를 넘으면 스토어를 남깁니다. `FastDecompile.StraightPreviewChargesTheSummaryAndTheListing`은 직선 x64 미리보기가 놓친 본문을 평가하기 전에 요약과 목록을 모두 청구하는지 확인합니다. `HighCStoreForwarding.LivenessVisitsUsesOnlyForLiveCandidates`은 생존 분석이 살아 있는 후보의 사용만 방문하는지 확인합니다. `HighCStoreForwarding.CleanupReturnDoesNotKeepNestedCallResult`은 정리 반환을 일반 중첩 호출 결과와 독립적으로 유지합니다. `HighCStoreForwarding.SharedLandingPadInputsHaveOneDeclarationEach`은 공유 랜딩 패드 입력마다 선언 하나를 남깁니다. `AArch64SVEVector.SharedConsumerVisitsItsInputsOnceButChecksEveryUse`은 공유 벡터 소비자가 입력을 한 번만 방문하고 같은 값의 지원되지 않는 사용은 여전히 거부하는지 확인합니다. `HighControlFlowSemantics.PlainAssignmentsInACatchStillNeedLiveness`은 이후 읽기가 그 값을 쓸 때만 catch 안의 지역 대입을 남깁니다. `CSourceDefinitions.LLVMSourceNamesKeepCollidingSymbolsAndSkipHelpers`은 충돌하는 LLVM 소스 이름을 남기고 도우미 철자를 건너뜁니다. `CSourceDefinitions.LLVMCalleeDeclarationsFollowOnlyAddressPreservingUses`은 피호출 선언을 모을 때 주소를 보존하는 사용만 따릅니다. macOS 독립 CLI 보관 파일은 CPython을 내장하고 Tcl/Tk, tkinter, idle을 생략합니다. CLI는 그것들을 사용하지 않으며, python.org Tcl 프레임워크는 서명되지 않은 보조 스크립트를 포함하므로 임시 서명할 수 없습니다.

`MIPSSourceReturnTargets.PublishedResultNeeds*`는 나뉜 데이터 반환과 합쳐진 PHI도 받아들입니다. 리프의 스토어, 프레임 로드, 저장된 레지스터 로드, 호출자의 이전 스토어, 패치된 대상은 여전히 거부합니다. `FastDecompile.IndependentWalkStopsAtCachedTransfers`는 여러 순회가 하나의 x64 리프트 표를 공유하게 하고, 독립 읽기는 캐시된 호출이나 분기에서 멈추며 명령 예산을 지역적으로 청구합니다. `FastDecompile.PreparedPagesKeepTargetsAndArgumentsLocalToTheWalk`는 같은 본문의 반복된 지역, 미리보기, 독립 읽기를 새 순회와 비교합니다. `FastPrototype.AStatedStubDoesNotChangeItsImportSlot`는 가져오기 스텁에 명시한 프로토타입을 그 스텁에 대한 직접 호출에만 사용합니다. `HighExprUseCounts.ASharedReadCountsItsUnsharedChainTwice`는 공유되지 않은 사슬을 두 번 세고 공유 노드에서만 방문을 기록합니다. `HighExprUseCounts.CountsKeepFullWidthIdsAndParameterVersions`는 세는 각 변수의 전체 너비 식별자와 매개변수 버전을 유지합니다. `GoStackResults.ARefusedResultLayoutReplacesTheEarlierVerification`는 첫 검증 뒤에 Go 결과 배치를 거부하고, 감사는 `MedIRFailed`를 기록하며 LowIR을 남기고 MedIR 검증을 지웁니다. `HighSourceExpressions.CommonTerminalTail*`, `HighSourceExpressions.GuardedAddress*`, `HighSourceExpressions.GuardAndCallShareTheComputedTarget`는 공통 종결 연속, 가드된 주소 기저, 공유 간접 호출 대상을 다룹니다. `SymConditionalControls.LiteralXorEqualityUsesTheDecodedConstant`와 `SymMBAObservedWindow.FinishesFlagWindowsExposedByArithmeticMeasurement`는 리터럴 XOR 동등과 관찰된 플래그 창을 다룹니다.

`HighControlFlowSemantics.IndirectNoReturnEndsOnlyItsOwnPath`는 Call, Assign, ExprStmt에서 간접 호출의 noreturn 증거를 확인합니다. 반환하지 않는다고 증명된 쪽만 인수 뒤에 `__builtin_unreachable()`을 쓰고, 다른 쪽은 반환할 수 있습니다. `MIPSSourceReturnTargets.DirectCallsCheckOnlyObservedIntegerSlots`는 n32/n64, 두 바이트 순서, 두 투영에서 중첩된 미읽음과 순환을 다룹니다. 래퍼가 인수를 하나의 알려진 대상으로 넘길 때, 그 대상과 이후 경로가 그 레지스터를 읽지 않을 때만 무시할 수 있습니다. 전달, 이후 읽기, 간접 호출, 패치, 재귀 의존은 여전히 거부합니다. `MIPSScalarCalls.IndirectTailPreservesTheCapturedTargetAndLink`는 o32, n32, n64의 두 바이트 순서에서 지연 슬롯이 있는 조건 `jr $t9` 콜백을 확인합니다. `FastDecompile.LocalBranchesKeepThePreviewInstructionLimit`는 닫힌 분기가 여전히 미리보기 명령 한도로 청구되고 목록이 새 읽기와 일치하는지 확인합니다. `X64FunctionAddresses.TheCalleeCallsThroughTheOutgoingStackWord`는 반환 PC, 저장된 레지스터, 스택 할당을 가로지르는 다섯째와 여섯째 인수를 확인합니다. `X64FunctionAddresses.AGuardedCallKeepsThePointerLoadedFromTheStack`는 널 검사를 지나는 완전한 레지스터 복사본을 추적합니다. `SEHSourceRuns.TheFifthArgumentCanBeANullCallback`는 같은 Win64 수신 측에 먼저 널 포인터를, 이어서 리프 콜백을 보냅니다. `SEHSourceRuns.TwoCallbacksShareASlotAcrossAFault`는 다섯째 인수의 서로 다른 콜백으로 같은 래퍼를 두 번 호출합니다. `X86SEHDisplay.AFilterCanTestTheIdentityOfAPrivatePointer`는 사설 포인터 비교를 확인합니다. `SEHSourceRuns.AFilterCanInspectAndUpdateTheSelectedWord`는 필터가 선택한 워드를 검사하고 갱신하는지 확인합니다. `X86SEHDisplay.AFilterCanWriteThroughThePointerItCompared`는 비교한 포인터를 통한 쓰기를 확인합니다.

`FastDecompile.AReturningCallKeepsThePreviewInstructionLimit`는 직접 반환 호출이 있는 미리보기가 여전히 명령 한도로 청구되고 목록이 새 미리보기와 일치하는지 확인합니다. `X86SEHDisplay.TheParentCanTestWhichPointerTheCallInstalled`는 보호된 호출 뒤의 직접 비교를 확인합니다. `X86SEHDisplay.AParentComparisonCanReadTheWordInMemory`는 메모리 비교의 두 피연산자 순서와 ECX로의 뺄셈을 다룹니다. `X86SEHDisplay.AParentCanReadAScalarFromImageStorage`는 두 절대 인코딩, 읽기 전용 데이터, 마지막 바이트에서 끝나는 접근을 다룹니다. `MIPSAccessChecks.WordLogicRequiresBothFullWidthOperands`는 비트 워드 논리의 두 피연산자가 모두 전폭 워드여야 함을 요구합니다. `MIPSAccessChecks.WordLogicDoesNotCarryAddressAlignment`는 워드 논리 결과가 주소 정렬을 담지 않음을 확인합니다. `MIPSAccessChecks.AnUnversionedRegisterCanReadAFreshUnknown`는 버전 없는 레지스터가 워드 증명을 담을 수 없음을 확인합니다. `MIPSWordChecks.LLVMSourceReusesOnlyProvedOperands`는 LLVM 소스가 증명된 피연산자만 재사용하는지 확인합니다. `MIPSAccessChecks.AWordCheckOnSPDoesNotReadTheSaveAtSP`는 n32에서 SP의 워드 검사가 `0(sp)`의 저장을 읽은 것으로 보지 않음을 확인합니다. `MedParameterEntry.OnlyAnIntactSpillCarriesAPointerRole`는 완전한 스필만 포인터 역할을 담을 수 있음을 확인합니다. `MedParameterEntry.AConstantFallthroughStillProvesALocalLeaf`는 상수 폴스루가 여전히 지역 리프를 증명함을 확인합니다. `HighCIntegerWidths.ArmBarriersDoNotRequireNeon`는 ARM 장벽이 NEON을 요구하지 않음을 확인합니다. `HighCIntegerWidths.DiscardedX87ConstantStillStoresTenBytes`는 버린 x87 상수가 여전히 10바이트를 저장함을 확인합니다. `HighCIntegerWidths.A32BitTargetInitializesASigned128BitObject`와 `HighCIntegerWidths.A64BitTargetInitializesASigned128BitObject`는 부호 있는 128비트 초기화를 확인합니다. `HighCSourceCalls.LocalSymbolDoesNotInheritALongerVariadicPrefix`는 지역 심볼이 더 긴 가변 인수 접두부를 상속하지 않음을 확인합니다. `TypeRender.HeaderChecksDoNotDependOnGlibcPaddingNames`는 헤더 검사가 glibc 패딩 이름에 의존하지 않음을 확인합니다. `HighCObservedReads.StackCheckKeepsTheReloadAndFailureEdge`는 직접 ELF 스택 검사가 재로드와 실패 간선을 유지함을 확인합니다. `CImageObjects.AReadOnlyWordABackingHoldsReadsAsItsValue`는 읽기 전용 백업의 재배치 워드를 로드 값으로 읽음을 확인합니다. `MedLLVMDirectData.ARelocatedPointerAlreadyAddressesTheWritableTable`는 재배치 포인터가 이미 쓰기 가능한 표를 가리킴을 확인합니다.

`tabCloseFollowsThePointer`와 `tabCloseIconKeepsItsSizeAndInset`는 가리키기, 누름, 뗌에서 닫기 단추의 십자를 확인합니다. `pdbPromptAlignsBothLocations`와 `pdbPromptFitsThePolishedPathLines`는 긴 경로 정렬과 더 큰 읽기 글꼴을 확인합니다. `localTypeFilterKeepsFocusWhileBrowsing`는 일치, 불일치, 전체 목록, 출처만의 검색을 다룹니다. `typePickerWaitsForTheCurrentSearchAndRestoresThePreview`와 `typeLibraryPickerKeepsTheVisibleChoice`는 대화 상자가 열린 채 배색을 바꾸는 것을 확인합니다. `queryCommandsFitThePane`는 텍스트를 선택한 채 확대하고, 빈 창만 힌트를 알리는지 확인합니다. 의미 왕복은 실행이 지정된 반환 주소에 도달하기를 요구합니다. 시간 초과나 다른 곳의 정지는 비교 전에 거부합니다. 호출자가 볼 수 있는 RAM에서는 객체, HighC, LLVM-C 경로가 최종 바이트를 비교하고 저장 횟수나 너비는 비교하지 않습니다. `X86SEHDisplay.AReplacementMayKeepTheOriginalTarget`는 조건부 이동과 공통 스필, 그리고 두 선행 순서를 확인합니다. `X86SEHDisplay.AProtectedCallKeepsThePositionOfImmediateWords`는 정수를 주소 앞이나 사이에 둡니다. `X86SEHDisplay.ADirectArgumentIsPrivateEvenBeforeTheLeafReturns`는 저장된 포인터 없이 직접 전달한 주소를 확인합니다. `MIPSCallTarget.N32ReadsTheCallbackThroughABoundObjectAddress`는 바인딩된 객체 주소로 읽은 n32 콜백을 확인합니다. `MIPSCallTarget.N32ZeroShiftKeepsTheRuntimeCallee`는 영 시프트가 런타임 n32 피호출 함수를 유지하는지 확인합니다. `HighControlFlowSemantics.RejectingCallsGuardTheSuccessfulContinuation`는 연속 거부 호출이 성공 반환 주변의 가드가 되는지 확인합니다. `HighControlFlowSemantics.FinalLoopCanReleaseItsOnlyReturningArm`는 마지막 루프가 종단 출구를 루프 뒤에 둘 수 있는지 확인합니다. `HighValueForward.ReturnTheSelectedWordOnTheEdgeThatComputesIt`는 최종 if/else가 각 정의 변에서 선택된 전폭 워드를 반환하는지 확인합니다. `HighValueForward.OnlyTheEmptyFinalVoidJoinCanFallThrough`는 빈 최종 void 반환만 닫는 중괄호로 떨어질 수 있는지 확인합니다. `HighCPointerAddresses.ImmutableSlotLoadsConvertTheirAddressOnce`는 읽기 전용 GOT 슬롯의 주소를 정수로 한 번만 변환합니다.

`HighValueForward.EveryLeafMustDefineTheReturnedWord`는 어떤 잎이 그 워드를 정의하지 않으면 상속된 값이 여전히 합류를 필요로 하는지 확인합니다. `ReturnContracts.OnlyTheImageEntryNamedByTheCortexMResetVectorIsVoid`는 검증된 Cortex-M 리셋 벡터가 이름 붙인 이미지 진입점만 void인지 확인합니다. `ReturnContracts.ClearingCallUsedRegistersIsNotAnIntegerResult`는 완전한 x86-64 호출자 사용 레지스터 지우기가 정수 결과가 아닌지 확인합니다. `MIPSScalarCalls.LocalGOTInitialCallbackForwardsAnUntouchedArgument`는 쓰기 가능한 지역 GOT 콜백이 손대지 않은 정수 인수를 전달하는지 확인합니다. `LLVMCPointerAddresses.LocalMIPSGOTWordsReachTheSameMutableCallback`는 LLVM C가 지역 MIPS GOT 워드를 같은 가변 콜백에 도달시키는지 확인합니다. `LLVMCValues.ZeroLengthStorageKeepsItsAddressWithoutAnElement`는 길이 0인 전역 배열이 원소 초기화 없이 주소를 유지하는지 확인합니다. `LLVMCSourcePointers.TestTheRecordPointerBeforeReadingItsFirstMember`는 LLVM C가 레코드의 첫 멤버를 읽기 전에 레코드 포인터를 검사하는지 확인합니다.

`HighValueForward.AnAllowedSetKeepsTheAddressOfEachTest`는 서로 다른 스칼라 상수의 중첩 거부가 하나의 switch가 되고 각 비교 주소를 유지하는지 확인합니다. `HighValueForward.ALoopGuardKeepsTheSentinelReadAfterTheNullCheck`는 단락된 커서 검사가 여전히 센티널 읽기보다 앞에 있는지 확인합니다. `HighValueForward.ADirectFlagOrAnEagerOperatorIsNotACursorGuard`는 직접 플래그나 즉시 비트 연산자를 그런 가드로 거부합니다. `HighValueForward.AFinalFlagUpdateKeepsTheSameWordOnBothEdges`는 void 함수가 보수 플래그 갱신의 두 팔을 보일 수 있는지 확인합니다. `HighControlFlowSemantics.FallthroughKeepsOneFinalOutputStore`는 폴스루 합류에서 공유 출력 계산의 복사본을 하나만 둡니다. `MIPSEntryGP.AnUnmappedDynamicLocalGOTPageNeedsStorageToo`는 재배치 가능한 저장이 없는 동적 지역 GOT 페이지 셀의 증명된 로드를 보고합니다. `MIPSEntryGP.StaticGOTPageMustBeRebasedWhenItsCellIsRead`는 정적 GOT 페이지 셀에도 같은 저장 신원을 요구합니다. `X86SEHDisplay.NormalAndHandlerReloadsCanReachOnePointerTest`는 정상 경로와 처리기의 독립 재로드 뒤의 공통 비교를 확인합니다. `LinuxKernelExecution.WaitEventChecksTaskStateAndQueueOwnership`와 `LinuxI386Execution.WaitEventChecksTaskStateAndQueueOwnership`는 한 작업의 조건 대기를 확인합니다. `LinuxKernelExecution.WaitEventResumesOnlyRecordedCalls`와 `LinuxI386Execution.WaitEventResumesOnlyRecordedCalls`는 이벤트 깨우기와 신호 깨우기를 재생하고 이어지는 중단 준비를 요구합니다. 빠지거나 예상치 못하거나 반복된 `schedule`은 실행을 멈춥니다. `LinuxKernelExecution.DriverPolicyOnlyAnswersExplicitRescheduleCheck`와 i386 대응 테스트는 명시적 `need_resched`가 false일 때만 재스케줄 검사에 답합니다.

`ARM32_DirectCalls.AJoinConsultsAnUnnamedThumbCallee`는 합류한 M-profile 반환 레지스터가 이름 없는 Thumb 피호출 함수에 대해 입력이 없는지 또는 R0 입력 하나인지를 조회할 수 있는지, 그리고 보조 인수 레지스터가 합류할 때 명시 R0 준비가 여전히 하한인지 확인합니다. `HighControlFlowSemantics.PositiveBoundAndUnitLatchMakeOneSignedTest`는 양의 부호 있는 상한과 단위 래치에서 하나의 부호 있는 루프 검사를 복구합니다. `HighValueForward.ALoopLimitAndASampledBitKeepSeparateExits`는 시간 초과를 이미 포착한 표본의 마스크된 상태 검사와 분리합니다. `HighSourceExpressions.SeparateVoidReturnsKeepTheirInstructionSites`는 서로 다른 명령 위치에 두 개의 빈 void 반환을 유지합니다. `HighSourceExpressions.CommonTerminalCallUsesTheValueActuallyPublished`는 슬롯을 다시 읽지 않고 가드된 게시 호출 하나를 공유합니다. `MedParameterEntry.AByteCursorStartsAtOneIntactParameter`는 하나의 완전한 진입 매개변수에서 시작한 바이트 커서가 그 입력을 바이트 포인터로 좁힐 수 있는지 확인합니다. `LinuxKernelExecution.GPIOTransactionsCheckLifetimeAndABI`와 `LinuxI386Execution.GPIOTransactionsCheckLifetimeAndABI`는 순서 있는 GPIO 소비자 호출, 살아 있는 기술자, 관리 또는 비관리 해제를 맞춥니다. `LinuxKernelExecution.DeviceProbeErrorsRetainErrnoAndReason`와 `LinuxI386Execution.DeviceProbeErrorsRetainErrnoAndReason`는 원래 errno, 선택적 `-ENOMEM` 로그, 지연 프로브 이유를 유지합니다. `LinuxKernelExecution.NetworkLogsRetainTheInterfaceAndPriority`와 `LinuxI386Execution.NetworkLogsRetainTheInterfaceAndPriority`는 원래 인터페이스 포인터, 우선순위, 디버그 기술자를 유지합니다. `LinuxKernelExecution.DeviceTreeSharesRawCellsAcrossTypedHelpers`, `LinuxKernelExecution.DeviceTreeSharesReadOnlyStringsAcrossAPIs`, `LinuxKernelExecution.DeviceTreeBoundsOutputsAndKeepsNodesDistinct`, `LinuxI386Execution.DeviceTreeSharesRawCellsAcrossTypedHelpers`, `LinuxI386Execution.DeviceTreeSharesReadOnlyStringsAcrossAPIs`, `LinuxI386Execution.DeviceTreeBoundsOutputsAndKeepsNodesDistinct`, `LinuxI386Execution.DeviceTreeRejectsWideAndErrorHandles`는 i386 스택과 포인터 너비를 포함한 장치 트리 ABI를 확인합니다.

오브젝트 검사기의 `test_unreal_prefix_evidence_is_shared_and_read_only`와 `test_unreal_manifest_preserves_declared_version`는 Unreal 직렬화 접두어, 매니페스트 선언, 읽기 전용 보고를 맞춥니다. `HighSourceExpressions.AGuardedCursorKeepsTheFinalStoreOnZeroTrips`는 0회 여정에서도 최종 종료 저장을 유지합니다. `LLVMCSourcePointers.AddressArithmeticCanWrapBeforeTheNullTest`는 널 검사 전의 주소 덧셈이 레코드를 읽지 않고 되감을 수 있는지 확인합니다. `NeverDArm64LinuxGKI`는 EFI 스텁 유무와 관계없이 arm64 이미지 복구를 확인합니다. `--list-dtbs`는 오버레이를 적용하기 전에 기본 트리와 오버레이 항목을 나열합니다.

`MedParameterEntry.AStackArgumentCanAdvanceInItsIncomingSlot`는 스택 인수가 자체 진입 슬롯에서 전진할 수 있는지 확인합니다. `MedParameterEntry.AWordReadBackThroughAnIntegerUpdateHasOneElementType`는 정수 갱신을 통해 다시 읽은 워드가 하나의 원소 형식만 갖는지 확인합니다. `FastPrototype.KernelStatusNeedsIndependentResultsAndFourBytes`는 커널 상태 인식에 독립 결과와 4바이트 폭이 필요함을 확인합니다. `MedConstantPropagation.FixedMIPSAccessRebasesOnlyTheMemoryOperand`는 고정 MIPS 접근의 메모리 피연산자만 재배치합니다. `MIPSEntryGP.ALocalPageRetainsTheWritableWordAndItsStorage`는 쓰기 가능한 GOT 워드와 그 저장을 유지합니다. `LinuxI386Execution.FSImportsPersistAcrossNestedCalls`는 중첩 호출 사이의 FS 가져오기를 확인합니다. `UnicornI386.SavedFSBaseRetainsAll32Bits`는 32비트 FS 기준을 모두 유지합니다. `I386CallContract.ARegisterCanReloadItsCallTargetAboveTheArguments`는 인수 위에서 호출 대상을 다시 적재합니다. `X86SEHDisplay.ALeafCanKeepThePointerItReadBeforeReplacingIt`는 교체 전에 읽은 포인터를 유지합니다. `X86SEHDisplay.AWrapperCallsOnlyTheCallbackGivenAtThisSite`는 이 지점에 주어진 콜백만 호출합니다. `CSourcePresentation.Win32PrintfConsumesBothWordsBeforeTheNextArgument`는 다음 인수 전에 printf의 두 워드를 소비합니다. `SEHSourceRuns.AnAlignedFilterSeesTheSlotAtTheFaultingLoad`는 Win32에서 정렬된 필터를 실행합니다. `test_matching_a_package_counts_missing_and_ambiguous_files_without_loading_modules`는 모듈 패키지 인덱스를 미리 봅니다. `test_raw_dtb_block_padding_is_outside_the_last_tree`는 원시 DTB 블록 채움을 마지막 트리 밖에 둡니다. `test_kernel_and_properties_share_the_package_budget`는 커널과 장치 트리가 아카이브 예산을 공유하는지 확인합니다. `test_stack_offset_names_use_the_displayed_frame_slots`는 표시된 스택 슬롯으로 지역 변수를 이름 짓습니다.

`ARM32_DirectCalls.ALoopTestCarriesThePreviousCallsClobber`는 루프 검사가 이전 호출의 R1 파괴를 R0 준비로 옮길 수 있는지 확인합니다. `FastPrototype.AReadAfterACallRespectsTheRenderedVoidReturn`는 호출 뒤 읽기가 렌더된 void 반환을 존중하는지 확인합니다. `HighFrameStoreForwarding.RetainsTheHomeOfSuccessiveInPlaceUpdates`는 연속 제자리 갱신의 프레임 본거를 유지합니다. `HighControlFlowSemantics.OnlyOneLatchArmRetriesTheHeader`는 한 팔만 재시도할 때 루프 머리를 유지합니다. `HighControlFlowSemantics.UpdatedResultKeepsItsSharedReload`는 공유 재적재를 합류에 남깁니다. `HighValueForward.AGuardedRetryCallsOnlyForPresentCells`는 셀이 있을 때만 보호된 재시도를 호출합니다. `HighValueForward.ALogicalDiamondMaterializesOneTruthValue`는 상보 상수를 하나의 진리값으로 만듭니다. `MIPSSourceFrame.AShortLoadReadsTheStartOfTheStoredWord`는 저장된 워드의 시작 바이트에서 짧은 로드를 읽습니다. `I386CallContract.AFormatArgumentCanBeReloadedFromAnAdjacentLocal`는 인접 지역 변수에서 형식 인수를 다시 적재합니다. `CSourcePresentation.WindowsPrintfCanAlsoPrintTheFormatAddress`는 형식 리터럴과 전체 배열 주소를 함께 인쇄합니다. `LinuxI386Execution.DriverRegistrationSerialDriverLifetime`와 `LinuxI386Execution.DriverRegistrationUSBSerialArray`는 i386 직렬 TTY와 USB 직렬 등록을 확인합니다. `test_request_names_prefer_real_modules_and_verify_alias_only_selections`는 실제 모듈 이름을 우선합니다. `test_i386_tty_preparation_checks_guest_width_and_ordered_records`는 게스트 폭으로 i386 TTY를 준비합니다.

`MedParameterEntry.AnIndexedByteScanCanStartAtASpilledParameter`는 인덱스 바이트 스캔이 저장된 인수에서 시작할 수 있는지 확인합니다. `HighControlFlowSemantics.CountdownRetriesDoNotConsumeAnItem`는 카운트다운 재시도를 소비 변 밖에 둡니다. `HighValueForward.AZeroTestSelectsTheIntegerLiteralAtTheJoin`는 합류에서 제로 검사로 정수 리터럴을 고릅니다. `RegistrationInstructionRange.AFilterCanFollowAnIndependentCallee`는 독립 피호출자 뒤에 필터가 올 수 있게 합니다. `MIPSN32Calls.PointerSpillsPreserveTheIncomingLinkAcrossCalls`는 증명 실패 시 `tryConvert` 진단을 확인합니다. `MIPSSourceReturnTargets.PrivateSpillNeedsEveryCalleesStackBoundary`는 공간만 예약한 리프가 여전히 스택 경계를 만족하는지 확인합니다. `LinuxKernelExecution.ClockTransactionsCheckReferencesAndABI`와 `LinuxI386Execution.ClockTransactionsCheckReferencesAndABI`는 클록 소비자 호출을 재생합니다. `TTYBaudTests.test_requires_a_backend_and_the_kernel_encoder`는 `--tty-baud`에 백엔드와 커널 인코더를 요구합니다. `test_documented_clock_enable_failure_releases_preparation`는 `clk_enable` 실패 뒤 준비 참조를 해제합니다. `test_clock_observations_match_lifetime_and_guest_word_size`는 수명과 게스트 워드 폭을 대조합니다.

`HighControlFlowSemantics.MixedTerminationIsLocalToTheProvenCall`는 종료 증명을 증명된 호출에만 둡니다. `HighControlFlowSemantics.ReturnCopiesCanEndAtTheirRegisterPhi`는 반환 복사가 레지스터 PHI에서 끝날 수 있게 합니다. `HighControlFlowSemantics.ACheckedSentinelInitializesTheResult`는 검사된 보초로 결과를 초기화합니다. `HighValueForward.AFailedGuardAndAnEmptyRangeKeepTheResultZero`는 가드 실패와 빈 범위에서 결과를 0으로 유지합니다. `HighValueForward.AGuardedStatusReadOnlyCallsOnTheFailurePath`는 실패 경로에서만 보호된 상태 읽기를 호출합니다. `FastPrototype.PointerResultNeedsTheReturnedAddressAndAFullWrite`는 포인터 결과 인식에 반환 주소와 전체 쓰기를 요구합니다. `X86SEHDisplay.ASecondCallbackCanRestoreTheInitialTarget`는 두 번째 콜백이 초기 대상을 복원할 수 있는지 구분합니다. `HighCIntegerWidths.SignedWordArithmeticNeedsOnlyIntegerTypes`는 부호 있는 워드 산술이 정수 형식만 쓰는지 확인합니다. `MIPSScalarCalls.DirectTailAtAnotherEntryKeepsThePhysicalLink`는 다른 진입의 직접 꼬리 호출에서 물리 링크를 유지합니다. `LinuxFileNamespace.FallocateTracksReservedPagesSeparatelyFromData`는 예약 페이지를 데이터와 따로 추적합니다. `AndroidPoll.FallocateUsesBothBionicAliases`는 두 Bionic 별칭을 모두 사용합니다. `LinuxKernelExecution.RegulatorConsumersTrackOwnershipAndRanges`와 `LinuxI386Execution.RegulatorConsumersTrackOwnershipAndRanges`는 단건 전원 소유와 범위를 추적합니다. `LinuxKernelExecution.RegulatorBulkChecksSupplyArrayAndLifetime`와 `LinuxI386Execution.RegulatorBulkChecksSupplyArrayAndLifetime`는 일괄 전원 배열과 수명을 확인합니다. `test_documented_regulator_failure_keeps_the_group_disabled`는 활성화 실패 뒤 그룹을 비활성으로 유지합니다.

`HighValueForward.AFinalCallCannotFollowAProvedStop`는 증명된 중지 뒤에 최종 호출을 두지 않습니다. `HighValueForward.EachCheckedCallCanFinishItsOwnCleanup`는 검사된 각 호출이 자체 정리를 끝내게 합니다. `HighValueForward.AStoreAndItsChangeFlagShareTheGuard`는 저장과 변경 플래그가 가드를 공유하게 합니다. `HighValueForward.ProtectedResultsKeepTheTestAfterEveryLastValue`는 각 최종 값 뒤에 보호 검사를 남깁니다. `HighValueForward.AFinalRetryReturnsItsChosenWord`는 최종 재시도에서 선택한 워드를 반환합니다. `LinuxKernelExecution.BufferedFirmwareKeepsCallerOwnership`와 `LinuxI386Execution.BufferedFirmwareKeepsCallerOwnership`는 버퍼 펌웨어의 호출자 소유를 유지합니다. `LinuxKernelExecution.FirmwareCallbacksResumeTheCorrectGate`와 `LinuxI386Execution.FirmwareCallbacksResumeTheCorrectGate`는 올바른 문에서 펌웨어 콜백을 재개합니다. `test_firmware_reads_only_selected_files_and_slices`는 선택한 파일과 조각만 읽습니다. `test_firmware_file_is_embedded_before_guest_execution`는 게스트 실행 전에 펌웨어 파일을 넣습니다. `NeverDGameBoyAdvanceTests`와 `GameBoyAdvancePipeline`는 카트리지 인식과 ARM/Thumb 교환을 검사합니다. `ObjectInspector.CartridgeHeaderUsesTheActualResetTarget`는 실제 리셋 대상을 사용합니다. `ObjectInspector.UnrealImportSymbolEvidenceIsRowEvidence`와 `ObjectInspector.UnrealExportSymbolEvidenceIsRowEvidence`는 Unreal 심볼 증거를 행에 남깁니다.

`LinuxKernelExecution.ResetControlsCheckSharedCountsAndGetterABIs`와 `LinuxI386Execution.ResetControlsCheckSharedCountsAndGetterABIs`는 리셋 제어의 공유 카운트와 가져오기 ABI를 확인합니다. `HighSourceExpressions.FirstTripEstablishesTheLastValue`는 0 인덱스가 첫 종료를 도달 불가로 증명할 때 루프 전달 값의 첫 대입을 복원합니다. `FastAArch64.OnlyAVerifiedKernelWarningResumesInsideItsFunction`는 검증된 커널 경고에서만 재개합니다.

`AHandlerForwardsTheSamePairAsTheProtectedCall`는 PHI 입력을 뒤집은 Win32 합류를 확인합니다. `SEHSourceRuns.AdjustingTheResultKeepsTheArgumentsOfTheCallback`는 Win32와 Win64에서 세 최적화 수준으로 실행합니다. `AForwardedPairReturnsBothWordsAcrossAnIndirectCall`, `AForwardedPairKeepsAlignedActivationsSeparate`, `AForwardedPairCanUseReservedOutgoingWords`는 전달 결과 쌍의 인자 순서, 정렬 활성화, 예약 송신 워드를 확인합니다. `LinuxFileNamespace.PathHandlesRespectTheLookupAndFlagContracts`와 `LinuxFileNamespace.PathHandlesCannotBecomeDataDescriptors`는 경로 서술자의 탐색, 플래그, 데이터 연산 거부를 확인합니다. `LinuxPIDFDProcess.PathDescriptorsRetainNamesAndSkipDataOperations`는 경로 이름을 유지하고 데이터 연산을 건너뜁니다. `AndroidPoll.PathDescriptorsUseBionicOpenAndOpenAtAliases`는 Bionic의 open과 openat 별칭으로 경로 서술자를 사용합니다.

`HighSourceExpressions.ClonedLiteralKeepsTheOriginalReturn`, `HighSourceExpressions.TheEarlyReleaseReturnsOnItsOwnEdge`, `HighSourceExpressions.AGuardedActionSharesItsLiteralExit`는 리터럴 출구, 조기 해제, 가드된 동작을 확인합니다. `HighSourceExpressions.AGuardedSentinelTestsTheWordJustRead`는 보초 순회의 첫 읽기와 마지막 읽기를 남깁니다. `ReturnContracts.ATailCanForwardAnOmittedStackCheck`는 직접 꼬리 전송이 생략된 스택 검사를 돌려줄 수 있는지 확인합니다. `FastPrototype.KernelCheckedStatusSurvivesAnUnusedCall`는 쓰이지 않는 arm64 커널 상태 결과를 남깁니다. `GameBoyAdvance.MultibootRequiresTheRamPlacement`는 멀티부트 프로그램을 작업 RAM에 두도록 요구합니다. `GameBoyAdvance.CartridgeIOCanOverrideTheROMBytes`와 `FastARM.CartridgeDataPortIsNotAnImmutableNumber`는 카트리지 GPIO 로드를 동적으로 유지합니다. `CSourcePresentation.RelocatedSlotsShareAnUnnamedWritableArray`와 `SEHSourceRuns.ACallbackWritesThroughARelocatedTable`는 재배치 포인터 표로만 도달하는 쓰기 가능 PE 데이터를 확인합니다. `LinuxFileNamespace.CreationQuerySurvivesNameLossAndDescriptorReuse`, `LinuxPIDFDProcess.CreationQueryTracksWhichOpenCreatedTheFile`, `AndroidPoll.CreationQueryFollowsTheSelectedKernel`는 `F_CREATED_QUERY`를 확인합니다. `LinuxFileNamespace.OrdinaryOpenFlagsCheckOnlyTheLastSymlink`, `LinuxPIDFDProcess.OrdinaryOpenFlagsPreserveLookupErrors`, `AndroidPoll.OrdinaryOpenFlagsKeepBionicErrnoAndStatus`는 일반 열기 플래그를 확인합니다.

`HighCIntegerWidths.ADeadFetchStillAddsExactlyOnce`는 옛 값을 버려도 가져온 뒤 더하기를 정확히 한 번만 실행합니다. `ReturnContracts.AnImportedTailDefinesOnlyItsDeclaredResult`는 가져온 꼬리 전송이 선언된 결과만 정의하는지 확인합니다. `SysVCallContract.AProbedStackStillHasARegisterSaveArea`는 스택 탐침 뒤에도 레지스터 저장 영역을 남깁니다. `HighSourceExpressions.ExclusiveFinalizersReturnTheirOwnCall`는 배타 종료 경로가 자기 호출을 반환하는지 확인합니다. `FastPrototype.RecordMemberAccessDoesNotRetypeTheReceiver`는 멤버 접근으로 수신자 형식을 바꾸지 않습니다. `LLVMCSourcePointers.ConstantPointerStorageKeepsWritableTargets`와 `LLVMCSourcePointers.ConstantObjectAddressesCrossOpaquePointerUses`는 LLVM C 포인터 한정을 확인합니다. `FastARM.DeviceReadsAndWritesAreSeparateStatements`와 `GameBoyAdvance.DeviceMemoryRequiresAPlatformAndAnOverlappingByte`는 GBA 장치 접근을 관찰 가능하게 유지합니다. `LinuxFileNamespace.MemFDRequiresPositiveBoundedReservations`, `LinuxFileNamespace.MemFDNamesAreBoundedDisplaysAndNeverPaths`, `LinuxFileNamespace.MemFDWritesTouchTimesBeforeCheckingSeals`, `LinuxFileNamespace.MemFDSealsCoverVectorsAndPartialPages`, `LinuxPIDFDProcess.MemFDSealsAndAllocationFollowTheGuestPage`, `AndroidPoll.MemFDUsesRawAndVariadicSyscallRoutes`는 익명 메모리 파일을 확인합니다. `LinuxKernelExecution.RuntimePMReadsInlineUpdatesAndCommitsTogether`와 `LinuxI386Execution.RuntimePMReadsInlineUpdatesAndCommitsTogether`는 런타임 전원 관리를 재생합니다.

`LinuxFileNamespace.OpenAt2ChecksSizedArgumentsBeforeNames`, `LinuxFileNamespace.OpenAt2WalksCatalogueLinksWithinTheSelectedRoot`, `LinuxPIDFDProcess.OpenAt2UsesTheGuestRootAndStrictArguments`, `AndroidPoll.OpenAt2SharesRawAndBionicSyscallResolution`는 `openat2`를 확인합니다. `FastARM.OnlyARM7RotatesTheAlignedWord`와 `GameBoyAdvancePipeline.MemoryProfileFollowsTheSelectedImage`는 ARM7TDMI 비정렬 전송을 확인합니다. `FastX86Vector.ConcurrentPagesKeepTheirOwnVectorWidths`는 동시 페이지가 각자 벡터 폭을 유지하는지 확인합니다. `LLVMCSourcePointers.CallsTakeAnAddressInAQualifiedRecord`는 호출이 한정 레코드의 주소를 받는지 확인합니다.

`FastARM.SignedHalfwordUsesOneByteAtAnOddAddress`는 ARM7TDMI가 홀수 주소에서 부호 있는 바이트 하나만 읽는지 확인합니다. `FastARM.AVariableLaneKeepsEachDeviceRead`는 가변 레인이 각 장치 읽기를 남기는지 확인합니다. `MedParameterEntry.ANullTestNeitherProvesNorConflictsWithAForwardedObject`는 전폭 널 검사가 전달 객체를 증명하지도 부정하지도 않는지 확인합니다.

`test_plain_cartridge`는 경량 진입점이 유효한 카트리지를 직접 처리하는지 확인합니다. `test_cartridge_rotated_function_pointer`, `GameBoyAdvancePipeline.LiteralRangeCoversOnlyTheBusBytes`, `GameBoyAdvancePipeline.ExchangeUsesTheRotatedWordOfTheBusRead`는 회전된 리터럴을 통한 분기를 확인합니다. `SysVCallContract.TheMessageAndItsSubstitutionHaveSeparateEvidence`는 메시지와 치환 값의 근거를 따로 확인합니다. `LocalTypesDebugContext.PointerFieldsKeepOnlyImmediatePointeeQualifiers`와 `LLVMCSourcePointers.HighCCapturesAQualifiedMemberAcrossACall`는 한정된 포인터 필드를 확인합니다.

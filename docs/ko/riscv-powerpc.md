**언어**: [English](../riscv-powerpc.md) | [简体中文](../zh-CN/riscv-powerpc.md) | [繁體中文](../zh-TW/riscv-powerpc.md) | [日本語](../ja/riscv-powerpc.md) | [한국어](riscv-powerpc.md) | [Français](../fr/riscv-powerpc.md) | [Deutsch](../de/riscv-powerpc.md) | [Español](../es/riscv-powerpc.md) | [Italiano](../it/riscv-powerpc.md) | [Русский](../ru/riscv-powerpc.md) | [العربية](../ar/riscv-powerpc.md)

[← 문서 색인](README.md)

# RISC-V와 PowerPC ELF 분석

> 이 페이지는 [영문 가이드](../riscv-powerpc.md)를 요약한 번역본입니다. 지원하는 프로필, ABI 규칙, 커버리지, 검증 명령을 담았으며, 명령어별 의미 세부 사항은 영문 가이드를 참고하세요.

## 실험적 ELF 프로필

| ELF 머신 | 클래스와 바이트 순서 | 정수 인수와 반환값에 쓰는 ABI | 인코딩 |
| --- | --- | --- | --- |
| RISC-V | ELF32, 리틀 엔디언 | ILP32, a0–a7, 워드 결과는 a0, 더블워드 결과는 a0/a1 | RV32I, M, A, 정수 C, Zcb, Zba, Zbb, Zbs, Zbkb, Zicond, Zicntr 기본 카운터와 Zihpm 하드웨어 성능 카운터 읽기, 머신 카운터 및 정보 읽기, misa 접근 |
| RISC-V | ELF64, 리틀 엔디언 | LP64, a0–a7, 결과는 a0 | RV64I, M, A, 정수 C, Zcb, Zba, Zbb, Zbs, Zbkb, Zicond, Zicntr 기본 카운터와 Zihpm 하드웨어 성능 카운터 읽기, 머신 카운터 및 정보 읽기, misa 접근 |
| RISC-V | ELF32 또는 ELF64, 리틀 엔디언 | ILP32D 또는 LP64D, 부동소수점 인수 레지스터 8개와 부동소수점 결과 레지스터 2개 | 정수 프로필에 더해 스칼라 F/D 산술, 변환, 비교, 부호 주입, 레지스터와 메모리 간 전송, 압축 부동소수점 메모리 형식, 부동소수점 제어/상태 레지스터 |
| PowerPC | ELF32, 빅 엔디언 또는 리틀 엔디언 | 클래식 System V, r3–r10, 워드 결과는 r3, 더블워드 결과는 r3/r4 | 고정 폭 스칼라 하위 집합과, VMX의 모듈로 산술, 워드 캐리 아웃, 비트 단위 논리 연산, 부호 있는/없는 레인 최소/최대, 반올림 평균, 부호 없는 바이트·하프워드·워드 포화 덧셈과 뺄셈 |
| PowerPC64 | ELF64, 빅 엔디언 또는 리틀 엔디언 | ELFv1 또는 명시적 ELFv2, r3–r10, 결과는 r3 | 클래식 스칼라, POWER10 접두 고정소수점 형식, VMX의 모듈로 산술, 워드 캐리 아웃, 비트 단위 논리 연산, 부호 있는/없는 레인 최소/최대, 반올림 평균, 부호 없는 바이트·하프워드·워드 포화 덧셈과 뺄셈 |

### RISC-V

- **클래스, ABI, 확장 증거.** ELF 클래스가 XLEN을 정하고, 부동소수점 ABI 플래그가 정수 호출 규약과 배정밀도 부동소수점 호출 규약 중 무엇을 쓸지 정합니다. 명시적인 ISA 속성이 있는 배정밀도 부동소수점 이미지는 D를 알려야 합니다. 로더는 정규화된 `Tag_RISCV_arch` 속성을 읽어 M, A와 그 정수 하위 확장을 판단합니다. Zmmul은 곱셈을, Zaamo는 원자적 read-modify-write 연산을, Zalrsc는 load-reserved/store-conditional을 허용합니다. LLVM 함수는 Zca만 있는 이미지에서의 Zca를 포함해 증거가 있는 기능을 유지합니다. 명시적인 스택 정렬은 D 변형을 포함해 16바이트 ILP32/LP64 규약과 일치해야 합니다. RVC ELF 플래그나 C/Zca 속성 중 하나만 있어도 하프워드 명령 경계가 허용되며, 확장 증거가 없으면 디코더는 기본 정수 프로필을 사용합니다. 하프워드 주소에서는 16비트 명령 뒤에 32비트 명령이 올 수 있고, lifter는 링크 주소에 물리 명령 길이를 사용합니다.
- **부동소수점.** 배정밀도 부동소수점 ABI는 이름이 있는 부동소수점 값을 `fa0`–`fa7`에 담아 전달하고, 정수 인수는 독립적으로 `a0`–`a7`을 소비합니다. 조건을 만족하는 멤버 1개 또는 2개짜리 레코드는 두 레지스터 파일을 모두 쓸 수 있고, 이름 없는 가변 인수는 정수 규약을 따릅니다. 단정밀도 레지스터 값은 64비트 부동소수점 레지스터 파일에서 NaN-boxing되며, 로드, 스토어, 원시 레지스터 이동은 페이로드 비트를 유지하고, 부호 주입은 좁은 피연산자의 boxing을 검사합니다. 스칼라 F/D 산술은 표준 반올림 모드 다섯 가지를 지원하며, 동적 반올림 명령은 `frm`을 읽습니다. 산술, 제곱근, 융합 곱셈-덧셈, 변환, 비교는 해당하는 예외를 `fflags`에 누적합니다. CSR 읽기, 교환, 비트 설정, 비트 해제는 `fflags`, `frm`, 그리고 이 둘을 공유 표현으로 담는 `fcsr`에 접근합니다. 구체 에뮬레이터는 명시적인 초기 FCSR을 받고, 네이티브 RISC-V 출력은 이 연산들을 게스트의 부동소수점 환경에서 실행합니다.
- **비트 조작과 압축 형식.** 각 확장은 ELF의 ISA 속성으로 선택됩니다.
  - Zba 1.0은 XLEN 폭의 시프트-덧셈 형식 세 가지를 활성화합니다. RV64에서 `add.uw`, `sh1add.uw`, `sh2add.uw`, `sh3add.uw`, `slli.uw`는 연산 전에 첫 번째 소스 워드를 제로 확장합니다.
  - Zbs 1.0은 단일 비트의 해제, 추출, 반전, 설정을 레지스터 형식과 즉시값 형식으로 활성화합니다.
  - Zbb 1.0은 피연산자를 보수로 쓰는 논리 연산, 부호 있는/없는 최소/최대, 회전, 제로 카운트와 인구수 카운트, 부호 및 제로 확장, `orc.b`, `rev8`까지 추가합니다.
  - Zbkb 1.0은 ELF가 Zbkb만 선언한 경우 `andn`, `orn`, `xnor`, `rev8`, `rol`, `ror`, `rori`를 허용하고, 레지스터 패킹(`pack`, `packh`, RV64에서는 `packw`도), `brev8`, RV32의 `zip`과 `unzip`을 추가합니다.
  - Zcb 1.0은 압축된 바이트·하프워드 전송 `c.lbu`, `c.lhu`, `c.lh`, `c.sb`, `c.sh`와 `c.zext.b`, `c.not`을 추가합니다. Zbb가 있으면 `c.sext.b`, `c.zext.h`, `c.sext.h`도 제공하고, Zba가 있는 RV64에서는 `c.zext.w`를 쓸 수 있으며, M이나 Zmmul 중 하나만 있어도 `c.mul`이 활성화됩니다. ELF의 ISA 속성은 Zcb와 그 압축 기반(Zca 또는 C)을 밝혀야 합니다.
  - Zicond 1.0은 `czero.eqz`와 `czero.nez`를 추가합니다. 링크된 ELF 입력에는 `zicond1p0` ISA 속성이 필요하고, 다시 빌드한 LLVM 함수는 `+zicond`를 유지합니다.
- **카운터와 머신 레지스터.** Zicntr 2.0 ELF 속성이 있으면 `rdcycle`, `rdtime`, `rdinstret` 명령은 사이클, 실시간, 리타이어된 명령 카운터에서 XLEN 비트를 읽습니다. RV32는 하위 32비트를 읽고, 상위 32비트에는 `rdcycleh`, `rdtimeh`, `rdinstreth`를 사용합니다. 읽기 전용 형식 네 가지는 rs1=x0인 `csrrs`와 `csrrc`, 그리고 즉시값이 0인 `csrrsi`와 `csrrci`입니다. 소스 필드가 0이 아니면 이 읽기 전용 CSR에 쓰기를 요청하는 것이 되며, `csrrw`와 `csrrwi`도 마찬가지입니다. 네이티브 C와 LLVM은 게스트 CSR을 읽고, LowIR 에뮬레이션은 `setRISCVCounterReader`로 설치한 소스를 명령마다 한 번 호출하며 선택한 카운터를 쓸 수 없으면 멈춥니다. Zihpm 2.0 속성이 있으면 같은 네 가지 형식으로 `hpmcounter3`부터 `hpmcounter31`까지(RV32에서는 `hpmcounter3h`부터 `hpmcounter31h`까지도) 읽습니다. LowIR은 `setRISCVHPMReader`에 관측을 요청하며, 소스가 없거나 관측을 쓸 수 없으면 에뮬레이션은 그 읽기 시점에 멈춥니다. Zicsr 2.0이나 그것을 함의하는 허용된 확장이 있으면 읽기 전용 형식은 `setRISCVMachineCSRReader`로 설치한 콜백을 통해 `misa`, `mvendorid`, `marchid`, `mimpid`, `mhartid`, `mconfigptr`뿐 아니라 머신 카운터 `mcycle`과 `minstret`도 읽습니다(RV64에서는 64비트 전체, RV32에서는 하위 워드이며, 상위 워드는 `mcycleh`와 `minstreth`로 읽습니다). ID 전용 콜백 `setRISCVMachineIDReader`는 계속 식별 레지스터 다섯 개를 제공하고, 접근할 수 없는 CSR은 대상 레지스터에 쓰기 전에 에뮬레이션을 멈춥니다. `setRISCVMISA`는 hart 값과, `misa` 쓰기에 대해 유효한 WARL 값과 명령 정렬을 제안하는 함수를 설정하며, 거부된 접근은 두 레지스터를 모두 그대로 둡니다. LowIR은 `setRISCVMachineCounterUpdater`를 통해 `mcycle`과 `minstret`을 원자적으로 갱신한다. RV32에서는 선택한 상위 또는 하위 32비트만 바꾼다.
- **PLT.** 링크된 RV32와 RV64 실행 파일 및 공유 라이브러리는 기본 psABI PLT를 지원합니다. 로더는 프로그램의 동적 테이블에서 `R_RISCV_JUMP_SLOT`을 읽습니다. 외부 호출을 지목하기 위해, PLT 항목이 그 슬롯을 로드하는지, 그리고 PLT0 항목이 지연 바인딩을 위해 같은 재배치 인덱스를 계산하는지 검사합니다. 섹션 헤더가 제거되어 있어도, 링커 완화(relaxation)가 켜져 있든 꺼져 있든 동작합니다. 변형 호출 규약과 랜딩 패드가 있는 PLT는 이 프로필 범위 밖입니다.

### PowerPC

| PowerPC ABI | 허용 조건과 링크 |
| --- | --- |
| PPC32 System V | ELF32이고 프로세서 플래그가 0입니다. 아홉 번째 정수 인수는 진입 시 호출자 스택 포인터보다 8바이트 위에서 시작합니다. 모듈 간 호출은 secure PLT나 클래식 BSS-PLT를 사용합니다. |
| PPC32 EABI | 지원하지 않습니다. 임베디드 플래그와 VLE 실행 영역은 허용 단계에서 실패합니다. |
| PPC64 ELFv2 | 두 바이트 순서 모두에서 ABI 플래그 2가 필요합니다. 아홉 번째 정수 인수는 오프셋 96에서 시작합니다. 함수 심볼이 로컬 진입점과 r2 보존 여부를 지정합니다. 진입점이 두 개인 함수에 대한 전역 호출은 그 주소를 r12에 담아 전달하고, 로컬 호출은 피호출자의 TOC를 r2에 담아 전달합니다. |
| PPC64 ELFv1 | 링크된 이미지는 할당된 `.opd` 섹션, 또는 짝을 이루는 `DT_PPC64_OPD`와 `DT_PPC64_OPDSZ` 태그로 디스크립터 테이블을 식별합니다. 두 바이트 순서 모두에서 플래그 0과 1이 이 레이아웃을 허용합니다. 아홉 번째 정수 인수는 오프셋 112에서 시작합니다. |

- **PPC32 PLT.** 로더는 런타임 재배치 테이블에서 `R_PPC_JMP_SLOT`을 읽습니다. `DT_PPC_GOT`가 있으면 secure PLT 슬롯은 4바이트 함수 포인터를 담고, 로더는 스텁의 r11 로드와 CTR을 통한 마지막 전송을 대조합니다. 클래식 BSS-PLT에서는 런타임 링커가 항목에 명령을 쓰며, 그 재배치 순번이 항목의 주소와 크기를 결정합니다. 두 레이아웃 모두 섹션 헤더를 제거한 링크된 이미지에서 임포트를 복원합니다.
- **ELFv2.** 함수 포인터는 전역 진입점을 가리킵니다. 로더는 `st_other`에서 로컬 진입점 오프셋을 읽고 전역 프롤로그를 따라가 그 함수의 TOC를 판단하며, 탐색 단계에서는 두 진입점에 하나의 함수 정체성을 부여합니다. MedIR은 로컬 호출에서 들어오는 r2를, 별개의 전역 진입점으로의 호출에서 r12를 검사합니다. PLT 슬롯은 8바이트 함수 포인터를 담습니다. 로더는 스텁의 r12 로드와 CTR을 통한 전송을 런타임 `R_PPC64_JMP_SLOT`과 대조하고, MedIR은 24(r1)에서의 r2 저장과 호출 뒤에 도달하는 재로드를 모델링합니다. 두 소스 백엔드는 모두 피호출자의 이름을 내보내므로, 네이티브 링커가 진입점을 고르고 다시 빌드한 바이너리에서 제공자의 TOC를 설정할 수 있습니다.
- **ELFv1.** 함수 포인터는 디스크립터의 주소입니다. 로더는 그 주소를 유지하고, 디스크립터의 코드 주소, TOC, 선택적 정적 체인을 타깃 바이트 순서로 읽습니다. 스트립된 테이블에는 24바이트 항목과 환경 워드를 생략한 16바이트 항목이 섞여 있을 수 있으며, 로더는 레이아웃이 유일하고 각 항목의 대상이 실행 가능할 것을 요구합니다. CTR을 통한 디스크립터 호출은 같은 디스크립터에서 로드한 코드, TOC, 정적 체인을 사용합니다. 링크된 실행 파일은 `--emit-relocs`로 재배치 증거를 유지할 수 있고, 재배치되지 않은 디스크립터 값 초기화자를 거친 호출은 누락된 재배치를 보고합니다. PLT 호출에서는 로더가 실행 가능한 스텁을, 런타임 `R_PPC64_JMP_SLOT` 재배치가 가리키는 인라인 디스크립터와 짝짓습니다. GNU ld는 `R_PPC64_TOCSAVE`로 r2 저장을 호출자의 프롤로그로 옮길 수도 있고, GNU 멀티 TOC 스텁은 호출자의 r2를 40(r1)에 저장합니다. 해석되지 않은 디스크립터 대상, 모호한 TOC, 인식할 수 없는 저장/복원 시퀀스에는 추가 증거가 필요합니다. 두 바이트 순서 모두에서 `fast-decompile`은 설명자의 r2와 r11을 사용하며, 호출 시점의 r2가 일치할 때 TOC 상대 PLT의 대상 함수를 식별한다.
- **분기.** PPC32와 PPC64는 조건부 직접 호출(상대 및 절대), LR 또는 CTR을 통한 호출, CTR을 통한 조건부 점프를 리프트합니다. CTR을 통한 분기는 CTR의 하위 두 비트를 지우고, CTR을 바꾸지 않는 BO 인코딩을 요구합니다. 조건부 CTR 점프에서 LowIR은 레지스터 타깃과 폴스루를 유지하며, 소스와 LLVM 투영에는 증명된 로컬 분기 타깃 집합이 필요합니다. `isel`은 `mtctr` 전에 로컬 레이블 주소 중 하나를 고를 수 있습니다. 두 주소 모두 정렬 후에 검사되며, 선택 가능한 주소를 알 수 없으면 타깃 집합은 해석되지 않은 채로 남습니다.
- **플래그.** PPC64 산술은 흔히 쓰이는 CA, OV, SO 비트를 모델링합니다. XER 전체를 읽으려면 ISA 3.0 CA32 및 OV32 필드에 대한 프로세서 증거가 필요하며, 현재는 거부됩니다. 스칼라 인코딩과 플래그 정의는 ISA 2.07b와 3.1c 버전의 Book I, Book II를 따릅니다.
- **VMX.** 지원하는 연산은 바이트, 하프워드, 워드 레인의 부호 없는/있는 최소·최대(예: `vminub`와 `vmaxsw`. POWER8에서는 `vminud`, `vmaxud`, `vminsd`, `vmaxsd`가 추가됩니다), 모듈로 덧셈·뺄셈(`vaddubm`, `vadduhm`, `vadduwm`, `vsububm`, `vsubuhm`, `vsubuwm`. POWER8에서는 `vaddudm`과 `vsubudm`이 추가됩니다), 워드 캐리 아웃(`vaddcuw`와 `vsubcuw`), 128비트 논리 연산 `vand`, `vandc`, `vor`, `vxor`, `vnor`, 반올림 평균(`vavgub`, `vavguh`, `vavguw`, `vavgsb`, `vavgsh`, `vavgsw`, 양의 무한대 방향 반올림), 부호 없는 포화 덧셈 `vaddubs`, `vadduhs`, `vadduws`와 부호 없는 포화 뺄셈 `vsububs`, `vsubuhs`, `vsubuws`입니다. 합이 레인 최댓값을 넘거나 차가 0 미만이면 결과가 그 경계값으로 고정되며 스티키 VSCR[SAT] 비트가 설정되고, LowIR은 `getPowerPCVSCRSat`로 이를 노출합니다. 두 C 투영은 모두 AltiVec 캐리 내장 함수를 쓰고 LLVM IR은 해당 PowerPC intrinsic을 쓰므로, 캐리를 다시 컴파일하는 데 필요한 것은 VMX뿐입니다. 네이티브 LLVM 출력은 VSX를 끄고 AltiVec을 선택합니다. AltiVec ABI는 벡터를 v2부터 v13까지로 전달하고 벡터 반환값은 v2로 돌려줍니다.

## 분석 커버리지

| 단계 | RISC-V | PowerPC |
| --- | --- | --- |
| 식별 및 로드 | ELF 클래스, 머신, 플래그, 속성 | ELF 클래스, 머신, ABI 플래그, 바이트 순서 |
| 디코드 및 리프트 | 정수 ALU와 워드 연산, 로드/스토어, 분기, 점프, 곱셈/나눗셈, Zca와 Zcb 정수 압축 형식, 펜스, 원자 연산, 레지스터 패킹과 비트 순열, 기본 카운터와 하드웨어 성능 카운터 읽기, 머신 카운터 및 정보 읽기와 misa 접근, 스칼라 F/D 연산과 부동소수점 제어/상태 레지스터 | 정수 ALU, 부호 있는/없는 워드/더블워드 나눗셈, VMX 부호 없는 바이트·하프워드·워드 포화 덧셈·뺄셈, 바이트·하프워드·워드·더블워드 모듈로 덧셈·뺄셈, 부호 있는/없는 레인 최소/최대, 워드 캐리 아웃, 레인별 인구수 카운트, CR 비교와 비트 연산, LR/CTR 전송, 캐리 및 오버플로 형식, 회전/마스크, 일반·업데이트 형식·바이트 역순 로드/스토어, 예약과 배리어 |
| CFG 및 호출 규약 | 직접·간접 점프/호출, ra를 통한 반환, 정수 및 배정밀도 부동소수점 ABI 인수 레지스터 | 직접 분기와 조건부 분기, CTR 루프, 조건부 직접·간접 호출, CTR 점프와 보호된 LR 반환, 정수 레지스터 인수 |
| 소스와 LLVM | 검증된 정수 하위 집합과 스칼라 F/D 연산에 대한 HighC, LLVM IR, LLVM 기반 C(RISC-V 반올림과 FCSR 포함) | 검증된 PowerPC 하위 집합에 대해 타깃 바이트 순서로 동일한 단계 |
| 네이티브 재작성 | 지원하지 않음 | 지원하지 않음 |

- **32비트 타깃의 넓은 값.** 단독으로 선택되면, 직선형 RV32 또는 PPC32 리프 함수는 처음 두 인수 쌍으로 64비트 합을 구성할 수 있습니다. 두 결과 레지스터가 모두 해당하는 합을 담아야 하고, 하위 덧셈의 캐리가 상위 덧셈에 도달해야 합니다. RV32와 PPC32에서 컴파일러 런타임 도우미 `__ashldi3`, `__ashrdi3`, `__lshrdi3` 함수는 더블워드 뒤에 시프트 횟수를 받습니다. 복원은 실제 횟수 레지스터, 분기 방향, 각 반환에 도달하는 값을 검사하며, 워드 불일치, 스토어, 증명되지 않은 경로가 있으면 단독 결과는 일반 워드 폭으로 남습니다. PowerPC의 `slw`와 `srw`는 횟수의 6비트를 사용합니다.
- **PowerPC 나눗셈과 곱셈.** 나눗셈은 몫, 기록되는 CR0 비교, XER에 대한 OE 갱신을 유지합니다. 다시 컴파일된 C와 LLVM은 0으로 나누기와 부호 있는 오버플로를 포함한 미정 비트에 대해 타깃의 선택대로 네이티브 나눗셈을 사용하며, 피연산자가 같더라도 각 나눗셈은 따로 실행됩니다. LowIR 에뮬레이터는 이 비트들을 미정으로 추적합니다. PPC64에서 `mullw`는 두 피연산자의 하위 32비트의 부호 있는 곱 전체를 쓰고, `mullwo`는 그 곱이 부호 있는 워드에 들어가지 않으면 OV를 설정하며, `mulldo`는 더블워드 곱이 부호 있는 더블워드에 들어가는지 검사하고, 둘 다 스티키 SO를 갱신합니다. `mulhw`와 `mulhwu`는 곱의 상위 워드를 GPR의 하위 워드에 넣습니다. 64비트 모드에서는 GPR의 상위 워드와 기록되는 LT, GT, EQ 비트가 규정되어 있지 않으므로, LowIR은 이를 미정으로 두고 다시 빌드한 C와 LLVM은 등장할 때마다 네이티브 명령을 실행합니다. `mfocrf`와 `mtocrf`는 조건 레지스터의 필드 하나를 지정합니다. LowIR은 QEMU처럼 `mfocrf`의 정의되지 않은 비트에 0을 고르며, 그 밖의 개수의 필드를 지정하면 리프트하지 않습니다.
- **원자 연산과 바이트 역순 전송.** RISC-V 원자 연산은 폭과 acquire/release 비트를 유지하며, HighC와 LLVM 기반 C는 순서 지정과 예약 명령에 타깃용 GNU 인라인 어셈블리를 씁니다. LowIR 에뮬레이터는 단일 hart 모델에서 정렬된 일반 메모리를 평가합니다. 조건부 스토어에는 알려진 예약 상태가 필요하고, 멀티 hart 간섭, 디바이스 메모리, 게스트 예외 전달은 이 모델 밖에 있습니다. PPC32와 PPC64에서 `lhbrx`, `lwbrx`, `sthbrx`, `stwbrx`는 하프워드나 워드를 반대 바이트 순서로 전송하고, PPC64는 `ldbrx`와 `stdbrx`도 지원하며, Power ISA 3.0의 `cnttzw`와 `cnttzd`는 뒤쪽 0을 셉니다.
- **POWER10 접두 형식.** 일반 PPC64 코드에서 `paddi`, `plbz`, `plhz`, `plha`, `plwz`, `plwa`, `pld`, `pstb`, `psth`, `pstw`, `pstd`는 부호 있는 34비트 변위를 사용합니다. 두 명령 워드는 각각 ELF 바이트 순서를 따릅니다. PC 상대 형식은 접두의 주소를 사용하며 RA 필드가 0이어야 하고, 이 8바이트 명령은 64바이트 페치 블록 하나 안에 들어가야 합니다.
- **점프 테이블.** 링크된 RV32 또는 RV64 함수는 같은 `lui`와 `addi` 시퀀스로 정수 상수와 테이블 주소를 구성할 수 있습니다. 인덱스 로드에서, 읽힐 수 있는 범위 전체가 파일이 뒷받침하는 읽기 전용 저장소에 들어가고 알려진 데이터 객체 경계 안에 머무르면, MedIR은 테이블을 복원할 수 있습니다. 상한이 없는 인덱스, 인접한 객체에 걸친 읽기, 쓰기 가능한 매핑에는 여전히 다른 주소 증거가 필요합니다.
- **프로필 밖.** 엄격한 lifter는 지원되지 않는 명령을 원래 VA에서 보고합니다. 그 밖의 RISC-V 시스템 및 CSR 명령, V 확장, 벤더 확장에는 여전히 리프트 지원이 필요합니다. PowerPC VMX 연산의 추가분, VLE, SPE, VSX, 그 밖의 접두 형식, 시스템 명령도 이 프로필 밖에 남아 있습니다. 상대 재배치는 링크 시점의 포인터를 타깃 바이트 순서로 쓰고, 전체 폭 절대 재배치는 심볼과 addend를 유지합니다. PowerPC의 부동소수점 인수, 가변 인수, 집합체 호출에는 별도의 ABI 커버리지가 필요합니다. 할당된 섹션에 대한 재배치가 있는 객체는 분석 전에 링크하세요. 원시 펌웨어 매핑과 네이티브 게스트 실행에는 각각 별도의 진입점과 커버리지가 있습니다.

## 검증

CTest 스위트는 스트립된 링크 ELF, 명령 폭, ABI 거부, 직접 호출 타깃, 재배치 가능한 반환 주소를 검증합니다. 스칼라 결과를 고정된 Unicorn 2.1.4와 대조하고, 원자 연산의 이전 값, 예약, 순서 지정도 다룹니다.

```sh
python3 scripts/build.py build-release --target NeverDELFIntegerTargetTests NeverDELFIntegerSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDELFInteger(Target|Semantic)Tests$' --output-on-failure --parallel 4
```

`unittests/lift/elf-integer`의 Python 픽스처는 검증된 각 프로그램을 `-O0`, `-O2` 두 수준에서 HighC, LLVM 기반 C, LLVM IR로 다시 빌드하고, 결과를 원래 기계어와 비교합니다. RISC-V와 PowerPC 백엔드를 갖추고 빌드가 내보내는 LLVM IR 방언을 처리할 수 있는 Clang, ELF LLD, pyelftools, Unicorn Python 바인딩이 필요합니다. 타깃에 의존하는 소스를 다시 빌드할 때는 컴파일러 타깃과 ABI를 맞추고, 빅 엔디언 PowerPC64에서는 출력된 C와 LLVM IR 중 무엇을 컴파일하든 `-mabi=elfv2`를 전달하세요.

```sh
python3 unittests/lift/elf-integer/roundtrip.py \
  --neverd build-release/bin/neverd --clang /path/to/clang --ld /path/to/ld.lld
```

모든 픽스처는 `--neverd`, `--clang`, `--ld`를 같은 방식으로 받습니다. 아래 스크립트에는 각각 추가 요구 사항이 있습니다.

| 픽스처 | 다루는 내용 | 추가 요구 사항 |
| --- | --- | --- |
| `ppc_products.py` | 두 바이트 순서 모두에서, PowerPC 곱셈 결과와 CR0 필드를 원본과 세 가지 투영 전부에 걸쳐 검증 | — |
| `wide_shifts.py` | 여섯 프로필 전부에서 시프트 횟수 0부터 63까지에 대한 세 가지 compiler-rt 시프트 도우미 | `--builtins`로 다른 compiler-rt 소스 디렉터리를 선택 |
| `bit_operations.py` | Zbb, Zbkb, Zcb, 인덱스 바이트 역순 전송, 뒤쪽 0 카운트 | `--qemu-dir /usr/bin`. PPC64 ELFv1에서는 `--profiles powerpc64 powerpc64le --ppc64-abi elfv1`과 GNU PowerPC64 링커를 전달 |
| `conditional_branches.py` | `isel` 선택, CTR 전송, 매개변수로 제공된 타깃에 대한 진단 | ELFv1 디스크립터에는 GNU PowerPC64 ld를 쓰고 `--ppc64-abi elfv1 --profiles powerpc64 powerpc64le`를 지정 |
| `counter_vmx.py` | RISC-V ILP32, ILP32D, LP64, LP64D와 두 바이트 순서의 PowerPC에서 Zicntr 카운터와 VMX 연산 | `--qemu-dir /usr/bin`. `--elfv1-ld /path/to/powerpc64-linux-gnu-ld`로 ELFv1 디스크립터를 추가 |
| `hpm_counters.py` | QEMU 시스템 에뮬레이션에서의 Zihpm 카운터 | `--qemu-dir /usr/bin`. `--machine-csrs`로 머신 정보, `misa`, 동결된 사이클 및 리타이어된 명령 카운터 읽기를 추가하고, `--misa-writes`와 `--spike /path/to/spike`로 `misa` 쓰기를 추가 |
| `extended_scalar.py` | Zicond와 POWER10 접두 형식(PC 상대 PLT 호출 포함) | `--qemu-dir /usr/bin`. PLT에는 `--profiles powerpc64 powerpc64le --ppc64-loaders /path/to/powerpc64/libc.so /path/to/powerpc64le/libc.so` |
| `riscv_plt.py` | 모듈 베이스가 다를 때, 즉시 바인딩과 지연 바인딩에서의 RISC-V PLT 호출과 꼬리 호출 | `elf32lriscv`와 `elf64lriscv` 에뮬레이션을 지원하는 ELF LLD 또는 GNU ld |
| `ppc64_elfv1.py`, `ppc64_elfv1_plt.py` | ELFv1 디스크립터, TOC 데이터, 함수 포인터, 정적 체인, PLT | `-mabi=elfv1`을 지원하는 Clang과, `--ld`로 지정하는 GNU PowerPC64 링커 |
| `ppc32_plt.py` | 두 바이트 순서에서의 PPC32 secure PLT와 클래식 BSS-PLT | ELF LLD와, 두 바이트 순서를 모두 지원하는 GNU 링커 |
| `ppc64_elfv2.py` | ELFv2 진입점, TOC 그룹, PLT(POWER10 PC 상대 경우 포함) | ELF LLD와 GNU PowerPC64 링커로 각각 한 번씩 실행 |

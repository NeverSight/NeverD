**언어**: [English](../mips.md) | [简体中文](../zh-CN/mips.md) | [繁體中文](../zh-TW/mips.md) | [日本語](../ja/mips.md) | [한국어](mips.md) | [Français](../fr/mips.md) | [Deutsch](../de/mips.md) | [Español](../es/mips.md) | [Italiano](../it/mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← 문서 색인](README.md)

# MIPS 분석

> 이 페이지는 [영문 가이드](../mips.md)를 요약한 번역본입니다. 적용 범위, 명령, 지원 경계를 담았으며, 리비전별 실행 증거, 실행 횟수, 검증 기록은 영문 가이드를 참고하세요.

실험적 MIPS 분석 경로는 링크된 ELF 프로그램을 대상으로 하며, 두 바이트 순서 모두에서 클래식 MIPS32/o32와 MIPS64/n32, n64 명령어를 지원합니다. 프로필이 다루는 범위는 다음과 같습니다.

- 클래식 Release 1, 2, 3, 5의 정수 명령어, FR=0/FR=1 스칼라 부동소수점 명령어, FR=1 paired-single 명령어
- 클래식 및 microMIPS Release 6의 정수 명령어와 FR=1 부동소수점 명령어
- R6 이전 microMIPS의 스칼라/paired-single 부동소수점 프로필과 정수 프로필
- MIPS16e32와 MIPS16e2, 그리고 Release 5/o32와 n64의 MSA
- 클래식 MIPS IV/V n32/n64(구현된 정수·부동소수점 부분을 허용하고 버전별 명령어 검사를 수행)

선택한 ELF 프로필이 레지스터 폭, 바이트 순서, 스택 레이아웃, LLVM 타깃 트리플을 결정합니다. MIPS64와 AArch64는 서로 다른 명령어 집합입니다.

DWARF 2/3 비트 필드 레이아웃은 저장 단위 안의 오프셋을 변환할 때 타깃의 바이트 순서를 사용합니다. 링크되지 않은 n32 ELF 객체에서는 LLVM 소스 빌드와 r8 SDK가 디버그 문자열 오프셋을 명시적인 재배치 addend에서 읽습니다. r7을 쓸 때는 먼저 객체를 링크하세요.

## 네이티브 LLVM 출력

`neverd_lift_to_obj`는 로드된 ELF 프로필을 NeverSight LLVM의 Mips 백엔드에 전달합니다. `neverd_roundtrip_obj`는 ELF 재배치 가능 객체를 반환하며, 그 함수 목록에는 정의된 함수 심볼과 ELF 크기가 보고됩니다. 섹션 배치와 재배치 해석에는 타깃 링커를 사용하세요.

| 입력 ABI | 레지스터와 포인터 | 네이티브 출력 |
| --- | --- | --- |
| o32 | 32비트 포인터와 인수 워드 4개(64비트 GPR을 쓰는 MIPS III 포함) | ELF32, 두 바이트 순서 모두 |
| n32 | 64비트 GPR과 32비트 포인터 | `EF_MIPS_ABI2`가 붙은 ELF32, 두 바이트 순서 모두 |
| n64 | 64비트 GPR과 포인터 | ELF64, 두 바이트 순서 모두 |

스칼라 클래식 MIPS32와 MIPS64에서는 ELF 헤더가 Release 1을 나타냅니다. 클래식이든 microMIPS든 Release 3과 5는 Release 2와 헤더 플래그를 공유하며, ISA 리비전은 `.MIPS.abiflags`에서 가져옵니다. 스칼라 microMIPS 레코드에는 microMIPS ASE 비트가 들어 있고, 이 레코드가 없으면 로더는 Release 2 하위 집합만 허용합니다. MIPS32 Release 1/o32는 레거시 NaN을 쓰는 MIPS16e도 허용하며, ELF 헤더와 ABI 레코드는 MIPS16 지원 여부에서 서로 일치해야 합니다. Release 1은 디스어셈블과 리프트에서 자체 명령어 인코딩을 사용합니다. 나중에 EHB에 할당된 인코딩은 여기서 SSNOP처럼 동작하고, ROTR에는 Release 2 또는 별도로 식별된 SmartMIPS 확장이 필요합니다.

백엔드는 입력에서 과거 ISA나 릴리스, 부동소수점 ABI, 위치 독립 주소 지정 방식을 고릅니다. 함수 속성으로 클래식, MIPS16, microMIPS 인코딩을 선택할 수 있습니다. 입력의 ISA나 호출 규약을 바꾸는 함수 단위 재정의가 있으면 진단이 발생합니다. 압축 함수 심볼은 명령어 모드를 함께 담고 있어, 네이티브 링커가 호출 가능한 포인터를 만들 수 있습니다. 클래식과 microMIPS 함수 사이를 오가는 Release 6 호출은 태그가 붙은 주소를 쓰며, 피호출자의 모드가 링크 시점에 결정되는 경우에는 LLD가 모드 전환 thunk를 제공합니다.

NeverSight LLVM 포크는 번호가 붙은 SDK 리비전으로 배포되며, 선택한 리비전이 네이티브 출력의 능력 범위를 정합니다.

| SDK | 추가되는 네이티브 출력 |
| --- | --- |
| r7 | ABI가 검증된 클래식 프로필만 |
| r8 | MIPS III/o32, MIPS V, MIPS16과 microMIPS o32, 그리고 고정 주소 출력 |
| r9 | 두 바이트 순서에서 Release 2, 3, 5의 스칼라 microMIPS64 본문. n32는 ELF32 포인터를, n64는 ELF64 포인터를 유지 |
| r10 | 이 ABI와 바이트 순서에서의 스칼라 microMIPS64 Release 6 객체 및 고정 주소 출력 |
| r11–r13 | microMIPS R6 `ALIGN`의 레지스터 순서, 인코딩이 `0x47e3`인 `jrc16 $ra`, 로컬 무조건 분기용 `bc`(이전 SDK는 microMIPS R6 코드 생성에서 진단을 보고). 클래식 MIPS와 MIPS16 사이의 직접 호출(함수 포인터에 ISA 태그 유지). MIPS16 PIC 호출, 하드 플로트 어댑터, small-data 및 정적 TLS 접근 |
| r14–r19 | LLD가 `R_MIPS16_PC16_S1`을 해석하는 확장 MIPS16 분기, MIPS16 상수 풀 로드, `-save-temps=obj`가 쓰는 MIPS16 텍스트, MIPS16과 microMIPS R6용으로 저장된 위치 독립 C 어셈블리, microMIPS R6에서 거부되는 지연 영(0) 비교 별칭과 분기 매크로 |
| r20–r23 | MIPS16과 microMIPS의 예외 호출 지점 범위와 랜딩 패드, ISA 비트를 유지하는 DWARF 반환 주소 조회, microMIPS의 좁은 로드와 64비트 부동소수점 레지스터 워드 전송, MIPS ABI 플래그에서 부동소수점 레지스터 폭을 가져오는 ELF 리더 |
| r24 | x86 부분 로드 코드 생성 수정과 Windows 자식 프로세스 타임아웃 수정을 고정. MIPS 타깃 소스는 r23과 동일 |
| r25 | n32 bitcode를 Linux와 베어메탈에서 ELF32로 링크, GP64 o32 더블워드 반환, 아카이브 멤버(네이티브, Full LTO, ThinLTO)에 걸친 ISA 및 부동소수점 ABI 플래그 병합, o32 링커의 클래식·MIPS16 함수 간 호출용 부동소수점 어댑터 |
| r26 | 어셈블러와 LLD가 두 바이트 순서의 MIPS16 o32 공유 라이브러리에서 일반 동적 및 로컬 동적 TLS 재배치를 지원한다. |

이 포크는 `addPassesToEmitBinaryRewrite`로 고정 주소 코드와 데이터도 출력합니다. 함수 범위는 물리 바이트 주소로 보고되고, 압축 함수를 가리키는 포인터에는 태그가 붙습니다. 네이티브 검사는 4 GiB를 넘는 n64 주소도 다룹니다. 직접 호출은 정렬과 PC+4로 선택되는 점프 영역(모드 교환 포함)을 검사합니다. 고정 주소 출력은 veneer가 필요한 점프와, 링커가 소유하는 GOT, GP, TLS 상태가 필요한 참조를 보고합니다. 이미 있는 재배치 가능 객체로 빌드한 실행 파일에는 `neverd patch --relink` 명령이 LLD로 프로그램 전체를 다시 해석합니다. [재링크](#relinking-a-mips-elf-executable)를 참고하세요.

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### MIPS ELF 실행 파일 또는 공유 라이브러리 재링크

`neverd patch --relink` 명령은 링크된 실행 파일 또는 공유 라이브러리, 링크 순서대로 나열한 원본 MIPS 객체와 라이브러리, 다시 빌드한 객체, 원본 LLD 스크립트를 받습니다. 먼저 입력 ELF를 바이트 단위로 똑같이 재현한 다음, 다시 빌드한 객체를 같은 위치에 바꿔 넣어 프로그램 전체를 링크합니다. 원본 객체와 다시 빌드한 객체 모두 지정한 전역 함수를 0이 아닌 ELF 심볼 크기로 정의해야 하므로, 링크된 ELF에는 심볼 테이블을 남겨 두세요. 출력은 열어 본 입력 ELF의 권한을 그대로 물려받습니다.

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **매니페스트.** 경로는 매니페스트 기준 상대 경로입니다. 자체 완결적인 링커 스크립트를 제공하세요. 원본 링크에서 LLD의 `--emit-relocs`를 썼다면 `"emitRelocs": true`를 설정해 두 링크 모두 정적 재배치 레코드를 유지하게 합니다. `--gc-sections`를 썼다면 `"gcSections": true`를 설정하세요. 그러면 두 링크 모두 참조되지 않는 입력 섹션을 버리고 해당 레이아웃에서 `KEEP()`을 존중합니다. 두 옵션의 기본값은 `false`이며 함께 쓸 수 있습니다. 파일을 한정하는 선택자는 객체 인수와 같은 상대 경로로 작성합니다(예: `"../objects/unit.o"(.text.calc)`). `*(.text.calc)` 같은 선택자는 어떤 객체에 있든 해당 섹션과 일치합니다.
- **`section` 모드.** `sectionLayout`은 함수를 원래 범위와 겹치지 않는 범위에서 지정한 실행 가능 출력 섹션에 배치해야 합니다. 함수는 커질 수 있으며, 호출자는 LLD가 해석합니다.
- **`inplace` 모드.** 원본 레이아웃을 재사용하며, `sectionLayout`과 `section`은 선택 사항입니다. 함수는 같은 가상 주소와 파일 오프셋에서 원래 범위 안에 들어가야 합니다. 프로그램 진입점, 로드 세그먼트, 그리고 그 범위 밖에서 로드되는 모든 바이트는 원본과 일치해야 합니다.
- **게시.** 두 모드 모두 타깃 ABI를 검사하고 실행 파일을 원자적으로 게시합니다. 각 ELF의 진입 주소는 `PF_X`가 있는 `PT_LOAD` 세그먼트 안에서 파일이 뒷받침하는 바이트를 가리켜야 하며, 비트 0이 진입 ISA 모드를 선택합니다.
- **원본 링크.** 원본은 같은 LLD 드라이버, 객체 순서, 레이아웃으로 링크하세요(예: `ld.lld -static -T base.ld -o app start.o calc.o`). 정적 위치 독립 실행 파일(PIE)에는 `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`를 사용합니다. NeverD는 `DF_1_PIE`가 있고 인터프리터와 공유 라이브러리 의존성이 없는 `ET_DYN` 실행 파일을 인식하며, 매니페스트는 고정 주소 실행 파일과 같습니다. PIE에서 `inplace`는 함수의 이미지 베이스 기준 주소를 유지합니다.
- **동적 프로그램과 공유 라이브러리.** 동적으로 링크된 실행 파일에서는 원본 MIPS 공유 라이브러리를 링크 위치대로 `objects`에 나열합니다. 인터프리터 경로, 고정 주소 또는 PIE 모드, 런타임 검색 경로, 즉시 바인딩이나 origin 플래그는 원본 ELF에서 가져옵니다. 공유 라이브러리에서는 `"shared": true`를 설정하고, 원본 링크 레이아웃, 순서가 있는 링크 입력, 다시 빌드한 함수 객체를 제공합니다. LLD는 `-shared`와 기록된 SONAME으로 라이브러리를 재현하고, NeverD는 공개 동적 심볼과 그 버전, 바인딩, 데이터 크기, 그리고 버전 정의와 그 부모를 비교합니다.
- **아카이브와 LTO.** 일반 정적 라이브러리는 원래 위치 그대로 `objects`에 나열합니다(예: `["crt.o", "app.o", "calc.o", "libc.a"]`). 두 번의 LLD 호출은 같은 아카이브를 사용하며 필요한 멤버를 골라 씁니다. thin 아카이브는 외부 멤버를 참조하므로, 원본 링크에서는 일반 아카이브를 제공하세요. 일반 아카이브에는 네이티브 MIPS 객체, Clang Full LTO bitcode, ThinLTO bitcode를 함께 담을 수 있습니다. 선택한 함수 자체가 Full LTO나 ThinLTO를 쓴다면, 원본 빌드 중에 이 포크의 `ld.lld -r -o calc.o calc.bc`를 실행해 그 재배치 가능 ELF 객체를 보관하고, 대체 객체도 같은 방식으로 만드세요. 링커는 선택된 각 아카이브 멤버의 부동소수점 호출 규약을 검사합니다. 하드 플로트 호출자와 소프트 플로트 피호출자가 `double` 전달 방식에서 어긋나면, 두 모드 모두 이전 출력을 보존하고 ABI 충돌을 보고합니다.
- **LLD 업그레이드.** `--linker-path=/path/to/new/ld.lld`와 함께 `--original-linker-path=/path/to/old/ld.lld`를 전달하세요. 첫 번째 드라이버는 `.comment`에 기록된 링커 버전을 포함해 원본 파일 전체를 재현해야 하고, 두 번째 드라이버는 새 ELF를 만들어 내야 합니다. 파일을 쓰지 않고 정상 종료하면 두 모드 모두 오류를 보고하고 이전 출력을 보존합니다. 기본적으로 두 링크 모두 `--linker-path`를 쓰며, 그 기본값은 `ld.lld`입니다. 상대 링커 경로와 `PATH`의 상대 항목은 NeverD를 실행한 디렉터리를 기준으로 해석됩니다.
- **Linux 페이지 크기.** `"linuxPageSize": 65536`을 설정하면 64 KiB 페이지 레이아웃을 요구합니다. 이 선택 필드는 4096, 8192, 16384, 32768, 65536을 받습니다. 두 모드 모두 게시 전에 원본 ELF와 다시 빌드한 ELF를 검사합니다. 프로그램 헤더 테이블 전체가 타깃 페이지 하나에 들어가야 하고, 파일이 뒷받침하는 매핑은 파일 오프셋과 가상 오프셋이 합동이어야 하며, 사용 중인 로드 페이지는 오름차순이면서 서로 겹치지 않아야 합니다(0으로 채운 꼬리 부분 포함). 레이아웃이 충돌하면 타깃 페이지 크기와 세그먼트 주소가 보고됩니다. 배포 대상 커널의 페이지 크기는 `getconf PAGESIZE` 또는 `getauxval(AT_PAGESZ)`로 읽을 수 있습니다.
- **`.comment` 공간.** LLD 생성자 문자열이 짧아지면 `.comment`가 줄어들고 섹션 테이블이 이동할 수 있습니다. 첫 번째 로드 세그먼트에 ELF 헤더가 포함되어 있으면, 함수만 바뀌어도 `e_shoff`가 달라집니다. `inplace` 업데이트에서는 원본 링크 맵이 `.comment`를 위해 남겨 둘 위치와 크기를 알려 줍니다. 다음 o32 레이아웃은 `.mdebug.abi32` 뒤에 원래의 267바이트 섹션을 남겨 둡니다.

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

원본 링커는 이 레이아웃으로도 입력 ELF 전체를 재현해야 합니다. 새 링커는 자체 생성자 문자열을 유지하므로, 문자열이 더 길면 섹션 테이블이 여전히 이동해 `inplace` 검사가 실패할 수 있습니다.

검증 매트릭스는 각 행을 두 바이트 순서 모두에서, 원본 프로그램과 두 모드로 실행합니다. 진입점 픽스처는 재링크 대상으로 선택한 함수의 전역 별칭으로 `_start`를 사용합니다. 로더는 세 ABI 모두에서 클래식과 microMIPS 모드로, o32에서는 MIPS16 모드로도 그 함수에서 시작합니다. 릴리스 기반 o32 행은 MIPS32와 MIPS64 ISA 프로필 모두에서 실행됩니다. 포크는 MIPS64/o32 실행 파일에 `EF_MIPS_32BITMODE`, ELF32, o32 ABI를 표시하며, `neverd identify`가 ELF 프로필을 보고합니다.

| 명령어 집합 | ABI | 진입점 |
| --- | --- | --- |
| MIPS I, II | o32 | 클래식 |
| MIPS III, IV, V | o32, n32, n64 | 클래식 |
| MIPS32/64 R1, R2, R3, R5, R6 | o32, n32, n64 | 클래식 |
| microMIPS R2, R3, R5, R6 | o32, n32, n64 | 클래식과 태그가 붙은 microMIPS |
| MIPS16 R2 | o32 | 클래식과 태그가 붙은 MIPS16 |

이 행들이 검증하는 것은 정적 재링크입니다. MIPS64/o32의 명령어 리프트는 현재 클래식 과거 MIPS III만 지원합니다.

NeverD가 고정한 포크 체크아웃에서 도구를 빌드하려면 다음을 실행하세요.

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

링커로는 `build-mips-tools/bin/ld.lld`를 쓰고, C 호출 규약 케이스까지 포함하려면 `--clang build-mips-tools/bin/clang`을 전달하세요. 모든 도구 경로는 `python3 scripts/check_mips_elf_relink.py qualify --help`로 확인할 수 있습니다. 그런 다음 QEMU user-mode와 pyelftools가 있는 Linux에서 `python3 scripts/check_mips_elf_relink.py execute --root products`를 실행하세요.

## 구현 경계

- ELF 식별과 로드는 클래스, ISA, ABI, 인코딩 검사를 공유합니다. 섹션이 없는 동적 테이블, MIPS 전역 GOT 접미부, 표준 PLT veneer는 심볼 식별 정보를 유지하며, 데이터 포인터와 DWARF 프레임 레코드는 타깃 바이트 순서를 사용합니다. 런타임 재배치 테이블은 섹션 테이블이 있을 때에도 `PT_DYNAMIC`에서 읽습니다. 구현되지 않은 재배치(REL32/32/64 런타임 수정 포함)와 임포트된 데이터/TLS GOT 바인딩은 명시적으로 실패합니다.
- 고정 주소 비 PIC 실행 파일에서는 `.reginfo` 또는 `.MIPS.options`의 전역 레지스터 정보 레코드가 일반 함수 진입 시점의 `$gp`를 제공합니다. n32는 ELF32 값을 64비트 GPR로 부호 확장합니다. 링크된 o32, n32, n64 PIC 및 CPIC 코드에서는 일반 진입점이 들어오는 `$t9`과 링커 변위로 GP를 설정할 수 있으며, 루프 백엣지를 포함한 모든 유입 경로가 같은 값을 설정해야 합니다.
- n32에서는 부호 확장된 ELF32 심볼을 통한 로드나 스토어가, 프로그램을 다시 링크할 때 그 심볼의 32비트 주소를 사용합니다. 그 레지스터의 다른 용도는 64비트 전체를 유지합니다.
- 클래식 디스어셈블은 한 번에 4바이트를 소비합니다. 지연 전송과 그 슬롯은 8바이트의 의미상 실행 단위를 이룹니다. 분기는 슬롯 이전에 조건과 간접 타깃을 읽고, 슬롯 이전에 링크 값을 쓰며, 슬롯 이후에 제어를 전송합니다. branch-likely 명령은 조건이 거짓인 경로에서 슬롯을 취소(annul)하고, 슬롯으로 직접 진입하면 그 명령을 독립적으로 디코딩합니다.
- 정수 산술, 시프트/회전, 비교, 조건부 이동, HI/LO 곱셈, 정렬된 정수 로드/스토어에는 명시적인 lifter 규칙이 있습니다. MIPS64 워드 결과는 ISA가 요구하는 곳에서 부호 확장됩니다. `$zero`에 쓰면 결과는 버려지지만 필요한 메모리 효과는 버려지지 않습니다.
- `LWL`/`LWR`과 MIPS64의 `LDL`/`LDR`은 각 명령의 정확한 바이트 범위를 유지하며, 한 쌍을 더 넓은 추측성 읽기로 합치는 일이 없습니다. `SWL`/`SWR`은 클래식, microMIPS, MIPS16e2 인코딩에서 부분 스토어 계약을 공유하고, R6 이전 클래식 MIPS64와 microMIPS64는 `SDL`/`SDR`도 리프트합니다.
- o32는 `$a0`–`$a3`, 16바이트 호출자 인수 영역, 64비트 정수용 정렬된 레지스터 쌍을 사용합니다. n32와 n64는 레지스터 4–11과 8바이트 인수 슬롯을 사용합니다. n32는 ABI2의 ELF32와 64비트 ISA를 선택합니다. 포인터와 C `long`은 4바이트이지만, 범용 레지스터와 저장되는 링크 값은 8바이트입니다. 타입이 있는 완전한 ABI 재구성은 주장하지 않습니다.
- 워드 `DIV`/`DIVU`는 HI/LO를 함께 정의합니다. 제수가 0이면 LowIR 결과 두 개가 모두 미정이 되며, 산술 예외를 지어내거나 특정 CPU의 값을 채택하지 않습니다. 생성된 소스의 정의역은 이보다 분명하게 좁습니다. **실행되는 보존된 나눗셈은 모두 제수가 0이 아니어야 합니다**. 이 런타임 정의역 검사는 MIPS 예외가 아닙니다.
- 커버리지는 과거 MIPS I–III 프로필, 검증된 범위 밖의 부동소수점 형식, 트랩 산술, 그리고 아래 범위 밖의 MSA/DSP 형식에서 아직 불완전합니다. 지원되지 않는 명령, 빠진 슬롯, 지연 슬롯 안의 전송은 NOP로 대체되지 않고 오류가 됩니다. 일반적인 집합체(aggregate) 소스 ABI 분류, 임의의 PIC/gp 복구, 원시 입력의 타깃 선택, 네이티브 코드 재작성은 주장하지 않습니다. Unicorn은 테스트 참조이며 NeverD의 MIPS 게스트 실행 백엔드가 아닙니다.

## 클래식 MIPS32 DSP 상태와 패킹 산술

DSP 슬라이스는 `.MIPS.abiflags`가 DSP ASE를 선언하면 두 바이트 순서 모두에서 클래식 MIPS32r2/o32 ELF를 허용합니다. DSPR2는 ABI 플래그에 비트 0x2가 포함될 때(단독이든 DSP 비트와 함께든) 허용됩니다. 대상은 `RDDSP`, `WRDSP`, 패킹된 `ADDU.QB`, `ADDQ.PH`, `SUBQ.PH` 산술(포화 형식 포함), 패킹된 시프트, 정밀도 변환, 복제, 인덱스 로드, 누산기 연산, `CMP.PH`와 `BPOSGE32`, 그리고 revision-two 명령 46개입니다. DSPControl에 대한 상태 효과(스티키 오버플로 비트와 조건 비트 등)는 대상이 `$zero`여도 남습니다. 디코더를 재사용할 때는 현재 이미지의 기능 증거를 사용하며, Capstone이 인코딩을 인식하더라도 그 증거가 없으면 리프트의 근거가 되지 못합니다. DSP64, 압축 DSP/MSA, Release 6 DSP 컴팩트 분기 `BPOSGE32C`에는 각각 별도의 ISA 및 ABI 요건이 있습니다.

## microMIPS 명령어와 소스 경계

로더는 링크된 r2와 r6 microMIPS ELF(o32, n32, n64, 두 바이트 순서 모두)를 허용하며, 사용할 수 있는 `.MIPS.abiflags` 증거와 ELF 헤더를 대조합니다. 정의된 각 함수의 인코딩은 `st_other`가 알려 주고, 짝수 `st_value`도 microMIPS 함수를 가리킬 수 있습니다. 진입 태그, 심볼 범위, 유입되는 제어 흐름의 모드는 서로 일치해야 합니다. 혼합 이미지는 탐색, CFG 구성, SDK 명령어 흐름 요청 전반에서 지역 모드 증거를 유지하며, 알 수 없는 목적지를 조용히 클래식 코드로 취급하는 일은 없습니다. 스칼라 디코더는 명시적인 microMIPS 인코딩을 기존 정수 의미 형식에 매핑하고, R6 이전 microMIPS 부동소수점 인코딩은 클래식 COP1과 같은 의미 구현을 공유합니다. 물리 명령은 2바이트 또는 4바이트이고, 링크 값은 호출자의 모드 태그를 유지합니다. 두 소스 경로 모두 microMIPS와 MIPS16 인코딩을 선택하거나 배제하는 명시적 함수 속성을 유지하며, 소스 반환은 모드 비트를 포함해 캡처된 유입 RA를 증명해야 합니다. 소스 테스트는 한정된 정수·부동소수점 리프 함수, 메모리 효과, o32 스택 인수, 분기/슬롯 캡처를 대상으로 합니다. microMIPS ISA 전체를 다루는 일은 별도 작업입니다.

## MIPS16e32 정수 및 제어 하위 집합

링크된 MIPS32 R1과 R2 o32 ELF는 헤더와, 있는 경우 `.MIPS.abiflags`에서 MIPS16을 선언할 수 있습니다. 함수 심볼은 `STO_MIPS_MIPS16`을 사용하며, 겹치는 microMIPS 비트는 ISA 계열을 바꾸지 않습니다. 플래그, 심볼, 진입 태그, 모드 범위가 서로 충돌하면 오류이고, MIPS16과 microMIPS는 허용되는 한 이미지에 공존할 수 없습니다. 스칼라 집합에는 `LI`, `ADDIU`, `ADJSP`, `CMPI`, 논리·비교 형식, 시프트, `MULT`/`MULTU`, `MFHI`/`MFLO`, `MOVE`, 일반 및 SP 상대 메모리 접근, `SAVE`/`RESTORE`가 포함됩니다. `EXTEND`와 그 접미부는 4바이트 명령 하나를 이룹니다. `B`, `BEQZ`/`BNEZ`, `BTEQZ`/`BTNEZ`, `JRC`, `JALRC`에는 지연 슬롯이 없고, `JR`/`JALR`에는 2바이트이고 비확장·비제어 전송인 명령 하나가 슬롯으로 필요합니다. HighC와 LLVMC는 `mips16,nomicromips` 속성을 유지합니다.

MIPS16e2 r2/o32에는 명시적인 ABI 플래그 레코드에 MIPS16(0x400)과 MIPS16e2(0x4000)가 모두 필요합니다. 허용되는 4바이트 `EXTEND` 형식은 GP 기반 `ADDIU`, `ANDI`/`ORI`/`XORI`/`LUI`, GP 상대 로드와 스토어, `LWL`/`LWR`/`SWL`/`SWR`, `EXT`/`INS`, 조건부 이동입니다. 고정된 Unicorn은 e2보다 오래되어 원본 e2의 기준이 **아닙니다**. 인코딩은 리터럴 GNU 바이트와 독립적인 LowIR 기대값에 대해 검사하며, 하드웨어나 독립적인 원본 e2 실행은 현재 사용할 수 없습니다. 시스템 슬라이스(`LL`/`SC`, `RDHWR`, `DI`/`EI`, `MFC0`/`MTC0`, `PAUSE`, `CACHE`/`PREF`)는 명시적인 머신 모델에 대해 LowIR에서 검증되며, 이 모델은 `NdOpEmulator::setMIPSReservationModel`, `MIPSSystemContext`, `MIPSCP0Platform`, `MIPSCachePlatform`으로 바인딩합니다. HighC, LLVM, LLVMC는 이 상태 있는 슬라이스의 네이티브 로어링을 명시적으로 거부합니다.

## 클래식 MIPS32 MSA 벡터와 제어 레지스터

o32 MSA 프로필에는 두 바이트 순서 모두에서 클래식 또는 microMIPS32 Release 5 ELF가 필요하며, `.MIPS.abiflags`가 MSA, 128비트 CPR1 레지스터, FP64 ABI 태그 6을 명시적으로 선언해야 합니다. 그 밖의 리비전과 DSP/MSA 조합은 거부됩니다. 정수 프로필은 `MIPSMSA.def`에 기술된 벡터 산술, 비교, 시프트, 비트 조작, 순열, `LD`/`ST` 형식에 더해 `MIPSMSAFloat.def`의 부동소수점 형식을 다룹니다. LowIR은 W 레지스터 32개를 모두 허용하지만 소스 검증 범위는 더 좁습니다. 각 벡터 입력은 유입되는 모든 리프 경로에서 초기화되어 있어야 하고, 이미지가 없으면 `W20`..`W31`에 대한 쓰기는 모두 거부됩니다. n64 프로필은 `F24`부터 `F31`까지를 보존합니다. 일반적인 벡터 ABI와 저장 레지스터 복원은 앞으로의 과제입니다.

## 클래식 Release 6 명령어

링크된 MIPS32r6/o32 및 MIPS64r6/n64 ELF는 리비전 전용 정수 디코더를 선택합니다. 이 디코더는 3레지스터 곱셈, 곱셈 상위, 나눗셈과 나머지, 조건부 선택, 선행 카운트 연산, 비트/바이트 정렬, 스케일 및 상위 즉시값 산술, PC 상대 주소 생성과 로드, 컴팩트 조건부·무조건·간접 전송을 다룹니다. 제수가 0이면 명시적으로 예측 불가능한 결과가 됩니다. 컴팩트 링크는 PC+4를 저장하고, 물리적 즉시값 스케일을 쓰며, 지연 슬롯을 소비하지 않습니다. 조건부 컴팩트 분기의 금지 슬롯에 있는 제어 전송은 폴스루 시 폴트를 일으키므로, 조건부 컴팩트 분기를 리프트하려면 뒤따르는 명령의 바이트가 필요합니다. Release 6는 `LL`/`SC`, `LLD`/`SCD`, `LLWP`/`SCWP`, `LLDP`/`SCDP`도 리프트합니다. 제거된 HI/LO 및 branch-likely 인코딩은 이 프로필에서 Release 2 lifter를 쓸 수 없습니다. 소스 생성은 현재 활성 예약과 보드 상태 효과를 다루지 않으며, 일반 특권 실행과 선택적 Release 6 ASE에는 추가 커버리지가 필요합니다.

## 일반 메모리 소스 검증

LowIR은 사용되지 않는 로드 결과와 지연 슬롯의 로드를 포함해, 일반 로드/스토어 검사와 폴트 순서를 보존합니다. 일반 RAM 접근에 대한 HighC/LLVM/LLVMC 동등성은 원래의 모든 접근이 유효하고, 접근 가능한 저장소 안에 있으며, 타깃이 요구하는 정렬을 만족할 때에 한해 검증됩니다. MMIO나 아키텍처 수준의 메모리 폴트 전달은 대상이 아닙니다. 일반 C 역참조와 기존 MedIR/컴파일러의 죽은 코드 제거는 사용되지 않는 로드를 없앨 수 있습니다. 매핑되지 않은 주소에서 `LBU v0,0(a0); LI v0,1; JRC ra`를 실행하면 원본과 LowIR에서는 폴트가 나지만, 생성된 C는 1을 반환할 수 있습니다. 클래식 MIPS에도 같은 제약이 있습니다. 이것은 해결되지 않은 소스 효과 계약의 한계이며, 폴트 동등성을 통과한 사례가 아닙니다. 명시적인 merge-load intrinsic에는 별도로 테스트된 효과 계약이 있습니다.

## 테스트

`unittests/lift/mips`의 픽스처에는 벤더 펌웨어가 포함되어 있지 않습니다. ELF 테스트는 로더와 독립적으로 바이트를 구성하고, 정수 의미에는 수학적 기대값과 고정된 Unicorn 차분 참조가 있으며, 제어 테스트는 슬롯 이전 피연산자 캡처, 가시적인 링크, 취소(annulment), 독립적으로 진입한 슬롯을 다룹니다.

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

추가로 `unittests/lift/mips/roundtrip.py` 러너가 생성된 HighC와 LLVMC를 원래 타깃용으로 컴파일하고, 반환 값과 메모리 효과를 고정된 Unicorn에서의 어셈블리 원본과 비교합니다. microMIPS 어셈블리 리프 함수를 두 바이트 순서와 두 C 백엔드에서 실행하려면 `roundtrip.py --encoding micro`를 사용하세요. 설정 방법은 [테스트 가이드](testing.md)를 참고하세요. 테스트가 등록되어 있다고 해서 모든 호스트에서 통과했다는 뜻은 아닙니다.

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS`는 microMIPS에 대해 물리 Capstone과 디코더 성능을 비교합니다. `mips16`과 `mips16el` 프로필은 MIPS16에 대해 같은 비교를 합니다.

## TP-Link 펌웨어 워크플로

기기가 MIPS64라고 단정하지 말고, 실제로 추출한 ELF 프로필부터 확인하세요. 이 작업용으로 선택한 공식 Archer C7 V5 US 펌웨어에는 ELF 하위 파일이 387개 있으며, 모두 ELF32 빅 엔디언 MIPS입니다. 이 중 385개가 MIPS32r2/o32를 선언하고, 과거 MIPS I 객체 2개는 초기 프로필 범위 밖에 있습니다.

펌웨어 언패킹은 NeverD의 명령어 분석보다 앞서 이루어집니다. 이 이미지는 XZ로 압축된 SquashFS 파일 시스템을 바로 노출하므로 tpbreak가 필요하지 않습니다. 지원되는 암호화 형식에서는 [tpbreak](https://afflicted.sh/blog/posts/tpbreak.html)가 내용을 얻는 데 도움이 될 수 있지만, MIPS 명령어 의미를 제공하지는 않으며 수정한 펌웨어에 서명할 수 있음을 증명하지도 않습니다.

공식 출처, 해시, 추출 경계, 선택한 분석 대상은 [Archer C7 분석 기록](../firmware/archer-c7-v5.md)을 참고하세요. 펌웨어 컨테이너/매핑은 [#1727](https://github.com/NeverSight/NeverD/issues/1727)에서 별도로 추적하고, ISA 작업은 [#97](https://github.com/NeverSight/NeverD/issues/97)에 속합니다.

## 과거 ISA와 스칼라 FPU

### 과거 MIPS I–III 스케줄링

링크된 클래식 MIPS I/II o32와 MIPS III o32/n32/n64 ELF 프로필은 두 바이트 순서 모두에서 허용됩니다. 공유 물리 워드 카탈로그는 이후 ISA에서 도입된 명령, 릴리스 전용 별칭, 충돌하는 ABI 증거를 거부합니다. MIPS I/II 부동소수점 프로필에는 쌍을 이루는 32비트 FPR이 필요하고, MIPS III o32의 ELF32는 64비트 GPR과 4바이트 포인터·인수 워드를 사용합니다. 허용되는 각 명령은 LowIR과 MedIR에서 순서가 있는 begin/retire 연산을 가집니다. 분기와 실행된 지연 슬롯은 각각 따로 리타이어하고, branch-likely로 취소된 슬롯은 스케줄을 진행시키지 않습니다. 실행에는 호출자가 바인딩한 `MIPSSystemContext::Historical` 스냅샷이 필요하며, 이 스냅샷은 기본 블록, 호출, 서로 다른 에뮬레이터 인스턴스에 걸쳐 이어질 수 있습니다. 스케줄은 MIPS I 로드 지연, I–III 코프로세서 이동 및 조건 의존성, FR=0 레지스터 쌍, 명령 두 개에 걸친 HI/LO 읽기 후 쓰기 제한을 검사합니다. 바인딩되지 않은 실행은 이런 순서 있는 연산을 거부합니다.

### 과거 MIPS IV와 V

링크된 클래식 n32/n64 ELF 파일은 두 바이트 순서 모두에서 MIPS IV 또는 MIPS V를 선택할 수 있습니다. `e_flags`와 `.MIPS.abiflags`는 MIPS32/MIPS64 릴리스 번호와는 별개인 과거 아키텍처 수준에 대해 일치해야 합니다. 과거 프로필은 현대 ASE 선언, 압축 모드, NaN2008 증거를 거부합니다. IV는 구현된 정수 및 스칼라 COP1/COP1X 슬라이스를 허용하고, V는 여기에 paired-single과 `LUXC1`/`SUXC1`도 허용합니다. `ROTR`, `EXT`, `MFHC1`처럼 릴리스 전용인 형식은 Capstone 별칭을 통해 들어올 수 없습니다. 부동소수점 실행은 레거시 NaN, 반올림, 스티키 플래그, 활성화된 예외를 포함해 기존 R6 이전 연산 계약을 사용합니다. 물리적 MIPS IV/V 하드웨어는 검증되지 않았으며, 두 o32 프로필의 명령어 디코딩과 리프트에는 별도의 검증이 필요합니다.

### 클래식 Release 2 스칼라 FPU

스칼라 FP 구현은 레지스터 모드 증거가 명시된 클래식 R6 이전 COP1/COP1X를 허용합니다. o32 FP64(GNU FP ABI 6) 또는 n32/n64 하드 double(ABI 1)이 FR=1을 확립하고, 32비트 CPR1 증거가 있는 o32 하드 double(ABI 1)이 FR=0을 확립합니다. 충돌하는 CPR1 폭, FR=0과 `EF_MIPS_FP64`의 조합, Release 6에서의 FR=0은 거부됩니다. FPXX와 정수 전용 이미지는 FPR 모드를 확립하지 않습니다. FR=0의 LowIR은 독립적인 물리 FPR 워드 32개를 유지하고, 짝수 레지스터의 하위 워드와 그 짝인 홀수 레지스터의 상위 워드로 double을 구성합니다. double 연산과 메모리 접근은 홀수 레지스터 피연산자를 거부합니다.

### Release 6 스칼라 FPU

클래식과 microMIPS 스칼라 부동소수점은 두 GPR 폭과 두 바이트 순서에서 공통의 COP1 의미 구현을 사용합니다. 산술, 변환, 비교 형식 98개에는 융합 `MADDF`/`MSUBF`와, 부동소수점 폭마다 구현된 마스크 술어 22개 전부가 포함됩니다. 호출자가 바인딩하는 Release 6 스칼라 FPU 실행기가 구현별 결과를 제공하고, 선택적 Unicorn 어댑터는 `MIPS32R6_GENERIC` 또는 `I6400`을 선택합니다. HighC와 LLVMC는 주변 FCSR과 활성화된 예외를 포함해 volatile 어셈블리로 네이티브 COP1 연산을 유지하며, 소스 검증에는 유입되는 모든 경로에서 초기화된 FPR 바이트와 명시적인 FR=1 ELF 프로필이 필요합니다. 스칼라 float/double 매개변수와 결과는 o32 FP64 또는 n32/n64 하드 플로트를 따릅니다. 지정되지 않았거나 소프트 플로트 또는 FPXX인 프로필은 부동소수점 인수, 결과, FPR 접근을 허용하지 않습니다.

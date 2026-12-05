**언어**: [English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← 문서 색인](README.md)

# 네이티브 메모리 안전성 검사

> 이 페이지는 [영문 가이드](../memory-safety-scan.md)의 요약본으로, 명령, 보고서 필드, 종료 코드, 지원하는 ELF 대상, 한도를 담고 있습니다. Audit의 자세한 카운터와 증명 규칙은 영문 가이드를 참고하세요.

직접 소유했거나 평가할 권한이 있는 바이너리에만 정적 검사를 실행하세요. 기본적으로 객체 수명, 초기화, 경계, 서식 문자열을 검사합니다.

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

macOS 빌드를 복사할 때는 `neverd`와 짝이 맞는 `libneverd.dylib`를 함께 두세요. CLI는 자신이 있는 디렉터리에서 SDK를 찾으므로, 복사한 두 파일은 그대로 실행할 수 있습니다.

데스크톱 워크벤치에서 바이너리를 열고 **옵션 → 분석 → 메모리 안전성 검사** 메뉴를 선택합니다. 분석기를 고르고 **검사** 버튼을 누르면 분석기별 상태 줄에 커버리지가 표시됩니다. 발견 항목을 선택하면 범위, 증거, 소스를 확인할 수 있습니다. 같은 입력과 설정이면 CLI와 워크벤치는 같은 보고서를 만듭니다.

## 데이터 포인터

`neverd scan binary --data-ptr`는 `neverd.data-ptr-scan` v1 JSON 보고서를 표준 출력이나 `-o file`에 씁니다. ISA, ABI, 포인터 폭, 바이트 순서는 네이티브 로더가 정합니다. PE/COFF와 ELF는 `.data`를, Mach-O는 `__data`를 사용합니다.

- `code_references`는 `.data`에 대한 읽기, 쓰기, 주소 참조가 복구된 서로 다른 명령을 셉니다. 같은 객체를 읽고 쓰는 명령은 한 번만 셉니다. `incomplete_functions`는 디코딩이 불완전하거나 리프트되지 않은 명령을 가진, 방문한 함수를 세며, 그 함수에서 복구된 참조도 계속 집계에 반영됩니다.
- `data_pointers`는 `.data`에서 전체 폭이며 파일이 뒷받침하고, 재배치가 읽을 수 있는 비실행 데이터 섹션 안으로 해석되는 슬롯을 셉니다. 서로 다른 슬롯이 같은 객체를 가리킬 수 있고, 저장된 바이트가 같아도 재배치를 제거하면 이 값이 줄어들 수 있습니다.

코드 참조에는 발견된 함수 안에서 복구할 수 있는 주소가 필요합니다. 변경 가능한 포인터 테이블을 거치는 로드(MIPS와 PowerPC PIC 코드의 GOT 기반 접근 등)는 최종 주소를 알 수 없게 만들 수 있고, 스트립된 이미지는 함수 경계를 잃을 수 있습니다. 개수와 함께 `functions_scanned`를 확인하세요. MIPS, RISC-V, PowerPC에서는 링크된 ELF 이미지를 검사하세요.

성공하면 0을 반환합니다. 데이터 섹션이 없거나, 검사가 취소되었거나, 메모리 안전성 옵션이 호환되지 않으면 1을 반환합니다. SDK 호출자는 `neverd_session_data_ptr_scan_json` 또는 Python의 `Session.scan_data_pointers()`를 쓸 수 있습니다.

## 보고서 읽기

최상위 `schema`는 `neverd.memory-safety-scan`이고 `schema_version`은 `1`입니다. 보고서에는 이미지 형식과 아키텍처, 종합 판정, 분석기 요약 두 개, 그룹화된 발견 항목 목록이 기록됩니다. [JSON Schema](../memory-safety-scan-v1.schema.json)를 참고하세요.

`findings[].observations`의 각 관찰은 자신의 `analyzer`를 밝히고, 심볼 출처, 도달 가능성, 증거를 포함한 전체 `finding`을 담습니다. 그룹은 `property`, 로드된 이미지의 `location`, 분석한 `scope`로 식별됩니다. 같은 명령에서 속성이나 범위가 다르면 별도의 그룹이 됩니다.

| 분석기 상태 | 의미 |
| --- | --- |
| `completed` | 분석기가 목록 작성을 마쳤습니다. 개별 속성은 여전히 `UNKNOWN`일 수 있습니다. |
| `disabled` | 호출자가 다른 분석기를 선택했습니다. |
| `canceled` | 취소 체크포인트가 분석기를 멈췄습니다. |
| `unsupported` | 입력 또는 복구된 리프트 결과로는 요청한 분석을 뒷받침할 수 없습니다. 요약에 이유가 담깁니다. |
| `budget_exhausted` | 리프팅 또는 분석 한도 때문에 커버리지가 중간에 끊겼습니다. |
| `failed` | 요청 또는 분석기가 실패했습니다. 요약에 진단 정보가 담깁니다. |

`coverage_complete`는 **선택한** 분석기가 모두 예산 안에서 목록 작성을 마쳤다는 뜻입니다. `ok`는 분석기 가운데 하나 이상이 자기 패스를 마쳤거나 멈추기 전에 관찰을 냈다는 뜻입니다. 확정된 `UNSAFE` 발견이 하나라도 있으면, 다른 분석기가 멈췄더라도 종료 코드는 **2**입니다. 그런 발견이 없고 결론이 나지 않은 관찰이 있거나 선택한 분석기가 끝나지 않았다면 판정은 `UNKNOWN`, 종료 코드는 **1**입니다. 그 외에는 선택한 정적 검사의 범위에서 `SAFE`이고 종료 코드는 **0**입니다. 인수, 파일 로드, 출력 오류도 **1**을 반환합니다.

Audit 분석기가 메모리 패스에 이르면 `analyzers.audit.direct_read_initialization`이 방문한 직접 읽기를 세며, 각 읽기는 정확히 한 행에 들어갑니다. `outside_or_unresolved`가 0이 아니면 Audit이 직전 저장으로 읽기 전체의 초기화를 증명하지도, 로컬 스택 슬롯으로 판단하지도 못했다는 뜻입니다. 예를 들어 호출자의 저장소나 해석되지 않은 주소가 그렇습니다. 이 값은 `SAFE` 및 `coverage_complete: true`와 함께 나타날 수 있으며, 해당 바이트의 초기화는 열린 채로 남습니다. 런타임에 인덱스가 정해지는 읽기에 대해서는 `analyzers.audit.indexed_read_output`이 그 바이트가 읽기 전에 쓰였는지, 함수 출력에 도달하는지를 보고합니다.

## MIPS, PowerPC, RISC-V ELF

같은 `neverd scan` 명령이 ELF에서 아키텍처, 바이트 순서, ABI를 읽습니다. CLI, 데스크톱 워커, SDK가 이 선택 방식을 공유합니다.

| ELF 대상 | 링크된 스택 읽기 대조 샘플 |
| --- | --- |
| MIPS32r2 o32와 MIPS64r2 n64, 빅 엔디언과 리틀 엔디언 | `UNSAFE`: 초기화되지 않은 읽기와 그 함수를 식별합니다. |
| MIPS64r2 n32, 빅 엔디언과 리틀 엔디언 | `UNSAFE`: 64비트 스택 레지스터에 대한 32비트 부호 있는 워드 조건도 확인합니다. |
| MIPS III o32, 빅 엔디언과 리틀 엔디언 | 런타임 MMU 변환이 필요한 접근은 `UNKNOWN`이며 이유는 `unresolved-memory-translation`입니다. |
| PowerPC32와 PowerPC64 ELFv1/ELFv2, 빅 엔디언과 리틀 엔디언 | `UNSAFE`: 초기화되지 않은 읽기와 그 함수를 식별합니다. |
| RISC-V ILP32, LP64, ILP32D, LP64D, 리틀 엔디언 | `UNSAFE`: 초기화되지 않은 읽기와 그 함수를 식별합니다. |

링크된 대조 샘플을 다시 빌드하려면 Clang/LLD 22와 GNU PowerPC64 binutils 2.40으로 `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld`를 실행합니다. ELFv1 함수 디스크립터는 GNU ld가 제공합니다.

## 힙 소유권과 디버그 동반 파일

`malloc` 호출은 `void` 함수에서도 포인터를 ABI 반환 레지스터에 남겨 둘 수 있습니다. 일치하는 선언이 있으면 검사는 이 누수와 소유권을 호출자에게 넘기는 함수를 구분할 수 있습니다. x64와 ARM64 PE에서는 PDB 식별 정보, 해당 프로시저의 코드 기여분, CodeView 반환 형식을 확인합니다. 외부 Mach-O dSYM은 이미지와 동반 파일의 아키텍처와 빌드 UUID가 같아야 하며, 맵만으로는 이름만 얻을 수 있습니다. 반환 규약을 해석할 수 없으면 이 패턴에 대해 `UNKNOWN`을 보고합니다.

## 한도와 증거

검사 한 번은 로드된 이미지 하나, 네이티브 리프트 한 번, 프로시저 간 사실 한 벌과 카탈로그에 매칭된 호출 지점을 사용합니다. 각 분석기는 평소의 경로, 단계, 루프, 호출 깊이, 고정점, 솔버 예산을 그대로 적용하며, 검사는 심볼, 카탈로그, 예산 옵션을 받습니다. CLI의 Ctrl-C나 워크벤치의 **검사 취소**는 협조적 중지를 요청합니다. 현재 패스는 다음 체크포인트 전에 끝날 수 있고, 끝난 작업의 증거는 보고서에 남습니다. 데스크톱 워커는 응답이 8 MiB 전송 한도를 넘으면 오류를 보고하므로, 더 큰 보고서는 `neverd scan program -o scan.json`으로 파일에 쓰세요.

검사에는 대상 실행도 Lean 설치도 필요하지 않습니다. 버전 1 보고서는 정적 관찰만 담고 증명 인증서를 발급하지 않으므로, 해결되지 않은 증명 의무는 `UNKNOWN` 판정으로 남습니다. [공유 증거와 M3 파일럿(#1675)](https://github.com/NeverSight/NeverD/issues/1675)을 참고하세요.

## SDK

C에서는 `neverd_session_scan_json(session, NULL)`을 호출하면 기본값으로 실행됩니다. 분석기를 하나만 고르려면 `neverd_scan_options`를 0으로 초기화하고 `struct_size`를 설정한 뒤 `analyzers`에 `NEVERD_SCAN_AUDIT` 또는 `NEVERD_SCAN_HUNT`를 지정합니다. 카탈로그나 예산을 재정의하려면 빌려 온 `neverd_safety_options`를 `analysis`에 넘깁니다. 선택 사항인 `cancel` 콜백과 그 `context`는 반환 전까지 빌린 상태입니다. JSON은 `neverd_free_string`으로 해제합니다. Python에서는 `Session.scan(analyzer="both")`가 부분 결과를 포함해 같은 보고서를 매핑으로 반환합니다. [분석 한도와 증거 필드](memory-safety.md)를 참고하세요.

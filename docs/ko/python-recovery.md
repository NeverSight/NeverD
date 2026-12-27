**언어**: [English](../python-recovery.md) | [简体中文](../zh-CN/python-recovery.md) | [繁體中文](../zh-TW/python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](python-recovery.md) | [Français](../fr/python-recovery.md) | [Deutsch](../de/python-recovery.md) | [Español](../es/python-recovery.md) | [Italiano](../it/python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← 문서 색인](README.md)

# Python 산출물 복원

파일을 [워크벤치](gui.md)에 끌어 놓으면 소스와 원래 명령어를 나란히 볼 수 있습니다.

> 이 페이지는 [영문 가이드](../python-recovery.md)의 요약본으로, 명령, 지원하는 입력, CPython 버전 표, 보고서 필드와 한도, 검증 명령을 담고 있습니다. 픽스처별 적용 범위의 세부 사항은 영문 가이드를 참고하세요.

**명령 팔레트 → Python 소스 복원…** 메뉴나 `neverd python`으로 파일 또는 PyInstaller 디렉터리를 검사합니다. 두 방법 모두 같은 오프라인 C++ 리더와 같은 `language-recovery-v1` 보고서를 사용합니다. 리더는 코드 객체를 데이터로만 다루므로, 복원에 Python 인터프리터나 패키저는 필요하지 않습니다.

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

구성 요소 ID는 인벤토리에서 읽고, 함수 ID는 선택한 구성 요소나 진입 스크립트의 보고서에 속합니다. 기본 패키지 뷰는 진입 스크립트를 보여 주고 실행 순서상 마지막 스크립트를 선택합니다. 모듈을 선택하면 그 모듈 자체의 함수를 요청하고, 명령어를 선택하면 재구성된 줄이 있을 때 그 줄로 이동합니다. **근거**에는 JSON과 같은 진단과 매핑이 표시됩니다. 복사와 소스 내보내기는 선택한 함수를 대상으로 하고, 보고서 내보내기에는 요청 전체의 인벤토리가 포함되며, 모든 파일 내보내기에는 새 경로가 필요합니다. Ctrl+C 또는 **취소**로 작업을 중지합니다.

요청한 본문을 쓸 수 있으면 Python 소스 내보내기가 성공하고, 완전한 소스·디스어셈블리·인벤토리 보고서라면 JSON 내보내기도 성공합니다. 일부만 끝났거나 실패한 작업도 진단 JSON을 쓰고 0이 아닌 상태를 반환합니다. 네이티브 명령은 선택한 바이트의 SHA-256을 다시 확인한 뒤 내보내고, 일반 네이티브 분석 세션을 열어 발견한 함수를 출력합니다. **네이티브 분석에서 열기…** 는 워크벤치에서 파일을 열기 전에 같은 동일성 확인을 수행합니다.

## 입력

| 파일 | 근거와 결과 |
| --- | --- |
| 원본 `.py` | `extracted_source`. 내보내기는 BOM과 줄 끝 문자를 포함해 원본 바이트를 그대로 보존합니다. UTF-8, ASCII, Latin-1은 텍스트로 볼 수 있고, 다른 인코딩은 내보낼 수 있는 바이트와 표시용 진단을 남깁니다. |
| `.pyc` | 매직 넘버가 코드 객체, 오피코드, 줄 테이블의 레이아웃을 정하며, 타임스탬프나 해시 헤더는 각자의 필드를 유지합니다. 소스 파일이 최신인지는 대응하는 원본이 있어야 판단할 수 있습니다. |
| 원시 marshal 코드 | `.marshal` 파일에는 검증된 CPython 프로필을 명시해야 합니다. 패키지에 담긴 코드는 바깥쪽 cookie나 PYZ 매직 넘버에서 버전을 얻고, 근거가 충돌하면 진단을 냅니다. |
| PyInstaller onefile, onedir, CArchive, PYZ | zlib 멤버를 펼치기 전에 멤버 이름, 범위, 겹침을 검증합니다. 인벤토리에는 진입 스크립트, 모듈, 패키지, 데이터, 네이티브 이미지가 포함되며, 외부 의존성은 패키지 이름과 멤버 이름을 유지하고 해결되지 않은 항목은 `missing_member`로 표시합니다. |
| Cython, Nuitka 및 기타 네이티브 이미지 | 유효한 Mach-O, ELF, PE 객체는 네이티브 백엔드로 넘기며, `PyInit_` 심벌이 확장 모듈의 근거가 됩니다. 심벌이 제거된 이미지는 네이티브 형식만 남을 수 있습니다. |
| Ren’Py | `renpy` 프로필은 버전 근거가 있는 지원 대상 Python 소스, 디스크 바이트코드, PyInstaller 멤버를 받아들입니다. Ren’Py 스크립트 컨테이너(`.rpyc`)는 지원하지 않습니다. |

## CPython 릴리스 표

각 행은 기록된 CPython 인터프리터가 만든 바이트코드 파일을 사용합니다. 픽스처에는 모듈 하나, 중첩된 코드 객체 둘, 산술 연산, 조건 분기가 들어 있습니다. 컴파일러 디스어셈블리가 독립적인 바이트 오프셋과 니모닉을 제공하고, 복원한 모듈을 같은 인터프리터에서 실행해 두 분기와 함수 결과를 확인합니다. 매직 넘버는 디스크 레이아웃을 식별하며, 여러 패치 릴리스가 같은 값을 공유할 수 있습니다.

| CPython | 테스트한 생성 도구 | 매직 바이트(파일 내 순서) |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1과 1.2는 디스크 시그니처와 명령어 레이아웃이 같습니다. 자동 감지는 두 후보를 모두 보고하고, 프로필을 명시하면 기록된 생성 도구가 선택됩니다. CPython 0.9.8은 코드 이름을 생략하므로 함수 이름은 증명된 바깥쪽 대입에서 가져옵니다.
- 중첩 함수는 개별로 선택할 수 있으며, 그 보고서에는 매개변수 기본값이 바깥쪽 함수의 바인딩에서 왔는지, 코드 객체의 매개변수 이름만 얻을 수 있었는지가 표시됩니다. 피연산자 누락, 지원하지 않는 명령어, 증명되지 않은 정리 영역은 해당 함수에 진단으로 붙고, 검증된 형제 함수는 계속 접근할 수 있습니다.
- CPython 3.11 이상은 디스크 캐시 범위, 위치 데이터, 예외 테이블 영역을 유지합니다. 검증된 소스 규칙에 해당하지 않는 함수는 디코딩한 명령어 근거를 유지합니다.

## 보고서 읽기

- `components`에는 논리적 멤버 이름, 부모, ID, 크기, 내용 SHA-256, 백엔드가 저장되며, 압축된 멤버는 저장 크기와 해시도 기록합니다. `stored_offset`은 바로 위 컨테이너를 기준으로 하고, 백업 파일에서의 물리적 위치를 알 수 있으면 `stored_file_offset`과 `data_file_offset`이 함께 들어갑니다. onedir 루트는 정렬된 이름과 파일 식별자의 해시입니다.
- `functions`는 펼친 구성 요소 안에서 코드 객체와 바이트코드의 오프셋을 알려 줍니다. 디코딩이 끝난 경우 각 명령어에는 바이트 PC, 구성 요소 오프셋, 인코딩 길이, 검증된 제어 흐름 후속 정보가 붙습니다. `original_line`은 컴파일러의 줄 테이블을, `source_line`은 표시 중인 함수를 가리킵니다. 3.11에서는 `opcode_pc`가 피연산자 접두 바이트 뒤의 오피코드를, `cache_units`가 뒤따르는 2바이트 셀의 수를, `exception_regions`가 보호되는 반개방 바이트 범위, 핸들러 대상, 언와인드 깊이, 저장된 명령어 플래그를 나타냅니다.
- 피연산자가 코드 객체의 표 항목을 가리키는 명령에는 `argument`가 붙습니다. Python 표기법의 상수, 이름, 지역 변수, 셀 또는 자유 변수, 비교 연산, 또는 `BINARY_OP`·`IS_OP`·`CONTAINS_OP`의 연산자입니다. 48바이트보다 긴 항목은 `constants[6]`처럼 위치로 나타냅니다. 각 함수는 피연산자가 가리키는 표를 나열합니다. `constants`(각 항목은 최대 1,024바이트까지 표시하고 잘린 곳을 표시하며, 작업 전체의 상수 텍스트 256 KiB를 넘은 항목은 `null`이고 `constants_complete: false`가 붙음), `names`, `locals`, 그리고 3.11 이전에는 `cells`와 `free`입니다.
- `reconstructed_source`와 `extracted_source`는 출처가 다른 소스를 공개하고, `disassembly_only`는 디코딩 근거를 공개합니다. `available`은 선택할 수 있는 패키지 모듈을, `metadata_only`는 인벤토리나 네이티브 경로를 나타냅니다. 부분 완료, 잘못된 형식, 미지원, 누락, 취소, I/O, 예산 초과 결과에도 각각 명시적인 상태가 있습니다. 바이트를 보존하는 추출에서는 `source_base64`가 선택적인 표시용 텍스트보다 우선합니다.
- 한 작업은 입력 256 MiB, 펼친 멤버당 32 MiB, 누적 펼침 128 MiB까지 받아들입니다. 그 밖의 한도는 구성 요소 4,096개, 깊이 64, marshal 객체와 슬롯 131,072개, 코드 객체 1,024개, 명령어 워드 16,384개, 소스 생성 작업 예산 1 MiB, 직렬화된 보고서 4 MiB입니다. 예산 진단은 끝내지 못한 작업을 알려 줍니다.

## 검증 재현

- `unittests/python/fixtures` 아래의 자체 소스와 매니페스트에는 생성 도구 버전, 플랫폼, 아키텍처, 빌드 플래그, 다이제스트, 바이트, 독립적인 명령어 관측값이 기록되어 있습니다. 일반 CTest는 저장된 산출물을 사용하므로 생성 도구가 필요 없으며, 동작 비교는 이 통제된 프로그램에만 적용됩니다.
- CPython 3.10.16에서는 `python unittests/python/qualify.py --neverd /path/to/neverd`가 자체 원본 프로그램과 복원한 텍스트를 같은 최적화 수준으로 다시 컴파일해 얻은 관측값을 비교합니다. `--check-producer`(PyInstaller 6.16.0과 Clang 필요)를 붙이면 매니페스트 입력을 다시 생성하고, `--bundles`를 붙이면 완전한 onefile·onedir 배포본을 빌드합니다. CPython 3.11.11에서는 `python unittests/python/qualify311.py`가 디스크 레이아웃과 언와인드 기준을 재현합니다.
- `fixtures/releases.json`의 각 항목에 대해 `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd`를 실행합니다. 자체 바이트코드를 다시 생성하고, 명령어 오프셋과 이름을 비교하며, 복원한 테스트 프로그램만 실행합니다.

바이트코드, 위치, 예외, 패키징 레이아웃은 버전마다 다릅니다. 참고 자료: [CPython 3.10 디스어셈블리](https://docs.python.org/3.10/library/dis.html), [CPython 3.11 디스어셈블리](https://docs.python.org/3.11/library/dis.html), [3.11 위치 인코딩](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md), [3.11 예외 테이블](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt), [PEP 552](https://peps.python.org/pep-0552/), [PEP 626](https://peps.python.org/pep-0626/), [PyInstaller 아카이브 형식](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives).

**언어**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← 문서 색인](README.md) · [Python SDK](python-plugins.md)

# 아키텍처 플러그인 작성하기

프로세서 플러그인은 파일 형식과 레지스터 구성, 명령어 경계, 디스어셈블리 표기,
LowIR 의미를 정의합니다. NeverD 코어에 새 CPU를 추가하지 않아도 됩니다.
한 번 등록하면 기존 워크벤치에서 파일을 열고 디스어셈블리를 보면서
스페이스바로 제어 흐름 그래프를, F5로 의사 코드를 확인할 수 있습니다.

CLI에서 `neverd arch`는 `--plugin`으로 지정한 Python 파일 하나만 불러옵니다.
플러그인 디렉터리를 검색하거나 입력을 네이티브 실행 파일로 열지 않습니다.
`--list`도 현재 사용자 권한으로 모듈을 가져옵니다. **코드를 먼저 검토하고
신뢰하는 플러그인만 사용하세요.**

<!-- i18n-section: examples -->
## 두 예제 실행하기

[Release 빌드](../../CONTRIBUTING.md#choose-a-build-profile)에 `NEVERD_BUILD_SHARED=ON`,
`NEVERD_ENABLE_PYTHON_PLUGINS=ON`을 설정하고 CPython 3.10 이상 개발 파일을 준비합니다.
워크벤치에는 `NEVERD_BUILD_GUI=ON`도 필요합니다. CLI만 사용한다면 `neverd-gui`와
`neverd-worker` 대상은 생략해도 됩니다. 출력 파일 이름이 사용 중이 아닌지 확인한 뒤
저장소 루트에서 실행합니다. 설치판에서는 빌드를 건너뛰고 `nd`와 `sdk`를 같은 배포본의
실행 파일과 Python SDK 경로로 설정합니다.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py)은 `acc`에 41을 넣고 1을 더한 뒤 반환합니다.
[두 번째 예제](../../pluginsdk/python/fixtures/architecture_demo.py)는 **파서 테스트용 합성 데이터이며
CPU 업데이트 파일이 아닙니다**. `uc_1fc0`에서 `rdx = rax - 42`를 계산하고 결과가 0인지
`uc_zf`에 기록합니다. 0이면 `rcx = rax ^ 0x55`, 아니면 `rcx = rax + 1`이 됩니다.
계산 결과는 하위 64비트만 유지합니다. 반환값은 `rcx`가 아니라 상태 ABI의 완료 상태입니다.

선형 목록에는 쓰이지 않는 슬롯을 포함해 320개 레코드가 있습니다. 매핑된 2304바이트 중
72바이트에 도달할 수 있습니다. 기본 블록 3개와 시퀀스 워드 2개를 포함한 명령어 10개가 보입니다.

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## 워크벤치에서 예제 열기

1. 같은 빌드의 NeverD에서 **플러그인 → 플러그인 관리자… → 프로세서 등록…**을 선택합니다.
   `sdk/python/examples/zenella.py`를 골라 경로를 확인한 후 신뢰를 승인합니다.
   GUI 프로세스 플러그인 매니페스트가 아닙니다. 생성한 샘플 파일만 있으면 됩니다.
   별도 뷰어나 CLI 보고서는 필요 없습니다.
2. **파일 → 열기**에서 `zen2-demo.bin`을 선택합니다. 헤더에 따라
   **Zenella — amd_zen2_ucode**가 선택됩니다. 오프셋과 진입점은 기본값으로 둡니다.
   함수 목록에서 `uc_1fc0`을 열고 `0x380`의 `mov.q rcx, rax`를 확인합니다.
3. 디스어셈블리에서 **스페이스바**를 누릅니다. `0x390`이 있는 블록에서 `0x398`과
   `0x3a4`로 분기합니다. **F5**로 현재 함수를 열면 한 경로에서 1을 더하고 다른 경로에서
   `0x55`와 XOR 연산을 합니다. 그래프와 의사 코드는 디스어셈블리 문자열을 해석하지 않고
   검증된 연산을 사용합니다. XOR 문에 커서를 놓고 **Tab**을 누르면 `0x3a4` 명령어로 돌아갑니다.
4. `examples/tiny_arch.py`도 등록합니다. `tiny8.bin`을 열 때는 **Tiny8 — tiny8**을 직접
   선택합니다. `0x0`도 유효한 PC입니다. F5를 누르면 `state->acc`가 `0x2A`로 바뀝니다.

등록 시 **로컬 경로**를 기억합니다. 활성화한 스크립트는 파일 식별 단계부터 분석 프로세스에서
실행될 수 있으며 샌드박스로 격리되지 않습니다. 관리자에서 비활성화하거나 등록을 해제해도
파일은 삭제되지 않습니다. 플러그인 변경 후에는 입력을 다시 엽니다. 프로젝트의 `load.json`에는
플러그인 이름, ISA ID, 파일 오프셋, 선택적 논리 진입점만 저장하고 Python 경로는 저장하지 않습니다.
다른 컴퓨터에서는 신뢰하는 사본을 먼저 등록합니다. 오프셋은 컨테이너의 위치이고 진입점은
논리 PC입니다. 예를 들어 두 번째 패키지는 오프셋을 더하지 않고 `0x3a4`로 지정합니다.

목록, 도달 가능한 CFG, LowIR, 소스 뷰를 사용합니다. 네이티브 ABI를 가정하지 않으며 고속
디컴파일과 어셈블리 패치는 지원하지 않습니다. 디스어셈블리만 제공하는 ISA는 CFG나
의사 코드를 생성할 수 없습니다. 중간에 디코딩을 거부하면 성공한 부분과 실패 이유만
표시하고 누락된 의미를 추측하지 않습니다. 이식할 때는 Binary Ninja 모듈을 가져오는 대신
파일 매핑, 디코더, 명령어 의미를 구현합니다. 두 예제 모두 NeverD SDK와 Python 표준 라이브러리만 씁니다.

<!-- i18n-section: authoring -->
## 나만의 프로세서 만들기

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py)을 저장소 루트에 `mine.py`로 복사합니다.
플러그인 이름 `Tiny8`을 `TinySub`로, ISA ID `tiny8`을 `tiny_sub`로 바꿉니다.
뺄셈을 추가하려면 `decode`에서 `if opcode not in` 다음에 오는 튜플에 `0x21`을 추가하고
`n = data[1]` 바로 아래에 다음 두 줄을 넣습니다. 앞의 공백 네 칸을 유지합니다.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

이 바이트열은 `41 - 1`을 뜻합니다. `mine.py`를 등록하고 `tiny-sub.bin`을
**TinySub — tiny_sub**로 엽니다. CLI와 F5 모두 `state->acc` 값이 `0x28`이어야 합니다.
이제 파일 형식과 명령어 집합에 맞게 `load`와 `decode`를 바꿉니다.
다시 빌드하거나 Binary Ninja를 설치할 필요가 없습니다.

1. `ArchitecturePlugin` 하위 클래스에 `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`를
   붙입니다. `architectures`는 고유 ID를 가진 `Architecture` 객체의 튜플입니다. 한 파일에 ISA를
   여러 개 정의할 수 있습니다. 목록만 제공하면 레지스터는 생략합니다. 내용으로 확실히 판단할 수
   있을 때만 `probe(data)`를 구현하여 등록한 ID 또는 `None`을 반환합니다. 탐지 함수가 없어도
   헤더 없는 ISA를 직접 선택할 수 있습니다.
2. `Register(name, offset, size)`는 바이트 오프셋 오름차순으로 겹치지 않게 선언합니다.
   이름은 키워드가 아닌 고유한 C 식별자를, 크기는 1, 2, 4, 8바이트 중 하나를 사용합니다.
   마지막 필드 끝이 상태 영역의 끝입니다. `reg.view(2, 1)`은 1번과 2번 바이트만 다룹니다.
   상위 바이트를 지워야 한다면 명시적으로 확장 연산을 내보냅니다.
3. `load(data, architecture)`는 지정한 파일 오프셋부터의 바이트와 선택적 ISA ID를 받습니다.
   컨테이너를 검사하고 모호한 선택을 거부한 뒤
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`를 반환합니다.
   `base`는 `code[0]`의 논리 PC입니다. 레이블도 논리 PC를 가리킵니다. `code`가 `data`의
   연속된 원본 조각이면 `file_offset=...`로 상대 위치를 지정합니다. SDK는 바이트를 대조하고
   입력 전체가 그대로면 0으로 판단합니다. 변환한 코드는 이 값을 생략합니다. 메타데이터는 JSON과
   호환되어야 합니다. `regions=(FileRegion(name, offset, size, kind), ...)`로 `data` 기준의
   정렬된 비중첩 영역을 선언합니다. `info`는 컨테이너 오프셋을 더한 절대 위치를 표시합니다.
4. `decode(window, pc)`는 현재 범위에서 최대 4096바이트를 받아
   `Instruction(size, text, (op(...), ...))`를 반환합니다. 주소 순서대로 호출된다는 보장이 없으므로
   이웃 명령어는 이전 호출 상태가 아니라 PC와 매핑된 바이트로 확인합니다. 명령어는 ISA의
   바이트 순서에 따르지만 레지스터 상태 영역은 항상 리틀 엔디언입니다.
5. `const(value, size)`는 부호 없는 비트 패턴이고 `temp(byte_offset, size)`는 명령어별 임시 값입니다.
   직접 `COND_BR`에는 8바이트 대상과 1바이트 조건이 필요하고 `RETURN`은 경로를 끝냅니다.
   [연산 규약](../bytecode-profiles.md#semantic-contract)을 참고하세요.
   길이만 알면 `Instruction(size, text, unsupported=reason)`을 반환합니다.
   길이도 모르면 `ValueError`를 발생시킵니다. NOP로 대체하지 마세요.
6. 기본 함수 범위는 진입점부터 매핑 끝까지입니다. 여러 함수는 끝을 제외하고 겹치지 않는
   `functions=(FunctionRange(entry, end, name), ...)`로, 외부 직접 호출은 `bindings={pc: name}`으로
   지정합니다. 한 진입점을 선택하면 다른 선언된 함수는 이름이 있는 호출 대상이 됩니다.

SDK는 [외부 바이트코드 프로필](../bytecode-profiles.md)과 디코더를 공유합니다.
NeverD는 폭, 임시 값의 데이터 흐름, 제어 대상, 인코딩 중첩, 호출 바인딩을 검사합니다.
도달 가능한 LowIR 블록을 만든 후 레지스터를 상태 ABI로 변환합니다. 결과는 플러그인이
정의한 의미를 나타낼 뿐 실제 하드웨어와의 일치를 증명하지 않습니다.

<!-- i18n-section: interfaces -->
## 뷰와 인터페이스

| 옵션 | 의미 |
| --- | --- |
| `--list` | 입력 없이 ID, 바이트 순서, 디스어셈블리와 의미 변환 지원 여부 확인 |
| `--view info` | 파일 영역, 매핑, 필드, 레이블, 함수 범위와 메타데이터 |
| `--view disasm` | 선형 목록과 길이를 아는 미지원 레코드의 거부 이유 |
| `--view check` | 실행하지 않고 도달 가능한 범위를 검증하고 집계 |
| `--view lowir` | 검증된 도달 가능 명령어와 플러그인이 제공한 스칼라 연산 |
| `--view cfg` | ABI 변환 전의 반개구간 기본 블록과 후속 논리 PC |
| `--view xrefs` | 출발 명령어 PC별 직접 분기와 호출. 암시적인 순차 진행은 제외 |
| `--view pseudocode`(기본) | 레지스터 필드를 표시하는 열람용 HighC. 컴파일용이 아님 |
| `--view report --json` | 한 번의 순회로 의사 코드, CFG, 직접 참조, 도달 가능한 디스어셈블리 출력 |
| `--view highc` / `--view llvmc` | 호출자가 바이트 상태 영역을 제공하는 C. `--optimize`는 `llvmc`만 지원 |

`--arch ID`는 ISA, `--offset N`은 컨테이너 위치, `--entry PC`는 논리 진입점(10진수 또는 `0x`)을
지정합니다. `--entry 0x3a4`는 두 번째 패키지만 선택합니다. `--json`은 구조화된 결과를 출력하고
`-o PATH`는 새 파일만 만듭니다. 도달 가능한 연산이 지원되지 않으면 부분 소스 없이 복원 전체가
실패합니다. 입력 한도는 64 MiB입니다. 명령어나 생성한 C를 실행하지 않습니다. C의 `LOAD`와 `STORE`는
게스트 메모리가 아니라 호출자가 제공한 **호스트 주소**를 사용합니다.
[상태 의미](../bytecode-profiles.md#semantic-contract)를 참고하세요.

Python에서 `plugin.analyze(data, view="report", ...)`는 사전을 반환합니다. `list`, `probe`, `info`,
`disasm`은 SDK만 있으면 됩니다. 복원하려면 내장 호스트를 쓰거나 `neverd_plugin.ffi`에서
`HostAPI`를 가져와 `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`를 전달합니다.
[C API](../../include/neverd/sdk/NeverDCAPIPlugin.h)에서는 `neverd_plugins_load_file`과
`neverd_plugins_init` 이후 `neverd_plugins_architecture_json_v1`을 호출합니다.
`{"schemaVersion":1,"view":"report"}`에 선택적으로 `architecture`, `entry`, `offset`, `optimize`를
추가합니다. 널이면 `neverd_last_error`를, 아니면 JSON의 `ok`와 `text` 또는 `error`를 확인합니다.
문자열은 `neverd_free_string`으로 해제하고 플러그인을 종료합니다.

워크벤치의 **파일 세션**에서는 같은 세션에서 플러그인을 로드하고 초기화합니다.
`{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}`를
`neverd_session_set_load_options`에 전달한 뒤 `neverd_session_load`를 호출합니다.
`neverd_function_disasm_json`, `neverd_cfg_json`, `neverd_decompile`에는 논리 PC를 전달합니다.
모든 조회가 끝날 때까지 플러그인을 종료하지 않습니다.

<!-- i18n-section: zenella -->
## Zenella 예제의 범위와 한계

어댑터 [zenella.py](../../pluginsdk/python/examples/zenella.py) 는 함께 제공되는 [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) 디코더(GPL-3.0-only)를 사용합니다. Python SDK에서 [neverd_zenella](../../pluginsdk/python/neverd_zenella/NOTICE) 디렉터리를 `examples`와 같은 위치에 두세요. 어댑터만 등록하면 되며 Binary Ninja는 필요 없습니다.

**파일 → 열기**로 생성한 예제를 엽니다. 다른 파일에 포함되어 있다면 헤더의 파일 오프셋을 입력합니다. **플러그인 → Zenella**에서 현재 세션의 읽기 전용 보고서를 엽니다. 테이블은 데이터로 매핑하며 파일을 바꾸면 보고서가 지워집니다.

- `amd_zen1_ucode`, `amd_zen2_ucode`: 함수 목록에서 64개 패키지 중 하나를 선택합니다. 스페이스바와 F5는 앞 패키지로 가는 분기도 따라갑니다. `listing`은 ZenUtils 지시문과 논리 일치 레지스터 44개를 표시합니다. 392바이트 상태에는 레지스터 32개, 세그먼트 기준 주소 16개와 플래그 두 세트가 있습니다. 조건부 MOVXY와 가변 시프트 및 회전은 LowIR로 변환합니다. 효과가 불분명한 연산, SCL/SCR, 외부 ROM 분기에서는 복원을 멈춥니다.
- `amd_prezen_ucode`: K8/K10의 저장된 트라이어드(`0x40`)와 디코딩된 사본(`0x15000`)을 비교합니다. 스페이스바로 분기와 핸들러 경로를 봅니다. 데이터 연산의 의미를 모르므로 F5는 지원하지 않습니다.
- `amd_zen5_ucode`: `layout`과 `structure`에서 CPUID, 일치 및 마스크 테이블, 추정 피연산자, NOP 구간과 마무리 구간을 봅니다. `flow`와 `flow-detail`은 실험적인 순서 보고서이며 CFG나 의사 코드가 아닙니다. 암호화된 본문은 해석하지 않습니다.

프로세서 옵션을 비우면 기본 배치를 사용합니다(0x8015는 31+31워드, 본문 시작 0x420, 0x8010은 균등 분할 탐색). 다른 가설은 아래 옵션을 넣어 다시 엽니다. CLI에서는 아키텍처 ID와 콜론 뒤에 같은 문자열을 씁니다. 합성 예제는 업데이트를 설치하거나 실행하지 않습니다.

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

직접 플러그인을 작성할 때 공유 영역의 진입점은 `roots`, 저장 데이터는 `data_base`, 이름이 있는 텍스트는 `reports`에 지정합니다. `graph_only=True`이면 `transfers` 생략은 순차 진행, `()`는 중단, 쌍은 분기 대상과 다음 명령을 뜻합니다. `configuration` 힌트는 `load_configured`를 활성화합니다.

**언어**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← 문서 색인](README.md)

# 오브젝트 검사기

> 이 안내서는 일반 검사와 범위가 제한된 편집 방법을 설명합니다. 프로필별 지원표, 참조 규격, 전체 측정 결과는 [영어 안내서](../object-inspector.md)에 있습니다.

오브젝트 검사기는 프로그램 분석 전에 로컬 산출물의 디스크 구조를 읽습니다. CLI, 버전 1 C API, Qt 워크벤치가 같은 쿼리, 필드 ID, 좌표, 진단 및 검증 규칙을 사용합니다. (`neverd_object_inspector_json_v1`)

## Unreal Engine 버전 증거

**오브젝트 검사기 → 헤더**에서 에셋 또는 `Build.version`을 엽니다. Windows 모듈에서는 **버전 정보**를 선택합니다. CLI와 오브젝트 검사기 C API에서도 같은 행을 볼 수 있습니다.

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file`은 [지문 데이터베이스](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json)의 정확한 SHA-256 파일 일치를 식별합니다. UE1과 UE2 대조는 `out_of_scope`로 표시됩니다. 파일 일치는 그 디렉터리의 다른 파일을 식별하지 않습니다.
- `summary.unreal_serialization`은 리틀엔디안 패키지 버전 접두어의 후보 계열을 나열합니다. 여러 릴리스가 공유하거나 소스 표가 다투는 값은 모호한 상태로 남습니다. 태그만으로는 UDK 신원을 확립할 수 없습니다. 이 판독기는 에셋의 나머지를 검증하지 않습니다.
- `summary.unreal_build`는 객체 키로 시작하는 압축 JSON을 포함해 매니페스트 선언을 기록합니다. 변경 목록이 0이면 null로 나타납니다. PE 버전 페이지의 `summary.unreal_module`은 고정 파일 버전과 단일 버전 리소스의 릴리스 분기를 비교합니다. 불일치는 충돌입니다. 숫자 제품 문자열만으로는 Unreal을 식별할 수 없습니다.

- 장식 이름이 Unreal 심볼 표에 등록된 MSVC 클래스/이름 접두어로 시작하면 PE 가져오기 행은 `evidence.unreal_symbol`을, 내보내기 행은 `evidence.unreal_symbols`를 가질 수 있습니다. `import_prefix` 일치는 그 모듈이 가져오기 표를 통해 그 심볼을 참조한다는 것만 증명합니다. `export_prefix` 일치는 그 모듈이 그 이름을 공개한다는 것만 증명합니다. 어느 쪽도 스트립된 바이너리의 구현 위치, ABI, 기계어 패턴을 정하지 않습니다.

검사기에 표를 넣으려면 CMake를 구성하기 전에 고정된 `signatures` 하위 모듈을 초기화합니다. 없던 하위 모듈을 초기화한 뒤에는 다시 구성합니다. 표가 없으면 패키지와 매니페스트 보고는 `unreal_database: false`를 보이고, 계열을 추론하지 않은 채 저장된 필드를 유지합니다. 이 읽기 전용 결과는 ABI를 고르지 않고 함수 이름도 적용하지 않습니다.

## 산출물 검사

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

요약에는 선택한 입력에서 사용할 수 있는 표가 표시됩니다. `--section` 또는 `--segment`로 구조를 좁히고, `--range=KIND:START:SIZE`로 저장 범위나 대상 범위를 찾고, `--bytes=START:SIZE`로 지정된 물리 바이트 범위를 읽습니다. JSON 좌표는 정밀도를 유지하는 16진수 문자열입니다.

**보기 → 검토 도구 → 오브젝트 검사기**를 선택합니다. 레이아웃을 복원하면 워크벤치에서 연 주 프로그램이나 스크립트가 표시됩니다. 파일을 바꾸면 내용이 갱신되고 프로젝트를 닫으면 내용이 지워집니다. 프로젝트가 열려 있는 동안은 검사기에서만 다른 파일이나 폴더로 전환할 수 없습니다. 숨긴 탭을 다시 열면 표와 필터가 유지됩니다. 레이아웃을 복원해도 최근 파일이 자동으로 열리지 않습니다.

열린 프로젝트가 없으면 독립된 오브젝트 파일이나 폴더를 탭에 끌어다 놓습니다. **명령 팔레트**에서 **오브젝트 파일 검사…** 또는 **산출물 폴더 검사…** 명령을 실행해도 됩니다. 탭 안에는 파일이나 폴더를 선택하는 버튼이 없습니다.

표를 고르고 필드를 검색한 뒤 Enter 키를 누르거나 열 제목을 클릭해 정렬합니다. 대소문자를 구분하지 않고 비교한 이름이나 정렬 기준인 숫자 값이 같으면 기본 정렬이 내림차순이어도 해당 행은 필드 ID의 사전식 오름차순으로 표시됩니다. **필드 16진수**에는 필드의 인코딩, **대상 16진수**에는 필드가 참조하는 파일 데이터가 표시됩니다. **디스어셈블리**를 열려면 워크벤치가 연 입력 안에서 명령어 위치를 하나로 결정할 수 있어야 합니다.

일반 폴더에서는 현재 단계의 항목만 표시합니다. 이름으로 필터링한 뒤 두 번 클릭하거나 Enter 키를 눌러 항목을 엽니다. **폴더로 돌아가기**를 선택하면 필터링한 목록으로 돌아갑니다. 앱 번들(`.app`)은 이전처럼 하나의 산출물로 열립니다.

**편집할 수 있는 필드 찾기** 기능은 현재 페이지와 표시된 각 표의 첫 페이지를 확인합니다. 결과가 없더라도 다음 페이지에 편집 가능한 필드가 있을 수 있습니다.

수정할 행을 마우스 오른쪽 버튼으로 클릭하고 **값 편집**을 선택하면 그 자리에서 값을 바꿀 수 있습니다. 행을 두 번 클릭하거나 선택한 뒤 F2 또는 Enter 키를 눌러도 됩니다. 길이가 고정된 텍스트에는 원래 문자 수만큼 인쇄 가능한 ASCII 문자를 입력합니다. **16진수로 편집**에서는 두 자리가 한 바이트이며 전체 바이트 수는 그대로 유지합니다. Enter 키로 확정하거나 Esc 키로 입력을 취소합니다. 확정한 변경 사항은 실행 취소하거나 다시 실행할 수 있습니다. 마우스 오른쪽 버튼을 눌러 **원래 값 복원**을 선택할 수도 있습니다.

PE 데이터 디렉터리의 각 8바이트 항목은 4바이트 주소(일반적으로 RVA, 인증서 테이블의 경우 파일 오프셋)와 4바이트 크기로 구성됩니다. 예를 들어 `00 50 00 00 b0 01 00 00`은 RVA `0x5000`과 크기 `0x1b0`(432바이트)을 나타냅니다. 주소나 크기를 두 번 클릭하면 해당 값만 편집할 수 있습니다. 항목 전체를 편집하려면 편집 가능한 행을 마우스 오른쪽 버튼으로 클릭하고 **8바이트 전체 편집**을 선택하세요. 복사본을 열기 전까지 대상 범위는 원본 파일을 기준으로 표시됩니다.

필드 세부 정보에서 `−`는 원래 바이트를, `+`는 변경한 바이트를 나타냅니다. 기호를 제외하고 값만 선택할 수 있습니다. **다른 이름으로 저장…** 명령을 선택하면 원본을 덮어쓰지 않고 검증된 사본을 새 파일로 저장합니다. 탭이 숨겨져 있어도 저장하지 않은 변경 사항이 있으면 종료 시 확인 메시지가 표시됩니다.

구조 트리에서 표의 표시 이름, 영어 이름 또는 ID로 필터링할 수 있습니다. Mach-O에서 ‘동적 라이브러리’, `Dynamic Libraries`, `dylibs`로 검색하면 같은 표가 나옵니다.

필드 필터를 적용하면 이전 결과와 필드 세부 정보가 지워집니다. 처리 중에 필터를 다시 적용하면 마지막 결과만 표시됩니다. 세부 정보 창에는 첫 번째로 일치하는 필드가 표시되며, 일치하는 필드가 없으면 빈 상태로 유지됩니다.

| 위치 | 의미 |
| --- | --- |
| 파일 | 입력이나 이름으로 지정한 독립 저장 멤버의 물리 바이트 |
| 슬라이스, 멤버 | 컨테이너에서 선택한 항목을 기준으로 한 오프셋 |
| 디코딩 | 디코딩된 멤버나 원본 표현 안의 오프셋 |
| RVA, VA, VM | PE 상대 주소, 가상 주소 또는 프로필 전용 가상 주소 |
| PC | 선택한 바이트코드 영역의 명령어 좌표 |

ELF의 0으로 채운 범위에는 가상 위치만 있습니다. PE 인증서 디렉터리 항목의 인코딩과 인증서 데이터에는 각각 파일 범위가 있습니다. 압축 멤버의 저장 범위와 풀린 필드의 오프셋은 서로 다른 좌표입니다. 서로 다른 Mach-O 슬라이스의 같은 상대 오프셋은 다른 파일 위치를 가리킵니다.

## CLI 편집 계획과 내보내기

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

버전 1 계획은 원본 SHA-256, 프로필 및 해당하는 슬라이스, EVM 계약, 하드포크와 연결됩니다. 동일 너비의 필드 작업은 고정 `field`와 16진수 `old_bytes` 및 `new_bytes`를 포함합니다. `mapped_bytes`에는 `va`가 필요하며 기존 바이트 오버레이의 매핑과 재배치 검사를 통과해야 합니다.

CLI와 워커는 여전히 편집 계획 프로토콜을 사용합니다. 워크벤치에서는 필드를 직접 편집하므로 별도로 변경 사항을 준비할 필요가 없으며, 계획을 가져오거나 내보내거나 미리 보는 메뉴도 없습니다. 임시 출력은 다시 읽어 검증하며 원본 파일은 보존합니다. `changes`에는 다시 계산되는 0이 아닌 PE 체크섬을 포함한 정확한 차이가 표시됩니다. 빈 바이트 보존 계획은 패딩과 후행 데이터를 포함해 원본 전체를 복사합니다.

편집할 수 있는 서명되지 않은 PE 파일에서는 선택적 헤더의 `MajorImageVersion`과 `MinorImageVersion`에 0에서 65535 사이의 정수를 입력합니다. 지원되는 버전 리소스에서는 고정 버전 필드 `FileVersion`과 `ProductVersion`을 `a.b.c.d` 형식으로 편집할 수 있습니다. 각 부분의 범위는 위와 같습니다. 이름이 같은 문자열은 변경되지 않습니다.

`copy_edit`가 있는 필드는 너비를 유지하면서 편집할 수 있습니다. 숫자는 10진수나 0x로 시작하는 16진수로 입력하며 파일의 바이트 순서를 따릅니다. PE에 인증서 테이블이 있으면 사본의 서명이 무효화될 수 있어 저장할 때마다 확인을 받습니다. 원본과 인증서 데이터는 변경되지 않습니다. 지원되는 파일은 **원본과 비교**로 열 수 있습니다.

네이티브 구조 편집은 검증된 미서명 PE와 Mach-O 메타데이터, 링커가 제거할 수 있는 COFF 메타데이터 섹션, 미할당 ELF 노트를 지원합니다. SBF v0 노트는 내보낸 뒤 기존 VM 이미지, 진입점, 함수, 재배치를 비교합니다. EVM 컴파일러 JSON의 범위가 제한된 로컬 주석 편집은 생성 및 런타임 바이트코드와 커밋먼트 상태를 유지합니다.

단독 GGUF는 `gguf_reconstruction`을 명시하고 `keep`, `remove` 또는 `replace`를 선택합니다. 레이아웃 감사에는 전후 오프셋, 패딩, 참조되지 않은 범위가 기록되며 내보낼 때 텐서 메타데이터와 페이로드 다이제스트를 검증합니다. 일반 텐서 목록은 메타데이터를 읽습니다. JavaScript는 기존 오프라인 재작성 검증을 사용해 새 디렉터리로 내보냅니다.

## 지원 범위와 제한

`neverd objdump --capabilities`는 입력 계열, 컨테이너, 프로필, 아키텍처, 파일 유형별 검사·추출·미리 보기·쓰기 지원을 표시합니다. 구조화 쓰기 범위는 해당 프로필을 따릅니다. 분할 GGUF, SBF v1–v4의 구조 편집은 읽기 전용입니다.

원시 입력은 명시적으로 매핑해야 합니다. 아카이브에서는 이름이 모호하지 않은 내장 멤버를 고르며 thin 아카이브는 외부 참조를 표시합니다. APK의 DEX나 `.app` 또는 지원되는 IPA의 Mach-O를 선택해 검사할 수 있습니다. 패키징된 Web 파일에는 정확한 생성 프로필이 필요하며, 내보내기는 새 디렉터리로 합니다. 언와인드와 디버그 표, dyld 캐시 독립 내보내기, 외부 펌웨어 컨테이너, 네이티브 섹션 재배치는 지원표에 별도 항목으로 표시됩니다.

[릴리스 지원표](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## 검증

Release 검증은 실제 Qt 워커에서 좌표, 트랜잭션 내보내기, 로더 회귀를 확인합니다. macOS ARM64에서 125개 테스트가 통과했으며 18개 계획에 대해 Qt와 CLI 간 양방향 재생과 독립 재읽기를 확인했습니다. Windows, Linux, Intel macOS 네이티브 검증은 남아 있습니다.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## 응답 시간 측정

고정 코퍼스는 각각 24,000개 심볼이 들어 있는 PE, ELF, Mach-O로 구성됩니다. 오프스크린 Qt가 실제 워커를 거쳐 첫 표, 정상 상태 필터링 지연, 최대 RSS를 측정합니다. 아래 명령으로 재현할 수 있습니다. 입력 해시와 기존 측정값은 영어 기준 자료에 있습니다. [응답 시간 기준](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```

**언어**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← 문서 색인](README.md)

# 오브젝트 검사기

> 이 안내서는 일반 검사와 범위가 제한된 편집 방법을 설명합니다. 프로필별 지원표, 참조 규격, 전체 측정 결과는 [영어 안내서](../object-inspector.md)에 있습니다.

오브젝트 검사기는 프로그램 분석 전에 로컬 산출물의 디스크 구조를 읽습니다. CLI, 버전 1 C API, Qt 워크벤치가 같은 쿼리, 필드 ID, 좌표, 진단 및 편집 계획을 사용합니다. (`neverd_object_inspector_json_v1`)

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

워크벤치에서 **파일 → 오브젝트 파일 검사…** 또는 **보기 → 하위 보기 열기 → 오브젝트 검사기**를 선택합니다. 표를 고르고 필드를 검색한 뒤 Enter 키를 누르거나 열 제목을 클릭해 정렬합니다. 대소문자를 구분하지 않고 비교한 이름이나 정렬 기준인 숫자 값이 같으면 기본 정렬이 내림차순이어도 해당 행은 필드 ID의 사전식 오름차순으로 표시됩니다. **필드 16진수**에는 필드의 인코딩, **대상 16진수**에는 필드가 참조하는 파일 데이터가 표시됩니다. **디스어셈블리**를 열려면 워크벤치가 연 입력 안에서 명령어 위치를 하나로 결정할 수 있어야 합니다.

필드 필터를 적용하면 이전 결과와 필드 세부 정보가 지워집니다. 처리 중에 필터를 다시 적용하면 마지막 결과만 표시됩니다. 세부 정보 창에는 첫 번째로 일치하는 필드가 표시되며, 일치하는 필드가 없으면 빈 상태로 유지됩니다.

| 위치 | 의미 |
| --- | --- |
| 파일 | 입력이나 이름으로 지정한 독립 저장 멤버의 물리 바이트 |
| 슬라이스, 멤버 | 컨테이너에서 선택한 항목을 기준으로 한 오프셋 |
| 디코딩 | 디코딩된 멤버나 원본 표현 안의 오프셋 |
| RVA, VA, VM | PE 상대 주소, 가상 주소 또는 프로필 전용 가상 주소 |
| PC | 선택한 바이트코드 영역의 명령어 좌표 |

ELF의 0으로 채운 범위에는 가상 위치만 있습니다. PE 인증서 디렉터리 항목의 인코딩과 인증서 데이터에는 각각 파일 범위가 있습니다. 압축 멤버의 저장 범위와 풀린 필드의 오프셋은 서로 다른 좌표입니다. 서로 다른 Mach-O 슬라이스의 같은 상대 오프셋은 다른 파일 위치를 가리킵니다.

## 편집 계획과 내보내기

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

버전 1 계획은 원본 SHA-256, 프로필 및 해당하는 슬라이스, EVM 계약, 하드포크와 연결됩니다. 동일 너비의 필드 작업은 고정 `field`와 16진수 `old_bytes` 및 `new_bytes`를 포함합니다. `mapped_bytes`에는 `va`가 필요하며 기존 바이트 오버레이의 매핑과 재배치 검사를 통과해야 합니다.

Qt에서 편집할 수 있는 필드를 스테이징하고 실행 취소와 다시 실행으로 계획을 바꿉니다. 계획을 가져오면 새로 미리 본 뒤 새 경로로 내보냅니다. 임시 출력은 다시 읽어 검증하며 원본 파일은 보존합니다. `changes`에는 다시 계산되는 0이 아닌 PE 체크섬을 포함한 정확한 차이가 표시됩니다. 빈 바이트 보존 계획은 패딩과 후행 데이터를 포함해 원본 전체를 복사합니다.

네이티브 구조 편집은 검증된 미서명 PE와 Mach-O 메타데이터, 링커가 제거할 수 있는 COFF 메타데이터 섹션, 미할당 ELF 노트를 지원합니다. SBF v0 노트는 내보낸 뒤 기존 VM 이미지, 진입점, 함수, 재배치를 비교합니다. EVM 컴파일러 JSON의 범위가 제한된 로컬 주석 편집은 생성 및 런타임 바이트코드와 커밋먼트 상태를 유지합니다.

단독 GGUF는 `gguf_reconstruction`을 명시하고 `keep`, `remove` 또는 `replace`를 선택합니다. 레이아웃 감사에는 전후 오프셋, 패딩, 참조되지 않은 범위가 기록되며 내보낼 때 텐서 메타데이터와 페이로드 다이제스트를 검증합니다. 일반 텐서 목록은 메타데이터를 읽습니다. JavaScript는 기존 오프라인 재작성 검증을 사용해 새 디렉터리로 내보냅니다.

## 지원 범위와 제한

`neverd objdump --capabilities`는 입력 계열, 컨테이너, 프로필, 아키텍처, 파일 유형별 검사·추출·미리 보기·쓰기 지원을 표시합니다. 구조화 쓰기 범위는 해당 프로필을 따릅니다. 서명된 네이티브 산출물, 분할 GGUF, SBF v1–v4의 구조 편집은 읽기 전용입니다.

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

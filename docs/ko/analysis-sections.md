**언어**: [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← 문서 색인](README.md)

# 활성 분석 이미지에 코드나 데이터 추가

> 이 문서는 [영문 가이드](../analysis-sections.md)를 요약한 것입니다. 모델, 워크벤치 흐름, C ABI와 예제, 한도, 워커 작업, CLI, 검증 명령을 담고 있으며, 목록 회귀의 자세한 기록과 캐시·영속화의 세부 사항은 영문 가이드에 남아 있습니다.

분석 섹션은 호출자가 제공한 바이트를 로드된 네이티브 이미지에 매핑합니다. `BinaryImage`의 세그먼트, 섹션, 심볼을 재사용하고 기존 디코더, 함수 분석, LowIR → MedIR → HighIR → HighC 파이프라인을 그대로 거치므로, 원래의 임포트, 심볼, 전역 변수가 같은 이미지에 남습니다. LLVM IR 변환이나 새 디컴파일러는 관여하지 않습니다.

이는 분석 데이터베이스 작업입니다. PE/ELF/Mach-O 헤더를 다시 쓰거나, 원래 함수를 패치하거나, 제공된 기계어를 재배치하거나, 실행 가능한 수정 바이너리를 내보내지 않습니다. 생성하는 쪽은 PC 상대 참조를 포함해 요청한 가상 주소에 맞게 바이트를 인코딩해야 하며, `source_address`는 선언된 출처만 기록할 뿐 원래 함수와의 동등성을 증명하지 않습니다.

## 워크벤치

네이티브 바이너리를 열고 **편집 → 분석 섹션 추가…** 명령을 선택합니다. 원시 바이너리 파일, 사용하지 않는 16진수 가상 주소, 섹션 이름, 권한(`r`, `rw`, `rx`, `rwx`)을 지정하고, 필요하면 해당 바이트 전체를 덮는 함수를 하나 선언합니다. 성공하면 워크벤치가 그 위치로 이동하며, 일반 함수 목록, 디스어셈블리, CFG, F5 의사 코드 보기를 그대로 쓸 수 있습니다. 검증에 실패하면 대화 상자가 엔진 진단과 함께 열린 채로 남고, 오래된 엔진에서는 이 동작이 비활성화되며, 읽기 전용 프로젝트에서는 섹션을 추가하거나 제거할 수 없습니다.

**저장**은 바이트와 선언을 원본 입력의 SHA-256에 묶어 `<input>.neverd/analysis-sections.json`에 기록하고, **파일 → 데이터베이스로 묶기**는 이 사이드카를 `.nddb`에 포함합니다. 입력이나 프로젝트를 열면 저장된 섹션이 복원되며, 해시가 다르거나 섹션 형식이 잘못되면 현재 세션을 바꾸지 않고 열기가 실패합니다. 입력 바이트는 그대로 유지되고, **입력 파일 다시 불러오기**는 저장하지 않은 추가분을 버립니다.

## 공개 C ABI

선언은 `include/neverd/sdk/NeverDCAPISession.h`에 있으며 `NeverDCAPI.h`가 이를 포함합니다.

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

추가와 제거는 **성공하면 1, 실패하면 0**을 반환합니다. 실패하면 `neverd_last_error()`를 읽고, 반환된 문자열은 `neverd_free_string()`으로 해제합니다. 바이트 포인터는 호출 중에만 빌려 쓰며, 같은 세션에 대한 호출은 다른 이미지 편집과 마찬가지로 직렬화해야 합니다. 한 번의 추가로 섹션과 그 안의 임의 개수의 함수를 원자적으로 선언합니다. 이미 로드된 x64 세션의 예입니다.

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

실제 이미지에서 쓰이지 않는 주소를 고르고, 데이터 섹션에서는 `functions`를 생략합니다. 크기는 양의 바이트 수이고, 주소, 오프셋, 소스 주소는 **16진수 문자열**이라 64비트 값이 JSON을 거쳐도 보존됩니다. 함수 범위는 제공한 데이터 안에 들어와야 하며 다른 선언과 겹치면 안 됩니다.

쿼리는 `schema: "neverd.analysis-sections.v1"`과 `sections` 배열을 반환하며, 각 섹션에는 `size`가 추가되고, `include_data`가 0이 아니면 `data_hex`와 루트의 `sample_sha256`도 추가됩니다. 내보낸 설명을 추가에 넘기기 전에 `size`와 `data_hex`를 제거하고, 디코딩한 바이트는 따로 전달합니다. `neverd_analysis_sections_import_json()`은 전체 내보내기와 그 원본 SHA-256을 검증한 뒤 현재 섹션을 원자적으로 교체하며, 뒤쪽 섹션이 잘못되어도 실행 중인 이미지는 바뀌지 않습니다. C ABI는 사이드카를 읽거나 쓰지 않으므로, 영속화는 호출자나 워커 경계에서 명시적으로 처리합니다.

## 검증과 한도

검증은 매핑된 세그먼트·섹션과의 이름 및 범위 충돌, 주소 오버플로와 대상 폭, 권한 문자열, 심볼 충돌, 함수 범위, 디코딩 가능한 첫 명령어를 확인하며, AArch64 항목은 4바이트 정렬이 필요합니다. 지원하는 아키텍처는 **x86, x64, AArch64**이고 나머지는 명시적으로 실패합니다. 검증을 통과한 함수도 나중에 지원되지 않는 의미론을 만날 수 있으며, 일반 분석은 이를 기존 오류로 보고합니다.

세션마다 추가는 최대 128회, 구체화된 바이트는 64 MiB, 선언된 함수는 4096개까지 허용되며, 암묵적인 0 채우기도 원본 파일 오프셋도 없습니다. 제거는 이 API로 만든 섹션에만 가능합니다. 섹션 쿼리는 이 바이트에 대해 `file_sz: 0`과 별개로 `materialized_sz`를 보고하므로, 목록을 소비하는 쪽은 추가된 코드나 데이터를 초기화되지 않은 저장소와 구분할 수 있습니다. 편집에 성공하면 파이프라인, 함수 탐색, 문자열, 검색 캐시가 폐기되고, 검증에 실패해도 이미지는 바뀌지 않습니다. 섹션과 충돌하는 PDB, DWARF, MAP 파일은 거부되며 세션은 그대로 유지됩니다.

## 워커와 GUI 통합

워커는 세 가지 작업을 제공합니다.

| 작업 | 페이로드 | 결과 |
| --- | --- | --- |
| `analysis_sections` | `{}` | 버전이 있는 섹션 설명(바이트 제외) |
| `analysis_section_add` | 설명과 `path` 또는 `data_hex` 중 정확히 하나 | 갱신된 메타데이터 |
| `analysis_section_remove` | `{"name":".recovered"}` | 갱신된 메타데이터 |

`path`는 원시 바이트의 UTF-8 경로로, IPC를 거치지 않고 세션 한도까지 허용합니다. 인라인 16진수는 기존 8 MiB 프레임 한도를 그대로 따릅니다. 일괄 함수에는 C ABI와 같은 `functions` 배열을 사용합니다. 추가와 제거에는 쓰기 세션이 필요하고 리비전을 하나 발행하며, 거부되면 리비전은 그대로입니다. `metadata.analysis_sections_supported`는 엔진 지원 여부를 알려 주므로 오래된 엔진도 기존 탐색 작업을 계속 쓸 수 있습니다. GUI 쪽 호출자는 `Session::addAnalysisSection()`과 `Session::removeAnalysisSection()`을 사용합니다.

백그라운드 분석 스냅샷은 저장하지 않은 코드를 포함한 현재 추가분을 워커 프레임 하나에 16진수로 담아 읽기 전용 분석 워커로 넘깁니다. 프레임에 들어가지 않는 추가분은 바이트를 인코딩하기 전에 `budget_exceeded`로 백그라운드 분석을 실패시킵니다.

## CLI

독립 실행형 CLI는 워크벤치와 같은 라이브러리와 사이드카를 사용합니다.

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json`은 위에서 보인 `neverd.analysis-section.v1` 설명입니다. 편집 플래그가 없으면 명령은 추가분을 나열하고, 추가에는 설명과 원시 바이트 파일이 모두 필요하며, 추가와 제거는 함께 쓸 수 없습니다. 편집에 성공하면 입력의 사이드카를 원자적으로 게시하고, 실패하면 저장된 상태를 건드리지 않습니다.

CLI는 저장된 상태를 복원하기 **전에** 프로젝트 쓰기 잠금을 획득하므로, GUI나 워커가 그 리스를 갖고 있는 동안에는 편집을 거부합니다. 읽기 명령에는 리스가 필요 없습니다. 기존 `.nddb`는 그 자체로 저장된 스냅샷으로 남으며, 이 명령은 그것을 만들지도 편집하지도 않습니다.

## 검증 명령

`NeverDWorkerAnalysisSections`는 실제 공유 라이브러리를 직접 그리고 IPC를 통해 실행하고, `NeverDGuiAnalysisSections`는 실제 워커를 대상으로 운영용 섹션 추가 대화 상자를 조작하며, `NeverDAnalysisSectionsCLI`는 x64와 AArch64의 PE32, PE64, ELF 전반에서 실제 추가, 나열, 제거 하위 프로세스를 실행합니다.

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```

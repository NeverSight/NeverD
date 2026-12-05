**언어**: [English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](../es/model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← 문서 색인](README.md)

# 오프라인 모델 보안 검사

> 이 페이지는 [영문 가이드](../model-scan.md)의 요약본으로, 명령, 보고서 필드, 종료 코드, 주요 한도, 검증을 거친 GGUF 재구성을 담고 있습니다. 형식별 세부 사항과 실측 결과는 영문 가이드를 참고하세요.

`neverd scan --gguf`는 로컬 GGUF 파일이나 로컬 모델 패키지를 검사합니다. 일반 파일을 읽기 전용으로 열고, 증거를 `neverd.model-scan.v1` JSON으로 보고합니다. 일반 `neverd scan`은 네이티브 메모리 안전성 분석을 선택하므로, 모델 검사에는 이 스위치를 명시해야 합니다.

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

바이트에 GGUF 헤더가 있으면 파일 이름은 무엇이든 상관없습니다. 패키지 디렉터리를 지정하면 모델 구성 파일과 인식된 동봉 파일이 선택되고, 모델 하위 디렉터리만 들어 있는 디렉터리는 바로 아래의 각 패키지를 정렬 순서대로 선택합니다. 번호가 붙은 GGUF 분할 파일은 하나로 묶여 분할 선언과 대조됩니다. Safetensors 샤드를 지정하면 그 파일과 동봉 파일을 읽으므로, 샤드 매핑 전체를 검증하려면 인덱스나 디렉터리를 지정하세요. `-o`의 대상은 새 파일이어야 하며, 기본 출력은 표준 출력입니다.

워크벤치에서 **옵션 → 분석 → 모델 보안 검사** 메뉴를 열고 파일이나 폴더를 선택한 뒤 **검사** 버튼을 누릅니다. 증거 행을 선택하면 해당 JSON이 표시됩니다. 선택 사항인 기준선 필드, 페이징, 취소, 보고서 내보내기는 CLI와 같은 워커 작업과 C API를 사용합니다. 고급 JSON 필드에는 `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'`와 같은 옵션을 넣을 수 있으며, 명시한 CLI 스위치가 내장 옵션보다 우선합니다.

## 보고서 읽기

패키지 안의 상대 경로는 어느 호스트에서나 UTF-8과 `/` 구분자를 사용합니다. 외부 ONNX 파일이 뒷받침하는 텐서는 `members`의 해당 항목과 같은 경로를 씁니다.

| 필드 또는 보기 | 증거 |
| --- | --- |
| `artifacts` | 소스 식별 정보, 형식, 파일 크기, 형식별 디렉터리 정보. GGUF는 바이트 순서·버전·정렬을, Safetensors는 헤더 해시를 포함합니다. |
| `metadata`, `templates` | 파일 좌표와 값 다이제스트가 붙은 형식 지정 GGUF 메타데이터, 그리고 템플릿의 출처·변형·길이·디코딩한 텍스트의 해시. 템플릿 본문과 임의의 문자열 값은 가려집니다. |
| `tensors` | 패키지 안의 상대 산출물 경로, 정확한 텐서 이름, 선언된 차원, 요소 수, 저장소 유형, 절대 바이트 오프셋, 저장소 길이. 길이가 null이면 해당 범위는 검증되지 않았다는 뜻입니다. |
| `declared_architectures`, `named_layer_tensor_counts` | 생성기의 선언, 그리고 번호가 붙은 텐서 이름 구성 요소에서 추정한 그룹. |
| `graphs` | 명시적인 ONNX 그래프와 함수 범위, 연산자, 입력·출력 값 이름, 포트, 이니셜라이저 좌표. |
| `findings`, `coverage_gaps` | 규칙, 범주, 출처, 증거, 신뢰도, 검토 문맥. 공백의 원인에는 잘못된 구성 요소, 지원하지 않는 저장소, 경계를 벗어난 경로, 예산 소진이 있습니다. |
| `file_bytes`, `bytes_read`, `tensor_payload_bytes_read` | 열린 패키지 구성 파일의 크기 합계, 리더에 반환한 바이트 수, 가중치에서 읽은 바이트 수. |
| `comparison` | 명시적으로 선택한 로컬 기준선에 대한 개수와 텐서별 결과, 비교한 바이트와 건너뛴 바이트, 호환성 또는 예산상의 제약. |

종료 코드 **0**은 요청한 검사가 검토 대상 발견 항목 없이 끝났다는 뜻이고, **2**는 끝났지만 검토 대상 발견 항목이 있다는 뜻이며, **1**은 커버리지 부족, 취소, 호환되지 않거나 불완전한 기준선 비교, 입력 또는 명령 오류를 포함합니다. 상태, 발견 항목, 커버리지를 함께 확인하세요. 정적 보고서는 모델의 동작이나 학습으로 심어진 백도어를 예측하지 않습니다.

`--model-text`로 터미널용 목록을 볼 수 있습니다. `{"search":"attention"}`으로 텐서와 연산자를 검색하고, `graph_scope`로 그래프를 선택하며, `graph_offset`(그래프 목록)과 `offset`(일치하는 노드와 텐서)으로 페이지를 넘깁니다. 내보내기는 백엔드가 직렬화한 JSON을 쓰며 64비트 오프셋을 그대로 유지합니다.

## 검사 항목과 한도

- **GGUF**는 리틀 엔디언 v2와 리틀 또는 빅 엔디언 v3를 지원합니다. 리더는 형식 지정 메타데이터, 중첩 배열, 이름 유일성, 정렬, 텐서 차원, 저장소 길이, 겹치거나 잘린 범위를 검증하고, 패딩과 뒤쪽 데이터는 별도의 좌표로 보고합니다. 참조되지 않는 바이트의 기본 예산은 요청당 4 MiB이며 `--gap-bytes`로 조정합니다.
- **선택적 양자화 검사**는 `--scale-bytes`까지 검증된 범위에서 Q4_0과 Q8_0의 온전한 블록을 읽고, 스케일이 0인데도 양자화 코드가 달라지는 경우를 기록합니다. 기본 예산은 0입니다.
- **동봉된 템플릿**에는 `chat_template.jinja`, `chat_template.json`, `tokenizer_config.json`이 포함됩니다. 범위를 한정한 구문 검토이며, 스캐너는 렌더러나 모델 런타임을 호출하지 않습니다.
- **Safetensors**는 헤더 경계, 중복 키, 형태, dtype 크기, 연속된 커버리지, 샤드 매핑을 검증하고, 사용자 지정 로더나 원격 코드를 요구하는 구성을 보고합니다. 참조와 파일 이름은 데이터로 취급합니다.
- **ONNX**는 protobuf의 그래프, 노드, 포트, 이니셜라이저, 함수 필드를 읽고 길이로 구분된 가중치는 건너뜁니다. `--onnx-external-data`를 쓰면 리더가 각 로컬 파일, 오프셋, 길이, 패킹된 형태를 검증한 뒤에야 해당 범위를 사용할 수 있게 하며, 목록 작성만으로는 외부 가중치를 한 바이트도 읽지 않습니다.
- **기준선 비교**는 기본적으로 텐서 이름이 정확히 같은 것끼리 맞추고, 두 스냅샷에 묶인 분석가 지정 일대일 매핑도 받습니다. 부동소수점 텐서는 유한한 쌍의 개수와 유한 절대 차이의 최댓값을 보고하고, 양자화 텐서는 직렬화된 바이트로 비교합니다. 양쪽의 모든 바이트는 기본 64 MiB 가중치 예산에 한 번만 계산되며, 예산에 맞지 않는 텐서는 통째로 건너뜁니다.
- **리소스 계측**에는 요청당 64 MiB의 메타데이터 예산, 16 MiB의 JSON 헤더 한도, 1 MiB의 템플릿 한도, 깊이 64 한도, 4 MiB의 직렬화된 보고서 한도가 있습니다. 기본 페이지 크기는 32, 최대는 512이며, `--model-offset`과 `--model-limit`이 텐서, GGUF 메타데이터, ONNX 노드 보기를 페이징합니다.

이름이 바뀐 텐서를 검토하려면 다음 옵션에 현재의 `snapshot_id` 값 두 개를 넣으세요.

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

ZIP 체크포인트는 먼저 검증되고, 허용된 pickle 구성 요소만 크기, 작업량, 팽창 비율, CRC 검사 아래에서 디코딩됩니다. pickle 명령, 전역 참조, 외부 버퍼 참조에는 오퍼코드와 바이트 좌표가 붙습니다. 의존성 보기는 로더 참조, 원격 참조, 선언된 요구 사항을 기록하며, 검증 결과가 없는 서명은 `present-unverified`로 표시됩니다.

## 검증을 거친 GGUF 재구성

독립 GGUF 파일을 선택하고 **GGUF 재구성…** 버튼을 누르거나, `--gguf`와 함께 `--rebuild-gguf=NEWFILE`을 넘깁니다. 필수 JSON 필드 `template_policy`는 `keep`, `remove`, `replace` 중 하나입니다. 제거와 교체는 기본적으로 이미 내장된 `tokenizer.chat_template` 필드를 대상으로 하며, `template_key`로 이름이 있는 변형을 고를 수 있고, 교체에는 호출자가 준 UTF-8 `template_text`가 그대로 쓰입니다.

재구성은 이해할 수 있는 각 텐서를 스트리밍하여 검사된 정렬 범위에 쓰고, 검증된 미참조 저장소는 버리며, 패딩은 0으로 채웁니다. 이어서 두 번째 파싱이 메타데이터, 텐서 이름, 차원, 유형, 오프셋, 모든 페이로드 다이제스트를 검사합니다. 게시하려면 하드링크를 지원하는 파일 시스템의 새 경로가 필요하고, 입력과 출력은 각각 64 GiB가 한도입니다. 분할 입력, 지원하지 않는 저장소, 변경, 취소, 검증 실패, 과대한 감사 기록이 있으면 게시되지 않습니다.

C 진입점은 `neverd_model_scan_json_v1`과 `neverd_model_rebuild_gguf_json_v1`이며, 둘 다 호출자가 소유하는 UTF-8 보고서를 반환하고 `neverd_free_string`으로 해제합니다. 워커 작업은 `model_scan`과 `model_rebuild_gguf`입니다.

각 형식의 규격은 [GGUF 사양](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md), [GGML 저장소 정의](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py), [Safetensors 사양](https://github.com/safetensors/safetensors), [ONNX 와이어 스키마](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3)에서 관리됩니다.

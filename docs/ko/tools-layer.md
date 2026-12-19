**언어**: [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← 문서 색인](README.md)

# Tools 계층: 모델에 독립적인 플러그인 호출

> 이 문서는 [영문 가이드](../tools-layer.md)를 요약한 것입니다. 아키텍처, 등록과 호출 규칙, 작업 기록, 헤드리스 프로토콜, 검증 명령을 담고 있으며, 이어 호출·취소·종료의 자세한 동작은 영문 가이드에 남아 있습니다.

`neverd_tools`는 NPH 위에 놓인 C++20 라이브러리입니다. 도구를 검색하고, 소비자 단계를 고정하고, 정확한 동작 등록을 호출하고, 작업 기록을 보관하고, 명시적인 후속 호출을 라우팅합니다. Qt, Harness, 모델 클라이언트, 분석 엔진에는 의존하지 않으며, `neverd-plugin-host tools`와 `neverd-harness`가 레지스트리를 사용합니다.

[Harness 도구 센터와 MCP 게이트웨이](harness-tools.md) — 로컬 MCP 서버와 프로세스 플러그인을 한곳에서 관리하고 Harness와 외부 클라이언트에 별도로 권한 부여

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## 구현된 기능

| 기능 | 현재 구현 |
| --- | --- |
| 도구 등록 | NPH 소유자 리소스와 정확한 동작 토큰, 활성화 시 모든 등록을 한꺼번에 공개 |
| 검색 | 스키마, 해석된 기본값, 필요한 서비스, 효과, 헤드리스 사용 가능 여부, 사용할 수 없는 이유 |
| 실행 | 동기 또는 비동기 동작, 진행 상황, 검사, 협조적 취소, 검증된 데이터와 산출물 |
| 고정된 소비자 단계 | 정확한 도구와 동작 세대, 기본값, 구성, 프로젝트 컨텍스트 |
| 이어 호출 | 명시적인 선행 동작과 보관된 성공한 부모 작업 |
| 중복 제거 | 소비자 세션, 단계, 호출 ID마다 살아 있는 작업은 하나 |
| 외부 제공자 | 일반 매니페스트 동작을 참조하는 선택적 `tools.json` 카탈로그 |
| 프로젝트 어댑터 | CLI는 워커를 통해 읽고, 명시적으로 켠 이름 변경 명령은 리비전 저널을 사용 |

GUI 작업 창은 아직 Tools 카탈로그를 검색하지 못하며, C++ 헤더는 호스트 라이브러리 인터페이스일 뿐 고정된 네이티브 플러그인 ABI가 아닙니다.

## 등록과 실행

[plugin/Actions.h](../../include/neverd/plugin/Actions.h), [plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h), [tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h), [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h)가 각각 동작 선언, 제공자 어댑터, 도구 레지스트리, 원자적 카탈로그 설치를 담당합니다.

`Actions::add(owner, definition, handler, error)`로 핸들러를, `ToolRegistry::add({toolId, actionToken, continuationOf}, error)`로 도구를 등록합니다. 구성 요소가 활성화되기 전에는 소비자가 정의를 검색하거나 호출할 수 없으며, `failActivation`은 해당 구성 요소 자신의 등록만 철회합니다.

`resolve(session, step, user, profile, error)`는 변경할 수 없는 도구 집합 하나를 캡처합니다. NPH 리졸버는 기본값 → 사용자 환경 설정 → 프로젝트 매개변수 → 명시적 호출 매개변수 순으로 적용하고 모든 계층을 검사합니다. 프로세스 입력은 기존 v1의 불리언, 정수, 문자열, 선택 필드이며, 지원하지 않는 출력 스키마 키워드는 등록을 실패시킵니다.

`call(set, exactToolToken, callId, parameters, parentOperation, error)`는 NPH 호출 전에 현재 정책, 필요한 서비스, 소유자, 캡처한 컨텍스트를 검사합니다. 정책은 소비자가 제공하는 함수로, 해석 시점과 수락 시점에 각각 검사하며, 호스트는 플러그인 텍스트로부터 모델의 승인을 추정하지 않습니다. 토큰에는 호스트 ID가 들어 있어, 같은 이름으로 교체해도 이전 집합의 대상을 바꿀 수 없습니다. 모든 변경과 콜백은 NPH 제어 시퀀스에서 실행되며, 다른 스레드는 그 디스패처를 통해 완료를 게시합니다.

## 작업과 취소

- 키 `(consumer session, step ID, call ID)`는 제공자 코드가 실행되기 전에 기록됩니다. 같은 데이터로 반복하면 기존 작업이 반환되고, 데이터가 다르면 `call_conflict`가 반환되며, 새 키는 새 작업을 시작합니다.
- 작업 ID에는 새 런타임 식별자가 들어 있고 모든 헤드리스 요청이 이를 반복해야 하며, 기록이 없으면 `outcome_unknown`을 반환합니다. 결과가 불확실한 쓰기는 자동으로 재시도하지 않습니다.
- 이어 호출에는 같은 소비자 세션에서 성공한 부모 작업이 필요하고 원래 컨텍스트가 여전히 일치해야 하므로, r0의 보고서는 r1에서 편집된 뒤에도 오래된 상태로 남습니다.
- 취소는 요청입니다. 제공자가 종료되고 수락된 명령 응답이 도착할 때까지 `cancelling`은 종료 상태가 되지 않습니다. 취소된 프로세스에도 성공한 이름 변경 영수증이 있을 수 있으며, 아무것도 롤백하지 않습니다.
- 프로세스 작업마다 고유한 명령 커서가 있고, 리비전 충돌과 영속 커밋은 계속 워커가 최종 권한을 가집니다.
- `ProcessActions::shutdown(done)`은 비동기이므로, 완료될 때까지 NPH 호스트, 디스패처, 서비스 어댑터를 살려 두어야 합니다.

## 외부 플러그인과 헤드리스 예제

독립 실행형 [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) 패키지는 진입점 명령어 창을 검사하고, 검토를 마친 이름을 워커의 영속 이름 변경 명령으로 적용한 뒤, 영속화된 이름을 새 보고서로 검증합니다.

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

예제 호출자는 프로젝트 쓰기를 활성화하므로 버려도 되는 입력 사본을 사용하세요. 프로젝트 이름과 기록은 바뀌지만 원래의 기계어 바이트는 그대로입니다. 다른 호출자를 내장하려면 다음과 같이 합니다.

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

표준 출력의 첫 줄은 `runtime`과 `context`를 담은 `event:ready`입니다. 표준 입력으로 JSON Lines를 보내며, 각 줄에는 `id`, 해당 `runtime`, `op`를 넣습니다.

| `op` | 그 밖의 요청 필드 | 결과 |
| --- | --- | --- |
| `resolve` | `session`, `step`, 선택적인 `user`와 `profile` | `set`, `tools[]`, `context` |
| `plugins` | 없음 | 설치된 선언, 원하는 상태, 진단 정보 |
| `call` | `set`, `registration`, `call_id`, 선택적인 `parameters`와 `parent_operation` | `value`에 담긴 작업 스냅샷 |
| `inspect` | `operation` | 보관된 스냅샷 또는 알 수 없음 |
| `cancel` | `operation` | 취소 요청됨 |
| `release` | `set` | 집합 무효화, 작업은 보관 |

알림은 `event:operation`과 `value`를 사용하고, 응답은 요청의 `id`를 보존합니다. Ctrl+C나 표준 입력 EOF는 새 입력을 멈추고, 수락된 명령을 모두 처리하는 동안 제공자를 취소합니다. 출력 디렉터리는 새 디렉터리여야 하며, 작업 디렉터리에는 검증된 산출물과 원자적으로 기록되는 `receipt.json`이 들어 있습니다. 제공자는 계속 프레임이 있는 프로토콜 v1을 사용하며, 결과 `data`나 선언된 `command` 메시지는 프로세스 동작 어댑터만 받아들이고 응답에는 `command_reply`를 사용합니다.

## 검증

[NPH 독립 실행형 구성](plugin-host.md)을 사용합니다.

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker`는 실제 엔진, 복사한 외부 플러그인, 실제 이름 변경 영수증, 다시 열어 읽어 보는 과정을 사용하며, 실제 워커가 있으면 CTest가 이를 등록합니다. 검증된 환경은 Windows이고, Linux와 macOS 경로는 아직 플랫폼 검증이 필요합니다.

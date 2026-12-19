**언어**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← 문서 색인](README.md)

# NPH: NeverD 프로세스 플러그인 호스트

> 이 문서는 [영문 가이드](../plugin-host.md)를 요약한 것입니다. 경계, 빌드와 테스트 명령, 프로세스 기능 확장, 명령줄, 현재의 제한 사항을 담고 있으며, 소유자와 리스 규칙, 서비스와 이벤트의 전체 의미론, 내부 테스트 목록은 영문 가이드에 있습니다.

NPH는 외부 프로세스 플러그인을 위한, Qt에 의존하지 않는 소유자 및 작업 런타임입니다. `include/neverd/plugin`의 C++ 인터페이스는 호스트 내부 인터페이스이며 안정적인 바이너리 플러그인 ABI가 아닙니다. 기존의 네이티브 플러그인과 내장 Python 엔진 플러그인은 지금까지의 로더를 그대로 씁니다.

## 경계

| 대상 | 책임 | 의존성 |
| --- | --- | --- |
| `neverd_plugin_host` | 소유자 트리, 단계적 활성화, 정확한 등록 식별, 호출 리스, 작업, 프로세스 파이프, 자식 프로세스 종료 | C++20, Threads, OS 프로세스 API |
| `neverd_plugin_protocol` | 매니페스트와 매개변수 검증, 동작 디스패치, 프레이밍, 산출물, 영수증 | NPH, nlohmann JSON, OS 암호화(Linux에서는 OpenSSL Crypto) |

두 라이브러리 모두 분석 엔진, Qt, LLVM을 로드하지 않습니다. 바이너리 의미론과 프로젝트 변경은 계속 SDK와 워커가 맡습니다. 프로토콜 검증은 텍스트, 표, 그래프 보기와 산출물 및 분석 섹션 후보를 받아들이지만, 후보를 입력 이미지에 설치하지는 않습니다.

작업은 수락 시점에 프로젝트 컨텍스트, 매개변수, 구성을 캡처합니다. 공유 리졸버는 플러그인 기본값, 사용자 환경 설정, 프로젝트 프로필, 호출 시의 명시적 재정의를 이 순서로 적용한 뒤 유효한 구성 전체를 검증합니다. 프로세스 제공자는 길이를 앞에 붙인 UTF-8 JSON 프레임을 한도 안에서 주고받으며, 산출물 기술자는 상대 경로와 SHA-256 다이제스트를 작업의 출력 디렉터리에 묶습니다.

## 빌드와 검증

작은 독립 빌드로는 엔진을 로드하지 않고 소유자와 작업을 테스트할 수 있습니다.

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

독립 CLI 빌드는 Qt를 찾지 않고 분석 엔진도 빌드하지 않습니다.

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## 서비스와 이벤트

`Services`와 `Events`는 Qt에 의존하지 않는 호스트 레지스트리이며, `HostServices`는 GUI, CLI, Tools 호출자를 위해 프로젝트 컨텍스트와 기존 쿼리 작업을 연결합니다. 서비스는 고정 ID, 양의 정수인 정확한 메이저 버전, 일관성 정책(`none`, `project`, `revision`)을 가집니다. 여러 버전이 공존할 수 있고, 확인 과정이 다른 메이저 버전으로 대체되는 일은 없습니다. 기본 제공 쿼리 매핑은 `analysis.<query-name>@1`(예: `analysis.functions`, `analysis.disasm`)이고, `project.context@1`은 입력이 로드되지 않았어도 쓸 수 있는, 현재 상태에 대한 명시적 읽기입니다.

이벤트는 ID와 정확한 메이저 버전을 가집니다. 기본 제공 이벤트 소스는 모두 버전 1이며 `project.context_changed`, `project.revision_changed`, `selection.changed`, `task.changed`, `plugin.installation_changed`입니다. 알림에는 영속성, 재전송, 전달 확인에 대한 약속이 없습니다.

### 프로세스 기능 확장

기존 v1 매니페스트는 선택적인 `services`와 `events` 선언을 받아들입니다.

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

이 선언은 완전한 매니페스트에 대한 확장이며, 항목에는 `id`와 `version`만 있어야 합니다. 선언이 허용하는 것은 호출과 구독이지 OS 샌드박스 권한이 아닙니다. 제공자는 작업 또는 요청 ID, 작업 이름, 객체 페이로드를 담은 `type:host` 프레임을 보내고, 응답은 `type:host_reply`를 사용합니다. 작업 하나가 가질 수 있는 활성 이벤트 구독은 최대 32개입니다.

| 작업 | 페이로드 | 성공 응답의 페이로드 |
| --- | --- | --- |
| `services.list` | `{}` | `services` 기술자와, 선언했지만 찾지 못한 `missing` 버전 |
| `services.call` | `registration` 문자열, `payload` 값 | 서비스 결과 페이로드 |
| `events.list` | `{}` | `events` 기술자와, 선언했지만 찾지 못한 `missing` 버전 |
| `events.subscribe` | `registration` 문자열 | `subscription` 문자열 |
| `events.unsubscribe` | `subscription` 문자열 | 구독 ID와 `active:false`. 멱등 |

Python의 `Task`는 `services()`, `service(id, version=1, **payload)`, `events()`, `subscribe(id, version=1)`, `next_event()`, `unsubscribe(id)`를 제공합니다. 독립 [Host Observer 예제](../../pluginsdk/common/examples/host-observer/README.md)는 탐색, 컨텍스트 읽기, 이벤트 전달, 내보낸 보고서를 보여 줍니다.

## 명령줄

Workbench Explorer 예제를 준비한 다음, 그 동작을 나열하고 실행합니다.

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

표준 출력에는 JSON 레코드 하나가 나오고, 진행률, 진단, 영수증 경로는 stderr로 나갑니다. 종료 코드는 성공이 0, 제공자 작업의 실패 또는 시간 초과가 1, 구성이나 시작 오류가 2, 취소가 130입니다. `--output`에는 새 디렉터리를 지정해야 하며, 생략하면 CLI가 `neverd-plugin-results` 아래에 만듭니다. 워커와 입력이 없을 때 실행할 수 있는 것은 필요한 컨텍스트가 `none`인 동작뿐입니다. 같은 매니페스트를 GUI에서도 쓸 수 있으며, 명령 스키마, 매개변수, 완료 규칙은 동일합니다.

설치 카탈로그는 헤드리스로 관리할 수 있습니다.

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

카탈로그를 읽어도 제공자는 시작되지 않습니다. 활성화에 실패하면 진단과 함께 사용자가 요청한 의도가 저장되고, 제거해도 제공자 파일은 남습니다. `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>`는 JSON Lines 형식의 resolve, call, inspect, cancel, release 작업을 받습니다([Tools](tools-layer.md) 참고). 프로젝트에 쓰려면 `--allow-project-writes`와 선언된 명령이 필요합니다.

## 현재의 제한 사항

이 시리즈에서 구현한 것은 외부 프로세스 플러그인 호스팅과 모델에 의존하지 않는 Tools 라이브러리입니다. 네이티브 패키지 협상, LowIR, MedIR, HighIR 패스 등록, 영속적인 프로젝트 제공자는 별도의 작업으로 남아 있습니다. 워크벤치가 관리하는 것은 프로세스 매니페스트이며([GUI 프로세스 플러그인](gui-plugins.md) 참고) Tools 카탈로그는 아직 찾지 못합니다.

NeverD Harness와 `neverd-harness gateway --stdio`는 같은 Tools 라이브러리를 사용합니다. `neverd-harness-gui`의 [도구 센터](harness-tools.md)에서 프로세스 플러그인이나 stdio MCP 서버를 추가한 다음 Harness와 외부 클라이언트에 별도로 액세스를 허용하세요. 둘 다 프로젝트를 자동으로 검색하거나 워크벤치 작업 창에서 플러그인을 가져오지 않습니다.

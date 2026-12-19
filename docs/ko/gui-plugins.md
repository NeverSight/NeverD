**언어**: [English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← 문서 색인](README.md)

# GUI 프로세스 플러그인

> 이 문서는 [영문 가이드](../gui-plugins.md)를 요약한 것입니다. 플러그인 관리자, 매니페스트, 프로세스 프로토콜, 작업 수명 주기, 결과 보기, 제한 사항을 담고 있으며, 네이티브 GUI 모듈, 컨텍스트 메뉴 설정, 생성된 코드 가져오기, 예제 안내는 영문 가이드에 있습니다.

GUI 프로세스 플러그인은 코드를 NeverD에 링크하지 않고도 워크벤치에 외부 명령을 추가합니다. 제공자는 아래 프로토콜을 구현하기만 하면 어떤 언어로도 작성할 수 있습니다. 워크벤치는 [NPH](plugin-host.md)를 통해 제공자를 실행하며, `neverd-plugin-host` CLI도 같은 호스트를 씁니다. 엔진의 C++ 객체나 Qt 위젯은 제공자 경계를 넘지 않습니다. 이는 [네이티브/Python 엔진 플러그인](plugins.md)과는 별개입니다.

## 플러그인 관리자와 작업

**플러그인 → 플러그인 관리자…** 메뉴를 선택한 다음 **플러그인 가져오기…** 항목으로 매니페스트를 지정합니다. 관리자에는 설치된 플러그인이 버전, 저장된 활성화 설정, 활성화 상태와 함께 나열됩니다. 행을 선택하면 고정 ID, 매니페스트 경로, 진단 정보를 볼 수 있습니다. **비활성화**는 실행 중이거나 대기 중인 작업을 취소하되 설치는 유지하고, **활성화**는 새 컴포넌트 세대를 연결하며, **활성화 다시 시도**는 고친 매니페스트를 다시 읽고, **제거**는 설치 기록을 지웁니다. 목록을 읽는 것만으로는 제공자 프로세스가 시작되지 않습니다. 등록 정보는 실행 사이에 유지되며, `--process-plugin`(또는 `--plugin`)으로 시작할 때 매니페스트를 불러올 수 있습니다.

**플러그인 작업 및 결과** 항목은 작업 창을 다시 엽니다. 이 창은 처음에는 숨겨져 있고, 플러그인 명령을 실행하면 열립니다. 작업 기록은 플러그인 이름과 고정 플러그인 ID별로 묶이며, **로그 표시** 항목은 선택한 작업의 보존된 로그를 보여 줍니다.

네이티브 GUI 플러그인은 대신 자체 Qt Widgets를 워크벤치 안에 마운트할 수 있습니다. 그 `plugin.json`을 가져와 선택한 뒤 **활성화**를 누르세요. 활성화하면 모듈이 로드되므로 신뢰하는 모듈만 활성화하세요. [GUI SDK 헤더](../../pluginsdk/gui/GuiPluginUi.h)가 `neverd.gui-ui.v1` 계약을 선언합니다. 모듈은 워크벤치와 같은 Qt, C++ 툴체인, 아키텍처, 빌드 구성으로 빌드해야 합니다.

## 매니페스트 v1

루트 스키마는 `neverd.gui-plugin.v1`입니다.

| 필드 | 규약 |
| --- | --- |
| `id`, `name`, `version` | 고유한 소문자 ID, 표시 이름, 제공자 버전 문자열 |
| `program` | 절대 경로의 실행 파일, 매니페스트 기준 상대 파일, 또는 가져올 때 PATH에서 확인되는 실행 파일 이름 |
| `arguments` | 명시적인 문자열 배열이며 셸 명령이 아닙니다. 작업 디렉터리는 매니페스트가 있는 디렉터리입니다 |
| `queries` | `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` 중에서 선언한 부분 집합 |
| `icon` | 선택 사항인 플러그인 그룹 아이콘: `builtin:extensions` 또는 매니페스트 기준 상대 로컬 파일 |
| `actions` | `id,title,context`를 갖는 항목 1–32개와, 선택적인 `context_menu,icon,parameters,timeout_ms` |

동작의 `context`는 `none`, `project`, `address`, `function` 중 하나입니다. 동작은 “플러그인” 메뉴와 명령 팔레트에 나타나며, `context_menu:true`를 지정하면 디스어셈블리와 코드의 컨텍스트 메뉴에도 추가됩니다. 동작 ID는 `plugin.<plugin-id>:<action-id>`가 됩니다. 매개변수 필드는 `id,title,type,default`를 가지며, 유형은 `string`(최대 4096자), `boolean`, 범위가 있는 `integer`, `choice`(서로 다른 문자열 최대 32개)입니다.

제한: 매니페스트 64 KiB, 설치된 플러그인 16개, 인자 또는 동작 정의 각 32개, 매개변수 필드 16개, 끝나지 않은 작업 8개, 메모리 내 기록 64행.

## 캡처한 컨텍스트와 쿼리

`start.context`는 프로젝트 식별자를 담고, 사용할 수 있으면 현재 주소, 함수, 선택한 텍스트도 담습니다. 제공자는 고유한 요청 ID를 붙여 선언된 읽기 전용 쿼리를 보내고, 호스트는 캡처한 정확한 리비전으로 워커에 전달합니다([워커 프로토콜](../../tools/neverd-worker/PROTOCOL.md)). 선언되지 않은 작업은 실패하고, 주석, 이름 바꾸기, 패치, 열기 명령은 없으며, 처리 중인 쿼리는 최대 16개까지 둘 수 있습니다. 세션이나 프로젝트가 바뀌면 끝나지 않은 작업은 오래된 것으로 처리되고 해당 제공자는 중지됩니다.

## 프로세스 프로토콜 v1

메시지는 4바이트 부호 없는 빅 엔디언 길이 뒤에 UTF-8 JSON이 오는 형식이며, 프레임당 최대 1 MiB입니다. 표준 출력에는 프로토콜 메시지만 싣고, 진단에는 `log`나 stderr를 사용합니다. 모든 메시지에는 `protocol:1`이 들어갑니다.

1. 제공자는 5초 안에 `{type:"hello",protocol:1}`을 보내며, `start`를 받기 전에는 어떤 작업도 시작하지 않습니다.
2. 호스트는 `task_id,action,context,parameters,output_dir`을 담은 `start`를 보냅니다.
3. 제공자는 `progress`, `log`, `query`를 보낼 수 있으며, 모두 `task_id`를 가집니다.
4. 제공자는 `result` 또는 `error`를 정확히 하나만 보내고 종료합니다. 결과는 정상 종료, 완전한 프레이밍, 현재 세션의 소유권, 산출물 검사를 모두 통과한 뒤에만 게시됩니다.

| 메시지 | `protocol,type,task_id` 외의 필드 |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`. 개수는 음이 아닌 정수이고 `done≤total`입니다. 전체를 모르면 생략할 수 있습니다 |
| `log` | `text`, 최대 8192자 |
| `query` | `id,operation,payload` |
| 호스트의 `query_reply` | `id,reply`. reply는 워커의 응답 봉투입니다 |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

작업 하나는 최대 10000개의 메시지, 16 MiB의 프로토콜 출력, 로그와 stderr를 합쳐 64 KiB까지 가질 수 있습니다. 동작의 기본 제한 시간은 60000 ms이며, 매니페스트에서 100–3600000 ms를 고를 수 있습니다.

## 작업과 결과

작업은 순차적으로 실행됩니다: `queued → starting → running → succeeded/failed`. 이 밖에 종료 상태로 `cancelled`, `timed_out`, `stale`이 있습니다. 버전 1의 취소는 제공자를 종료시키며, Windows에서는 작업 개체(Job Object)를, Unix에서는 별도의 프로세스 그룹을 통해 수행하고, 협력적 취소 메시지는 없습니다. 결과 도크를 닫아도 작업은 취소되지 않습니다.

결과에는 최대 16개의 보기를 담을 수 있습니다: `text`(최대 262144자의 일반 텍스트), `table`(최대 16열과 512행이며 Enter나 더블 클릭으로 선택적 주소를 따라감), `graph`(최대 128개 노드와 512개 간선). `artifacts`는 최대 16개의 `{title,path,sha256}` 레코드이며 경로는 작업 디렉터리 기준 상대 경로입니다. 파일은 각각 최대 64 MiB이고, 게시와 내보내기 전에 바이트를 검사하며, 내보내기는 새 파일로 복사한 뒤 다이제스트를 검증합니다. 제공자는 `image_addition`을 하나 제안할 수 있고, 사용자는 **이미지로 코드 가져오기**로 가져옵니다. 이 요소는 [분석 섹션 API](analysis-sections.md)를 통해 적용됩니다.

## 개발과 검증

제공자 도우미와 실행 가능한 소스: [GUI SDK](../../pluginsdk/gui/README.md)와 [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md).

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

오프스크린 테스트로는 실제 데스크톱에서의 키보드, 화면 낭독기, 플랫폼 패키징 동작을 확인할 수 없으며, 이런 항목은 별도로 검증해야 합니다.

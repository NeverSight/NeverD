**언어**: [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← 문서 색인](README.md)

# Electron 매니페스트와 소스 증거

> 이 문서는 [영문 가이드](../web-electron-profile.md)를 요약한 것입니다. 경로 표현식 규칙과 전체 예산 표는 영문 가이드에 있습니다.

여기서 다루는 것은 명시적으로 고른 캡처 산출물과 파싱된 소스 단위를 대상으로 하는 인프로세스 C++ 증거 소비자입니다. [ASAR 리더](web-asar-profile.md)를 보완하며, Electron 배포본을 인증하거나, 런타임 버전을 추정하거나, 애플리케이션 코드를 실행하거나, 애플리케이션 전체 그래프를 확정하지 않습니다.

## 매니페스트 진입점 후보

`electron-40-package-entry-candidates-v1`은 원본 파일이나 사용 가능한 ASAR 멤버에서 한도가 있는 JSON을 읽습니다. `main`이 없거나 null, false, 0, 빈 문자열이면 문서화된 `index.js` 폴백이 선택되고, 비어 있지 않은 문자열은 선언으로 취급하며, 그 밖의 값 타입은 지원되지 않는 상태로 남습니다. `.mjs`, `.cjs`, `type` 필드는 소스 유형 후보를 줄 뿐 검증된 런타임 모드가 아닙니다.

매니페스트의 해시는 캡처한 출현 위치와 일치해야 합니다. 진입 경로는 같은 캡처 네임스페이스에서 매니페스트 디렉터리 아래에 있는, 사용 가능하고 정확히 일치하는 멤버와만 비교합니다. ASAR 멤버에는 추출 결과의 가상 네임스페이스가 쓰이며 연결된 풀린 파일도 포함됩니다. 확장자, index, 패키지 조회나 호스트 폴백, 원격 가져오기는 하지 않으며, 상위 경로 요소가 있는 경로와 절대 경로, 장치 경로, 안전하지 않은 경로가 다른 읽기를 허용하는 일은 없습니다. 이름, 버전, 제품 이름 필드는 존재 여부만 기록합니다. 선언된 Electron 의존성은 메타데이터일 뿐 특정 런타임이 설치되었다는 증거가 아니며, 선택 결과는 `framework_evidence: caller_selected_profile`을 보고합니다.

## 소스에서 보이는 경계

`electron-static-boundaries-v1`은 공유되는 구문, 바인딩, 모듈, 유한 원시 값의 각 소유자 위에서 동작하고, `javascript-module-origin-candidates-v2`는 ESM import와 리터럴 require 후보에서 쓰이지 않은 초기화 식, 구조 분해, 정적 멤버 접근을 거치는 구문상의 출처를 제공합니다. 별칭이 있다고 해서 초기화, 도달 가능성, 객체 내용, getter 동작, 런타임 함수 값이 확정되지는 않습니다. 가려진 require, 재할당된 바인딩, 직접 eval 가능성, 별칭 순환, 계산된 멤버, 프로시저 간 전파는 출처를 만들어 내지 못하며, 소스상의 이름만으로는 Electron API라고 판단할 수 없습니다.

이 소비자는 `electron`, `electron/main`, `electron/renderer`를 명시한 모듈 구문(이름을 바꾼 import와 require 구조 분해 포함)과 일치시키며, 네 가지 고정 범주를 다룹니다.

- `BrowserWindow` 생성, 유일하게 선언된 preload 옵션, 생성된 창의 `loadFile` / `loadURL` 호출.
- 생성된 창의 `webContents.send` / `postMessage` 후보.
- `ipcMain`의 handle/listen/제거와 `ipcRenderer`의 invoke/send/listen/제거 후보.
- `contextBridge.exposeInMainWorld`와 `exposeInIsolatedWorld` 후보.

각 경계에는 원본 노드와 범위, 모듈 요청 인덱스, 분석 ID, 생성·값·API 노드가 남아 있어 모듈 페이지, 탐색, 소스 저장 앵커, 검토된 소스 보기와 연결할 수 있습니다. 채널, URL, 경로, 노출된 API 키는 일반 출력에 포함되지 않고 동적 값은 동적이라고 명시됩니다. 모든 요약은 `analysis_status: partial`과 `runtime_targets_verified: false`를 보고합니다. 경계 수가 0이라도 이 프로필에서 일치하는 것이 없다는 뜻일 뿐 IPC가 없다는 뜻이 아니며, 권한, 보안 기본값, 악용 가능성, 런타임 메시지 흐름에 대한 판단은 내리지 않습니다.

## 인터페이스와 예산

C API에는 `neverd_web_electron_manifest_analyze_json`, `neverd_web_electron_source_analyze_json`, `neverd_web_electron_source_records_json`이 추가되었고, 워커 작업은 `neverd_`와 `_json`을 뺀 같은 이름을 씁니다. 알 수 없는 필드는 거부되고, 결과에는 정확한 웹 리비전과 공유 `metadata-only-v1` 정책이 쓰입니다. JavaScript 파서가 없어도 매니페스트 분석은 쓸 수 있으며, 소스 작업은 `capability_unavailable`을 반환합니다.

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

인덱스는 설명용입니다. 실제 캡처 산출물, 멤버, Bun 모듈 위치를 고르세요. `-`는 ASAR의 풀린 리소스를 연결하지 않는다는 뜻입니다. 임시 JavaScript 파일 생성, 외부 실행 파일 실행, 대상 실행은 일어나지 않습니다. 예산(예: 매니페스트 1 MiB, 분석 단계 2000000, 경계 레코드 10000, 페이지당 1~512개)은 분석 한 번에 적용되는 한도이며, 프로세스 전체의 메모리나 시간을 보장하지 않습니다.

## 명시적 소스 선택과 채널 상관 분석

`electron-scoped-channel-candidates-v1`은 분석을 마친 매니페스트와 명시적으로 고른 1~16쌍의 소스/증거를 받습니다. 각 소스는 같은 출현 위치 네임스페이스에서 매니페스트 디렉터리 아래에 있는, 캡처된 정확한 멤버여야 합니다. 풀린 파일과 그 ASAR 출현 위치는 바이트가 같아도 서로 다른 식별로 남으며, 분석기가 소스를 탐색하거나 가져오는 일은 없습니다. 비공개 상수 채널은 UTF-16 정확 일치로 비교하고, 그 식별은 선택된 범위 전체와 첫 출현 순서에서 정해집니다.

결과는 IPC 후보를 묶고 호환되는 쌍(renderer invoke와 main handle, renderer send와 main listen, webContents send와 renderer listen)의 수를 세지만 모든 쌍을 만들지는 않습니다. 동적이거나 없거나 문자열이 아닌 인자는 미해결 엔드포인트로 남고, ContextBridge 키는 IPC 채널 이름이 아닙니다. 옵션은 `{"schema_version":1,"source_ids":[...]}`에 매니페스트 산출물 ID를 더한 것이며, `neverd_web_electron_ipc_analyze_json`, `neverd_web_electron_ipc_records_json` 또는 워커의 `web_electron_ipc_analyze` / `web_electron_ipc_records`에 전달합니다.

모든 결과는 여전히 부분적입니다. `scope_evidence`는 `caller_selected_manifest_and_sources`이고 `selection_complete`는 false이며 `runtime_routing_verified` / `process_roles_verified`도 false입니다. 문자열이 같다고 해서 그 호출이 실행되는지, API가 변조되지 않았는지, 양 끝이 호환되는 프로세스에 있는지, 활성 핸들러에 메시지가 도달하는지가 증명되지는 않습니다.

## 캡처한 preload와 렌더러 진입점 후보

`electron-captured-entry-candidates-v1`은 같은 허용 소유자를 재사용합니다. 캐시된 매니페스트와 소스 증거는 필요하지만 IPC 분석은 필요 없으며, 캡처 네임스페이스에서 사용 가능하고 정확히 일치하는 멤버와만 비교합니다. 기본 이름 검색, 확장자 폴백, 파일 시스템 조회, HTML 자동 분석, 가져오기 폐쇄는 하지 않습니다.

`javascript-captured-portable-path-candidates-v1`은 비공개 경로 표현식을 담당합니다. 시작점은 쓰이지 않은 CommonJS의 `__dirname`/`__filename`, `app.getAppPath()`, `import.meta.url`입니다. 단순한 별칭, 문자열 연결, 템플릿, 네이티브 `path`/`node:path`의 join, resolve, normalize, dirname 호출, `url`/`node:url`의 fileURLToPath와 URL 생성자는 가상의 캡처 루트 네임스페이스에서 유한한 규칙을 따릅니다. 외부 절대 리터럴, 알 수 없는 작업 디렉터리, 루트 이탈, 안전하지 않은 경로 요소, 동적 조회, 직접 eval, 프로시저 간 결과는 거부되며, 쿼리, 프래그먼트, 절대 URL 참조는 이 프로필의 범위 밖입니다.

엔트리는 경계, 경로 시작점, 작업으로 연결되고 고정된 거부 사유나 정확한 멤버 상태를 가지지만, 경로와 URL이 출력에 나타나는 일은 없습니다. 작업은 `neverd_web_electron_entries_analyze_json`, `neverd_web_electron_entry_records_json`, `web_electron_entries_analyze`, `web_electron_entry_records`입니다. 요약은 여전히 부분적이며 `runtime_entries_verified`, `runtime_path_bases_verified`, `selection_complete`는 false이고 `html_analysis: not_analyzed`입니다.

## 경계와 관련 어댑터

별도의 [HTML 프로필](web-html-profile.md)이 명시적으로 고른 HTML과 스크립트 후보를 검사하며, 진입점 연결은 완전한 HTML이나 가져오기 폐쇄를 만들지 않습니다. 런타임 채널 라우팅, 일반적인 래퍼와 데이터 흐름, 배포본 인증, 런타임 버전 검증은 검증 범위 밖으로 남아 있습니다. NW.js/VSIX, Tauri/Wails, CEF/WebView에는 각각 독자적인 [데스크톱 어댑터 프로필](../web-desktop-adapter-matrix.md)이 있습니다. 실행을 통한 검증은 [기록부](../web-analysis-implementation.md)에, 이슈 전체의 인수는 [인수 감사](../web-epic-acceptance.md)에 기록됩니다.

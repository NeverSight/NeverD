**언어**: [English](../web-html-profile.md) | [简体中文](../zh-CN/web-html-profile.md) | [繁體中文](../zh-TW/web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](web-html-profile.md) | [Français](../fr/web-html-profile.md) | [Deutsch](../de/web-html-profile.md) | [Español](../es/web-html-profile.md) | [Italiano](../it/web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← 문서 색인](README.md)

# 캡처한 HTML의 스크립트 후보

> 이 문서는 [영문 가이드](../web-html-profile.md)를 요약한 것입니다. 전체 예산 표와 테스트 목록은 영문 가이드에 있습니다.

`html-utf8-script-candidates-v1`은 명시적으로 고른 캡처 HTML을 대상으로 하는 한도가 있는 C++ 소스 스캐너입니다. 스크립트와 base 선언을 목록으로 만들고, 로컬 참조를 캡처한 출현 위치와 비교하며, 자격이 있는 인라인 바이트 조각을 기존 JavaScript 소스 API에 제공합니다. DOM 구성, URL 가져오기, 브라우저나 도구 실행, 대상 코드 실행은 하지 않으며, 목록과 연결이 성공했을 때의 요약은 항상 `partial`입니다.

## 소스와 컨텍스트 규약

UTF-8 프로필은 호출자가 고릅니다. 바이트가 유효하다는 것만으로는 브라우저가 어떤 인코딩을 고를지 정해지지 않기 때문입니다. NUL, 잘못된 UTF-8, 충돌하는 charset 선언, 구식 `http-equiv=content-type` 선언이 있으면 문서를 거부하며, 인코딩 스니핑, 변환, 입력 전처리를 했다고 주장하지 않습니다. 인라인 본문은 원본 바이트 그대로이며 CRLF와 엔터티 표기도 포함하고, 중복된 속성은 첫 값을 유지하고 플래그를 설정합니다. 속성 디코더는 고정된 WHATWG 명명 문자 참조 2231개를 모두 사용하며, [픽스처와 기록기](../../unittests/web/fixtures/html/README.md)에 스냅샷 해시와 [라이선스](../../LICENSES/whatwg/LICENSE)가 기록되어 있습니다.

스크립트 스캔은 데이터, 이스케이프, 이중 이스케이프 상태를 구분하며, HTML의 닫는 스크립트 태그는 JavaScript의 따옴표와 상관없이 본문을 끝냅니다. 주석, raw-text와 RCDATA 컨테이너, 스크립팅이 켜져 있다는 후보 가정 아래의 `noscript`, `plaintext`는 중첩된 스크립트를 만들어 내지 않습니다. 템플릿과 외래 콘텐츠 레코드는 인라인 소스 복원이나 진입점 연결에 쓸 수 없고, 지원되지 않는 토큰 구조가 있으면 목록이 비워집니다. 클래식 MIME 타입, 모듈, 임포트 맵, 추측 규칙, 데이터 블록은 서로 다릅니다. MIME 매개변수는 JavaScript MIME 본질과 일치하지 않고, 공백은 클래식 MIME 검사에서만 제거되며(`type=" module "`은 데이터 블록), `type`이 `language`보다 우선합니다.

## 캡처한 로컬 참조 후보

각 스크립트는 소스 스캔에서 바로 앞에 있던 자격 있는 첫 `base href`를 유지하며, 캡처한 문서 위치를 기준으로 해석합니다. 이는 소스 순서에 따른 후보일 뿐 브라우저가 최종적으로 고정하는 기준이나 준비 순서가 아닙니다. DOM 편집, CSP, 무결성 검증, 실행 시점은 평가하지 않습니다.

로컬 URL 부분 집합은 상대 구성 요소, 점 세그먼트, UTF-8 퍼센트 디코딩, 디렉터리 기준을 지원하며 쿼리와 프래그먼트 값은 비공개로 유지됩니다. 인코딩된 구분자, 잘못된 인코딩, 절대·장치·네트워크 URL, 백슬래시, 안전하지 않은 이름, 제어 문자, 빈 경로 요소, 캡처 루트 위로의 탐색은 거부되고, 지원되지 않는 기준이 로컬 디렉터리로 폴백하는 일은 없습니다. 같은 네임스페이스에서 사용 가능하고 정확히 일치하는 멤버만 대상이 될 수 있습니다. ASAR 멤버에는 추출 네임스페이스가 쓰이며 명시적으로 연결된 풀린 파일도 포함되고, 바이트가 같아도 ASAR 출현 위치를 대체하지 못합니다. 호스트, 확장자, index, 패키지, 기본 이름으로 조회하지 않습니다. 단독 HTML 파일이나 Bun 에셋에는 캡처된 디렉터리 기준이 없지만, 자격이 있는 인라인 바이트는 그대로 쓸 수 있습니다.

인라인 식별자는 문서 출현 위치와 프로필, 태그 위치, 본문 해시, 소스 유형에 묶이며, 소스 앵커는 본문 오프셋을 저장 오프셋에 더합니다. 인라인 식별자는 네이티브 인계도 재귀적인 HTML 검사도 허가하지 않습니다.

## 인라인 모듈 파일 후보

`html-inline-module-file-candidates-v2`는 로컬 URL과 정확한 멤버 규칙을 재사용합니다. 자격 있는 인라인 소스의 리터럴 정적 import, 재내보내기, 동적 import는 그 문서 위치와 바로 앞의 기준을 사용하며, 소스는 스크립트 레코드가 선언한 유형으로 파싱된 것이어야 합니다. 자격 있는 임포트 맵이 없으면 베어 이름, 절대 URL, 리터럴이 아닌 import, 지원되지 않는 로컬 URL은 대상을 얻지 못하고, 기준이 없거나 원격이어도 캡처 루트로 폴백할 수 없습니다.

컨텍스트는 HTML 문서, 스크립트 출현 위치, 소스, 네임스페이스에 묶이므로, 문서나 기준이 다르면 바이트가 같은 인라인 소스도 서로 다른 ID를 유지하고 다른 파일을 선택할 수 있습니다. HTML을 통해 외부 스크립트를 선택해도 그 파일 자체의 모듈 분석에 문서 컨텍스트가 붙지 않으며 `admitted-relative-file-v1`이 유지됩니다. 이것은 파일 비교이며 `link_status: partial`과 `runtime_base_verified: false`를 동반합니다. 임포트 맵이 없으면 `module_url_identity`는 `not_modeled`로 남고, 한 파일을 가리키는 두 URL 표기가 같은 런타임 모듈 식별이라는 증거는 되지 않습니다. [HTML 모듈 리졸버](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier)는 스크립트 기준과 임포트 맵 상태를 사용하지만 이 프로필은 그것을 재구성하지 않습니다.

## 캡처한 임포트 맵 후보

`import-map-url-evidence-v1`은 캡처한 JSON을 C++로 파싱하고, 내장되어 해시가 고정된 [Ada 4.0.0 소스](../../LICENSES/ada/README.md)로 URL을 정규화합니다. 업스트림 생성기, CLI, 브라우저, JavaScript 런타임은 실행되지 않으며 파서는 JS 구문 백엔드와 독립적입니다.

소유자는 최상위 `imports`, `scopes`, `integrity` 객체의 형태를 검증합니다. 정확한 정의가 일치하는 접두사보다 먼저 적용되고, 가장 구체적인 스코프가 덜 구체적인 스코프와 최상위 imports보다 먼저 적용됩니다. 잘못된 주소는 차단 항목이 되고, 차단 일치나 접두사 역추적이 있으면 해석이 끝나며 폴백은 없습니다. 무결성 선언은 가져오기나 다이제스트를 검증하지 않고 목록으로만 만들어지며, 디코딩 후 중복된 JSON 키, 단독 서로게이트, URL 정규화 뒤 충돌하는 키가 있으면 사라진 순서를 추측하지 않고 그 맵을 거부합니다.

HTML에서는 일반 컨텍스트의 모든 맵이 일반 클래식 스크립트나 모듈 스크립트보다 앞에 있어야 하고, 맵은 소스 순서대로 합성되며 첫 정의가 우선합니다. 뒤에 있거나 사이에 끼어든 선언은 `html_import_map_timing_unverified`가 되고, 잘못된 맵, 외부 맵, 닫히지 않은 맵이 조용히 사라지는 일은 없습니다. 이것은 소스 순서에 따른 후보일 뿐이며 DOM 구성, CSP, modulepreload, 이벤트 핸들러, 동적 삽입은 재구성하지 않습니다.

맵의 키와 주소는 맵 선언 바로 앞의 기준을 사용하고, 요청은 자신의 스크립트 기준을 사용합니다. 절대, 네트워크, 루트 상대 키나 스코프는 실제 오리진을 알 수 없을 때 상대 요청을 가릴 수 있으므로 `html_import_map_origin_unverified`로 연결이 거부되며, 그런 종류의 매핑된 주소가 캡처한 파일이 되는 일도 없습니다. 별도로 이식 가능한 캡처 파일 투영을 통과한 URL만 `module_url_candidate_id`를 받으며, 이는 서로 다른 비공개 URL마다 요청 순서대로 부여되어 해당 소스 컨텍스트에 묶이고, 그런 컨텍스트는 `module_url_identity: capture_context_url_candidate`를 보고합니다. 이 ID는 브라우저의 모듈 식별이 아니며 문자열도 공개되지 않습니다. 외부 소스의 문서 컨텍스트, 브라우저의 병합 이력, 전체 임포트 폐쇄는 후속 작업으로 남아 있습니다.

## 인터페이스

`neverd_web_html_analyze_json(session, revision, artifact_id)`와 `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)`는 기존의 길이를 갖는 C ABI와 소유 문자열 규약을 사용합니다. 레코드 종류는 `scripts`, `bases`, `import_maps`입니다. 페이지에는 식별자, 범위, 고정 범주, 존재 플래그, 후보 산출물 ID가 들어 있고, 원시 속성, 경로, URL, 본문 텍스트, 키, 스코프, 주소, 무결성 값은 `metadata-only-v1`에서는 나타나지 않습니다.

워커 작업은 `web_html_analyze`와 `web_html_records`이며 알 수 없는 필드는 거부됩니다. 목록 작성은 JS 파서 없이도 동작하고, 인라인 ID를 파싱하면 `capability_unavailable`을 반환합니다. 인라인 ID를 파싱한 뒤에는 `source_modules_analyze`와 `source_module_records`가 HTML 프로필을 자동으로 선택하고, 그 `link_context`에는 ID와 고정 상태만 담기며 경로나 임포트 맵 텍스트는 들어 있지 않습니다.

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

인덱스는 설명용입니다. 캡처한 산출물이나 멤버의 순번을 고른 다음, 0부터 시작하는 스크립트 레코드 순번을 고르세요. `-source` 형식은 같은 세션에서 자격 있는 인라인 후보나 정확한 외부 후보 하나를 파싱하고, `-`는 풀린 리소스를 연결하지 않는다는 뜻이며, `-modules` 형식은 모듈 요약에 더해 요청, import, export, 속성 페이지도 출력합니다. 완료된 부분 비교는 종료 상태 0을, 사용할 수 없거나 소진된 분석은 1을 반환합니다.

## 예산과 검증

주요 한도는 HTML 4 MiB, 리비전당 캐시 문서 4개, 스크립트와 base를 합친 레코드 10000개, 인라인 본문당 1 MiB, 레코드 페이지 1~512입니다. 스캔 실패는 모든 선언을 버리고, 연결 예산 실패는 모든 링크를 버리지만 따로 한도가 정해진 소스 목록은 유지합니다. 인라인 모듈 연결, 모듈 비교, 임포트 맵 정규화는 각각 별도로 계산되는 예산을 가집니다. 목록을 쓸 수 없거나 예산이 일찍 소진되어도 임포트 맵이 없다고 주장하지 않습니다. 이 한도는 협조적인 논리 한도이지 프로세스 전체의 CPU나 RSS 보장이 아니며, 임포트를 교체하면 HTML 레코드와 파생된 인라인 ID가 폐기됩니다.

C++ 테스트는 고정된 JSON과 대조해 명명 문자 참조 전체 표를 검사하고, 토크나이저 상태, 잘못된 입력, 실제 예산 소진, 로컬 URL, 기준 선택, 임포트 맵 해석도 검사합니다. SDK, CLI, 워커 케이스는 불변 캡처, 비공개 출력 카나리 값, 패킹된 ASAR 오프셋과 풀린 ASAR 오프셋, 출현 위치 격리, 캐시 실패를 다룹니다. 빌드 프로필별 결과는 [구현 기록부](../web-analysis-implementation.md)에 있습니다.

이것으로 Electron 진입점과 임포트의 완전한 폐쇄, DOM 동등성, 런타임 도달 가능성이 확립되는 것은 아니며, #716이 완료된 것도 아닙니다.

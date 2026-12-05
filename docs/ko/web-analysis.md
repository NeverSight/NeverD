**언어**: [English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← 문서 색인](README.md)

# 오프라인 Web 분석

> 이 문서는 [영문 가이드](../web-analysis.md)를 요약한 것입니다. 전체 명령 목록, 호출 순서, 프로필별 규칙, 한도 표는 영문 가이드에 있습니다.

`neverd web` 명령과 독립된 C API는 허용된 파일을 실행하지 않고 검사합니다. 변경할 수 없는 산출물 목록 작성, JavaScript 구문과 렉시컬 바인딩 조회, 범위가 제한된 원시 값, 보수적인 부수 효과 메타데이터, 재작성 영수증, 모듈 증거, 번들 분할, 검토된 소스 뷰, 소스 맵 디코딩을 제공합니다. [Bun](web-bun-profile.md), [ASAR](web-asar-profile.md), [HTML](web-html-profile.md) 프로필은 소스, 에셋, 맵, 캐시를 같은 분석 API에 전달합니다. JavaScript, 패키지, 데스크톱, 프로토콜에 걸친 더 넓은 작업은 진행 중입니다. [구현 원장](../web-analysis-implementation.md)과 [지원 매트릭스](../web-support-matrix.md)를 참고하세요.

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

영문 가이드에는 패키지, 아카이브, 데스크톱, Bun, ASAR, HTML, 네이티브용을 포함한 모든 명령 형태가 나와 있습니다. 성공한 명령은 줄 단위로 구분된 JSON을 출력하고, 구문이 거부된 소스에 대한 명령은 진단 요약을 출력한 뒤 0이 아닌 종료 상태를 반환합니다. 일반 출력에는 ID, 해시, 크기, 구문 종류, 위치가 들어 있으며, 경로, 식별자 이름, 리터럴 값, 맵 URL, 내장된 소스 텍스트는 `metadata-only-v1`에서 생략됩니다. 명시적인 `view` 명령은 이름, 값, 주석 대신 레이블을 넣은 구조적 표시용 투영을 출력하며, 실행 가능한 변환된 JavaScript는 절대 출력하지 않습니다. 별도의 `bun-export` 명령은 원시 소스와 이름을 새 로컬 디렉터리에 명시적으로 공개합니다([로컬 Bun 내보내기](web-bun-profile.md) 참고).

`rewrite`와 `bun-rewrite`는 명시적으로 고른 원시 값 재작성 또는 렉시컬 이름 변경 패스 하나를 분석하고 메타데이터만 출력합니다. `rewrite-export`와 `bun-rewrite-export`에는 그 정확한 미리 보기 영수증과 새 로컬 디렉터리가 필요하며, 원시 후보는 워커나 MCP로 노출되지 않습니다. 국소적인 치환 검사로는 프로그램 전체나 소스 리플렉션의 동등성이 입증되지 않습니다. [원시 값 재작성 프로필](web-source-rewrite-profile.md), [렉시컬 이름 변경 프로필](../web-scope-rename-profile.md), [불리언 분기 프로필](../web-boolean-branches-profile.md)을 참고하세요.

모든 분석 및 어댑터 코드는 C++이며, JavaScript 구문 분석에는 고정된 버전의 Hermes 파서/AST 부분 집합이 내장되어 있습니다. JavaScript VM, 대상 평가, 패키지 설치, 플러그인 로드, 하위 프로세스 분석기, 네트워크나 파일의 자동 해석은 없습니다. 입력 바이트는 데이터이며 `eval`, `require`, 임포트, 소스 맵 참조, 실행 가능한 설정 파일도 포함됩니다.

그 밖의 프로필에는 각각 고유한 한도가 있으며 [스트림](../web-stream-profile.md), [인터페이스](../web-interface-profile.md), [패키지](../web-package-profile.md), [권고](../web-package-advisory-profile.md), [평가와 검토](../web-package-assessment-profile.md), [증명 메타데이터](../web-package-attestation-profile.md), [아카이브와 무결성](../web-package-archive-profile.md), [ZIP32](../web-zip-profile.md), [데스크톱 매니페스트](../web-desktop-manifest-profile.md), [설치 추적](../web-package-install-profile.md), [동작 비교](../web-package-behavior-diff-profile.md), [클라이언트 구문 기능](../web-client-feature-profile.md), [설정 파일](../web-configuration-file-profile.md), [Web MCP 어댑터](../web-mcp-profile.md)를 다룹니다. 어느 것도 패키지를 설치하거나 애플리케이션, 확장, 런타임, 네이티브 도우미를 실행하지 않으며, 무해성, 게시자, 안전성에 대한 판정도 내리지 않습니다.

## SDK 수명 주기

[`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h)를 명시적으로 포함하세요. 불투명한 `neverd_web_session_t`는 네이티브 바이너리 세션과 독립적이며, 반환된 문자열은 `neverd_free_string()`으로 해제합니다. 이 영역의 Python 바인딩은 제공한다고 주장하지 않습니다. C++ 워커는 같은 작업을 `web_` 접두사로 노출하고 Web 상태와 네이티브 프로젝트 상태를 분리해 보관합니다([워커 프로토콜](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations) 참고).

1. 세션을 만들고 `neverd_web_capabilities_json()`을 확인합니다.
2. 명시적으로 고른 파일이나 디렉터리를 미리 봅니다. 비어 있지 않은 옵션에는 `schema_version: 1`이 필요합니다.
3. 미리 보기 토큰을 커밋합니다. 리더는 입력을 다시 캡처하고 게시 전에 스냅샷 ID를 비교합니다.
4. 정확한 십진 문자열 리비전으로 산출물 페이지를 조회하고, 산출물 ID와 명시적인 소스 유형을 `source_analyze`에, 맵 산출물 ID를 `source_map_analyze`에 전달합니다.
5. 분석된 소스에 대해 `source_bindings_analyze`, `source_semantics_analyze`, `source_modules_analyze`, `source_bundles_analyze` 중 하나를 실행하고 그 레코드를 한 페이지당 1–512개로 조회합니다.
6. 소스를 볼 때는 정책을 미리 보고 범위 메타데이터를 확인한 다음 토큰을 커밋하고 제한된 텍스트 청크를 읽습니다.
7. 소유한 응답을 모두 해제하고, 진행 중인 호출이 끝난 뒤 세션을 파기합니다.

세션 호출은 동기적이며 직렬화되고, 능동적인 취소 작업은 없습니다. 파서의 할당 훅은 아레나를 제한하고 협력적 기한을 확인하지만, 프로세스 전체의 RSS 한도는 없습니다. 모든 캐시는 게시된 리비전 범위로 한정되며 가져오기에 성공하면 비워집니다.

## 검토된 소스 뷰

`javascript-source-view-v1`은 기본적으로 고정된 구문과 ASCII 공백만 남기고 식별자, 리터럴, 주석, 해시뱅을 대체합니다. `binding_N` 레이블은 표시용 별칭이며 의미를 보존하는 이름 변경이 아닙니다. 구조, 개수, 위치, 해시는 그대로 보이므로 익명성을 보장하지 않습니다. `source_view_preview`, `source_view_records`, `source_view_commit`, `source_view_chunk` 작업은 워커 작업이기도 하며, 미리 보기는 메타데이터와 토큰만 반환하고, 커밋 시도는 매번 대기 중인 후보를 소모하며, 올바른 토큰만 이를 게시합니다.

원본 영역을 로컬에서 공개하려면 `locally_reviewed: true`와 `reviewed_ranges`(완전한 렉시컬 또는 레이아웃 영역으로 이루어진, 겹치지 않는 범위 최대 64개)가 들어 있는 schema-1 정책을 전달합니다. 미리 보기는 아무것도 공개하지 않으며 이후 커밋이 필요합니다. SDK는 로컬 검토를 **호출자 주장**으로 취급하며, 사람의 승인이나 그 텍스트를 모델 또는 네트워크 서비스로 보낼 권한의 증명으로 보지 않습니다. 반환된 텍스트에는 `untrusted_target_source`가 표시되며 비활성 데이터로 남아야 하고, CLI는 기본 구조적 정책만 사용합니다.

## 소스 탐색과 저장 앵커

`source_navigation_analyze`는 한정된 `javascript-source-navigation-v1` 인덱스를 만들고, `source_navigation_records`는 `functions`, `calls`, `references`, `features`, `desktop_bridges`, `config_merges`, `config_files`를 페이지 단위로 반환합니다. 각 행은 AST ID와 원본 UTF-8 바이트 범위를 유지합니다. 포함 관계가 나타내는 것은 소스 구문이지 런타임 활성화가 아니며, 레코드에는 `runtime_target: not_proven`과 `runtime_call_graph: not_analyzed`가 명시됩니다.

`source_anchor`가 반환하는 것은 메타데이터뿐이며, 0부터 시작하는 행과 UTF-16 열, 원본 저장 위치, 커밋된 뷰로의 선택적 투영이 들어 있습니다. 끝점은 UTF-8 스칼라와 CRLF 경계에 있어야 하며, 소스 맵 연관이나 생성기의 진위는 추론하지 않습니다.

| 저장 매핑 | 의미 |
|---|---|
| `byte_identity` | 허용된 원본 소스, 사용 가능한 ASAR 멤버, UTF-8로 검증된 Bun 클라이언트 멤버의 정확한 바이트 |
| `unicode_boundary_conversion` | Bun 소스 추출과 같은 Latin-1/UTF-16LE 디코더로 얻은 정확한 원본 범위 |
| `containing_compressed_frame` | 완전한 Bun 소스 맵 Zstd 프레임. 문자 단위 압축 오프셋은 없음 |
| `encoded_member_not_located` | 디코딩된 JSON `sourcesContent` 멤버. 원시 인코딩 오프셋은 null |

명령 `bun-navigate`, `bun-view`, `bun-anchor`는 0부터 시작하는 모듈 인덱스와 소스 유형을 명시해 같은 프로세스 내 파이프라인에서 동작하며 임시 파일이나 외부 추출기가 필요 없습니다.

## Electron 증거

Electron 매니페스트와 소스 조회(`electron-manifest`, `electron-source`, `asar-electron`, `bun-electron`)는 서로 독립적이며 메타데이터만 다루는 소비자입니다. 소스의 이름은 API를 인증하지 않으며, 런타임 라우팅, 프로세스 역할, 애플리케이션 전체의 범위는 입증되지 않은 채로 남습니다. 명령, 한도, 거부 사례는 [Electron 프로필](web-electron-profile.md)을 참고하세요.

## 명시적 네이티브 인계

`native_open`은 원본 파일의 출현 위치, 추출된 Bun 에셋 영역, 사용 가능한 ASAR 멤버 중 하나를 선택합니다. Bun 런타임은 원본 컨테이너 전체로 선택해야 하는데, 네이티브 접두부, JSC 캐시, 인코딩된 소스, 맵 영역은 독립된 네이티브 이미지가 아니기 때문입니다. 선택된 바이트는 불변 spool에서 한정된 네이티브 입력 버퍼(최대 256 MiB)로 복사되고, 완전한 SHA-256이 캡처된 출현 위치와 대조됩니다. 호스트 경로는 다시 열지 않습니다. 유니버설 Mach-O는 슬라이스를 명시적으로 선택할 수 있을 때까지 거부됩니다.

C ABI는 새로 소유되는 `neverd_session_t`를 반환하며 `neverd_session_destroy`로 파기합니다. `native_metadata`는 이름이나 원시 문자열 없이 출처와 개수를 보고하고, `native_analyze`는 기존 정적 네이티브 파이프라인을 명시적으로 실행하며 그 `pipeline_status`는 애플리케이션 전체의 범위와 별개입니다. 스냅샷 기반 네이티브 세션에는 파일 경로가 없으므로 경로에 의존하는 주석 영속화와 바이너리 패치는 명시적으로 실패합니다. `native`, `bun-native`, `asar-native` 명령은 로드하고 보고만 하며, `-analyze`가 붙은 변형이 정적 분석을 요청합니다. 네이티브 SDK 조회는 원본 심볼과 문자열을 노출할 수 있으므로 호출자는 자체 공개 정책을 적용해야 합니다.

## 원본 바이트 저장소

POSIX 가져오기는 스냅샷마다 비공개 임시 spool 하나로 스트리밍되며, `0600` 모드로 배타적으로 생성되고 대상 바이트를 복사하기 전에 링크가 해제됩니다. 임시 경로나 디스크립터는 노출되지 않고, 원본 바이트 슬라이스는 저장소를 계속 살려 두므로 이후의 편집, 교체, 삭제로 증거가 바뀌지 않습니다. 기본 한도이자 최대 한도는 스냅샷당 512 MiB, 원본 멤버당 256 MiB이며, 세션이 보유하는 원본 바이트는 최대 1 GiB입니다. 스냅샷은 임시적이며 내보내기도 영구적인 증거 보관소도 아닙니다. Windows는 로컬 고정 NTFS용 `windows-ntfs-handle-v1` 리더를 구현하며 [Windows 제품 레인](../web-windows-product.md)에서 추적합니다.

## 렉시컬 바인딩과 부수 효과

바인딩 프로필은 스크립트, 모듈, CommonJS, 함수, 블록, 루프, catch, switch, 클래스 스코프를 거쳐 선언 ID를 해석합니다. `lexical_binding`은 식별자 출현 위치를 선언 계열에 연결할 뿐 런타임 값, 초기화, 도달 가능성은 증명하지 않으며, `external`은 이름이 제공된 소스에 없다는 뜻일 뿐입니다. `with` 조회와 직접 eval 선언의 가능성은 동적 분류로 처리됩니다. 알 수 없는 노드 의미나 예산 초과가 있으면 부분 그래프는 게시되지 않으며, 바인딩 상태 `ok`는 소스를 다시 쓸 권한을 뜻하지 않습니다.

`javascript-primitive-values-v1`은 리터럴과 원시 연산 가운데 화이트리스트로 한정된 범위를 평가합니다. 식별자, 속성, 호출, 객체는 평가되지 않고 얻은 값은 비공개로 남습니다. `would_throw`가 나타내는 것은 그 노드의 평가이지 실행이 거기에 도달한다는 증명이 아닙니다. `javascript-conservative-effects-v1`은 즉시 평가에서 일어날 수 있는 부수 효과를 지연되는 함수 본문과 구분해 보고하고, 호출 그래프가 아니며, 항상 `authorizes_source_rewrites: false`를 명시합니다. 이 분석들에서 CLI는 결과가 완료되었거나 부분적이면 0을, 분석을 사용할 수 없거나 지원되지 않거나 소진되면 1을 반환합니다.

## 모듈, 번들, 소스 맵

`javascript-module-evidence-v1`은 정적 ESM 임포트, 익스포트, 재익스포트, 동적 import 식, 구문상의 `require(...)` / `require.resolve(...)` 후보를 원본 바이트 범위와 함께 기록하며, 어떤 요청도 실행이나 도달 가능성을 입증하지 않습니다. `admitted-relative-file-v1`은 리터럴 정적 ESM의 `./` 또는 `../` 지정자만 디렉터리 스냅샷에 캡처된 대소문자를 구분하는 정확한 이름과 비교합니다. 일치 결과는 `exact_admitted_file_candidate`이며 `runtime_target_verified: false`가 붙고, 로더 구성이나 링크 성공은 입증하지 않습니다. HTML 인라인 소스에서는 `html-inline-module-file-candidates-v2`가 문서와 base 컨텍스트를 적용합니다([HTML 규약](web-html-profile.md) 참고).

`webpack5-basic-loader-v1`은 테이블, 캐시, 로더 접두부가 있는 익명의 동기 최상위 IIFE를 인식하며 구문 트리로 대조합니다. 가로채기, `.call` 디스패치, 분할 청크, 일반적인 미니파이어의 재작성은 이 프로필의 범위 밖입니다. 팩토리 레코드는 변경되지 않은 파싱 단위의 분할이며 원본 바이트 범위와 SHA-256 다이제스트를 가지고, 파일 이름이나 실행 가능한 모듈을 지어내지 않습니다. 어떤 번들 결과도 소스 재작성을 승인하거나 생성기를 인증하지 않습니다.

소스 맵 디코더는 [ECMA-426](https://tc39.es/ecma426/)의 허용된 부분 집합을 따릅니다. 버전 3 기본 맵과 한정된 인라인 인덱스 섹션입니다. 외부 섹션 URL은 거부되며, `sourceRoot`, `file`, `sources`, 이름은 어떤 I/O도 허용하지 않습니다. 맵을 디코딩해서 입증되는 것은 허용된 형식뿐이며, `source_map_lookup`은 명시적인 생성된 소스 ID와 바이트 위치를 받고 그 연관은 `provenance_verified: false`인 `caller_assertion`으로 남습니다.

## 빌드와 검증

`NEVERD_ENABLE_WEB_ANALYSIS`는 백엔드를 제어하고 하위 옵션 `NEVERD_ENABLE_WEB_JAVASCRIPT`는 내장 파서를 제어합니다. 비활성화되면 C API는 사용할 수 없는 스텁을 유지합니다. 추가로 `NEVERD_ENABLE_WEB_ASAR`에는 준비된 ICU4C 77.1 설치와 Unicode 16.0 데이터가 필요하며 외부 도구로의 대체 경로는 없습니다.

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

SDK 테스트는 사용할 수 없는 `PATH`로 C++ CLI를 실행하고, 절대 실행되어서는 안 되는 대상 코드를 돌리며, 민감한 카나리 값이 일반 출력에 들어가지 않는지 확인합니다. 모든 호스트, 컨테이너, 구문 기능, 리소스 한도를 검증하는 것은 아닙니다. 한도는 [지원 매트릭스](../web-support-matrix.md)를 참고하세요.

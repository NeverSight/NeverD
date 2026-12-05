**언어**: [English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← 문서 색인](README.md)

# 되돌릴 수 있는 JavaScript 원시 값 재작성

> 이 문서는 [영문 가이드](../web-source-rewrite-profile.md)를 요약한 것입니다. 기록기의 실패 처리 방식과 세부 검증 내용은 영문 가이드에 있습니다.

`javascript-primitive-rewrite-v1`은 명시적으로 고른 패스 하나를 캡처한 불변 소스에 적용합니다. 허용 여부는 모두 C++ 소스 프런트엔드, 바인딩 분석, 원시 값 평가기, 부수 효과 분석이 결정하며, 입력을 실행하지 않고 외부 JavaScript 런타임이나 도구도 쓰지 않습니다.

이 프로필이 검증하는 것은 국소적인 원시 값 치환입니다. 프로그램 전체의 동등성을 증명하지 않고, `Function.prototype.toString()` 등 소스 관찰을 보존하지 않으며, 원래 이름을 복원하거나 변환된 파일의 실행 가능성을 인증하지도 않습니다. 캡처한 원본은 바뀌지 않으며, 구조적 소스 보기와 가독성을 높이는 복원은 별도 작업입니다.

## 패스와 전제 조건

| 선택한 패스 | 허용되는 결과 | 후보 구문 |
| --- | --- | --- |
| `string_recovery` | 정확한 원시 문자열 | 단항, 이항 또는 태그 없는 템플릿 식 |
| `constant_folding` | 그 밖에 지원하는 원시 값 | 단항, 이항 또는 태그 없는 템플릿 식 |

원본은 명시적으로 고른 `script`, `module`, `commonjs` 목표 중 하나로 파싱되어야 하며 완전하고 한도가 있는 어휘 목록을 유지해야 합니다. 직접 `eval`일 가능성이나 `with` 객체 환경이 있으면 패스 전체가 거부됩니다. 알 수 없는 값, 객체 강제 변환, 호출, getter, 예외 가능성, 부수 효과, 포함된 선언은 치환의 근거가 되지 못합니다. 태그 있는 템플릿은 제외되고, 후보 범위 안의 주석은 해당 치환을 거부시키며, 그 밖의 바이트는 그대로 유지됩니다.

가장 바깥쪽의 적격한 식이 먼저 선택되고 그 하위 식은 `covered`로 기록됩니다. 거부된 식 안에 독립적으로 적격한 하위 식이 있을 수도 있고, 다른 패스의 값 종류는 `not_selected`입니다. 치환 결과는 괄호로 감싼 닫힌 식이며 UTF-16 코드 단위는 정확하게 이스케이프됩니다. 음의 0은 구별되고, NaN과 무한대는 전역 조회 없이 산술식으로 표현됩니다.

후보 전체는 다시 파싱됩니다. 선택된 하위 트리 바깥에서는 노드 종류, strict 플래그, 속성, 자식 필드가 원본과 일치해야 하고, 각 치환은 SameValue 기준으로 같은 원시 값으로 평가되어야 합니다. 이를 통해 자동 세미콜론 삽입으로 인한 변화도 잡아냅니다. `foo()\n1+2;`는 두 텍스트가 모두 파싱된다는 이유만으로 `foo()\n(3);`이 될 수 없습니다. 하나라도 어긋나면 결과 전체가 거부되며, 후보를 유지하기 전에 정확한 역적용으로 원본의 SHA-256이 재현되어야 합니다.

한도는 원본, 후보, 역변환 각각 1 MiB, 후보 레코드 4096개, 계획·적용·검증 합계 8000000단계, 세션당 캐시 결과 2개입니다. 예산을 넘으면 후보 바이트도 불완전한 패치 목록도 공개되지 않습니다.

## 메타데이터와 로컬 내보내기

`source_rewrite_analyze`는 소스 ID와 명시적인 패스를 받습니다. `source_rewrite_records`는 수락, 거부, 커버됨, 미선택 레코드를 페이지당 최대 512개 반환하며 식별 정보, 고정된 사유, 범위, 소스 전체 해시, 검증 한정 조건을 담습니다. 치환 바이트와 패치별 해시는 비공개이고, 검증 기록은 로컬 평가의 증거일 뿐 생성 주체를 인증하는 서명이 아닙니다.

`source_rewrite_export`는 별도의 로컬 C API 작업입니다. 분석에서 얻은 정확한 `export_receipt`가 필요하며, 이 기록은 소스 ID, 파싱 목표, 패스, 각 식별 정보, 소스 전체 해시, 세션 리비전에 묶여 있습니다. 이 작업은 MCP와 공유 워커 전송에는 제공되지 않습니다. 기록기는 새 비공개 디렉터리에 고정된 파일 세 개를 만듭니다.

- `original.js`: 되돌리기가 재구성하고 해시로 검증한 정확한 원본 바이트.
- `candidate.js`: 검증을 마친 파생 후보.
- `receipt.json`: 메타데이터, 검증 한정 조건, 역변환에 필요한 바이트 범위.

쓰기는 배타적이고 링크를 따라가지 않으며 크기에 한도가 있고, 해시로 다시 읽어 확인합니다. 실패한 트랜잭션은 자신이 만든 파일만 삭제합니다. Windows 기록기는 Windows Server 2025 x64에서 검증되었습니다. [Windows 제품 규약](../web-windows-product.md)을 참고하세요.

CLI는 먼저 분석 메타데이터와 그 검증 기록을 출력합니다.

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

Bun 경로는 NeverD의 추출기와 변경할 수 없는 디코딩된 모듈 바이트를 사용합니다. 기존 source map 지시문은 바이트 단위로 보존되는 증거로 남으며, 후보를 위한 맵은 생성되지 않습니다.

## 관련 프로필

[어휘적 이름 바꾸기 프로필](../web-scope-rename-profile.md)은 이 두 패스와 그 검증 기록을 그대로 둔 채 `scope_renaming`을 더하고, [불리언 분기 프로필](../web-boolean-branches-profile.md)은 증명된 불리언 피연산자를 선택합니다. 문장 변환과 더 넓은 제어 흐름 난독화 해제는 이 프로필들의 범위 밖이며, [에픽 인수 감사](../web-epic-acceptance.md)에 현재 기준 충족 현황이 기록되어 있습니다.

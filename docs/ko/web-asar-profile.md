**언어**: [English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← 문서 색인](README.md)

# ASAR 추출 프로필

> 이 문서는 [영문 가이드](../web-asar-profile.md)를 요약한 것입니다. 정확한 경로 정책은 영문 가이드에 있습니다.

`asar-pickle-json-v1`은 명시적으로 고른 원본 산출물만 읽는 오프라인 인프로세스 C++ 리더입니다. 형식 참조 대상은 [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8)입니다. 이 레이아웃과 호환된다고 해서 생성 주체의 릴리스, Electron 여부, 배포자의 진위가 입증되는 것은 아닙니다.

## 허용과 무결성

리더는 파싱에 앞서 Pickle 헤더 두 개, 경계, 정렬, 제로 패딩, JSON 범위를 검증합니다. 내부 패킹된 오프셋은 `8 + headerSize`를 기준으로 한 정규 부호 없는 10진수이고, 파일 범위는 오버플로 없이 검사되며, 비어 있지 않은 패킹 범위는 겹칠 수 없고, 알 수 없는 구조 메타데이터와 중복된 JSON 키는 거부됩니다. 멤버 페이로드를 읽기 전에 모든 것을 검증하며, 실패하면 추출 결과를 공개하지 않습니다.

디렉터리, 파일, 링크는 각각 별도의 레코드입니다. 링크 대상은 비공개로 유지되고 따라가지 않으며, 입력의 권한은 메타데이터일 뿐입니다. 멤버 경로에는 `icu-77.1-nfc-casefold-portable-v1`(엄격한 UTF-8, 이식 가능한 경로 구성 요소, NFC/전체 대소문자 접기/NFC 비교 키, Windows 장치 이름 규칙)을 사용합니다. 비교 키가 증거의 이름을 바꾸는 일은 없고, 원래 이름은 매니페스트 데이터로 남을 뿐 출력 경로가 되지 않습니다.

SHA-256 무결성 선언은 선택 사항입니다. 지원하는 알고리즘에서는 파일 전체 다이제스트와 선언된 모든 블록이 일치해야 하며, 잘못된 선언은 추출을 거부하게 만듭니다. `verified_bytes`는 아카이브의 주장과 일치한다는 뜻일 뿐 인증이 아닙니다.

| 멤버 조건 | 가용성 | 무결성 상태 |
|---|---|---|
| 바이트를 읽을 수 있음, 선언 없음 | `available` | `missing` |
| 지원하는 선언과 일치 | `available` | `verified_bytes` |
| 지원하는 선언과 불일치 | `integrity_mismatch` | `mismatch` |
| 알 수 없는 알고리즘이 지정되고 나머지는 읽을 수 있음 | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| 풀린 루트가 선택되지 않음 | `unpacked_not_selected` | 선언은 미검증 상태로 남음 |
| 없음/타입 불일치/크기 불일치 | `missing_member` / `member_type_mismatch` / `size_mismatch` | 선언은 미검증 상태로 남음 |
| 논리 링크 | `link_not_followed` | 사용 가능한 페이로드 없음 |
| 디렉터리 | `metadata_only` | 사용 가능한 페이로드 없음 |

사용할 수 없는 멤버는 소스, 맵, 네이티브 작업에 바이트를 제공하지 않습니다. 성공한 메타데이터 결과에는 그 제약이 `extraction_status:partial`로 표시되며, `complete`는 선언된 멤버만 대상으로 하므로 무결성 선언이 없는 파일이 포함될 수 있습니다.

## 풀린 디렉터리 연결과 소비자

아카이브와 선택적인 풀린 디렉터리는 같은 불변 스냅샷 안의 불투명한 출현 ID입니다. 백엔드는 `app.asar.unpacked`를 찾지 않고 호스트 경로도 다시 열지 않습니다. 캡처한 항목은 정확한 상대 이름으로 선택되며, 다른 디렉터리를 선택하면 다른 추출 식별자가 됩니다.

패킹된 멤버는 원본 캡처 버퍼의 불변 슬라이스이고, 풀린 멤버는 선택한 캡처 파일을 참조합니다. 어느 쪽도 실행 파일로 기록되지 않습니다. 소스, 맵, 네이티브 호출은 사용 가능한 `member_id`를 받으며, 소스 앵커는 패킹된 멤버에는 아카이브 바이트 범위를, 풀린 멤버에는 캡처 파일의 범위를 보고합니다. 원시 ASAR 맵 멤버는 명시적으로 연결하기 전까지 `unbound` 상태로 남습니다. 샘플이나 네이티브 애드온은 실행되지 않습니다.

## 인터페이스와 한도

C ABI에는 `neverd_web_asar_extract_json`과 `neverd_web_asar_records_json`이 추가되었고, 워커 작업은 `web_asar_extract`와 `web_asar_records`입니다. 일반 출력에는 멤버 이름, 링크 대상, 소스 텍스트가 들어 있지 않습니다.

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

이 예제의 인덱스는 설명용입니다. `inspect` 페이지의 0부터 시작하는 위치와 ASAR 페이지의 `member_index`를 사용하세요. `-`는 풀린 디렉터리 연결이 없다는 뜻입니다. 독립적인 CLI 실행 사이에 입력이 바뀌면 안 되며, `asar-native-analyze`는 기존 정적 네이티브 파이프라인도 추가로 요청합니다.

| 리소스 | 한도 |
|---|---:|
| 헤더 / JSON 깊이 / JSON 노드 수 / 문자열 하나 | 8 MiB / 64 / 200000 / 4 KiB |
| 선언된 멤버 수 / 디렉터리 중첩 | 10000 / 24 |
| 경로 하나 / 비공개 경로 누적(선언과 선택한 풀린 인덱스) | 4 KiB / 8 MiB |
| 파일 하나 / 선언된 파일 바이트 누적 | 256 MiB / 512 MiB |
| 무결성 블록 크기 / 파일당 블록 수 | 8 MiB / 10000 |
| 캐시된 추출 결과 / 레코드 페이지 항목 수 | 4 / 512 |

이 한도는 캡처, 소스, 맵, 네이티브 예산에 더해지는 것이며 그 예산을 늘리지 않습니다.

`NEVERD_ENABLE_WEB_ASAR=ON`에는 네이티브 ICU4C 77.1(`ICU_ROOT`로 준비된 설치를 가리킬 수 있습니다)과 런타임의 Unicode 16.0이 필요합니다. 이것이 없으면 ASAR는 사용할 수 없는 것으로 보고되며 보조 프로그램으로의 대체 동작은 없습니다. [Windows 제품](../web-windows-product.md)은 검증된 ICU 런타임과 라이선스 고지를 함께 패키징합니다.

검증 범위와 호스트/릴리스 경계는 [지원 매트릭스](../web-support-matrix.md)에서 관리합니다. [데스크톱 어댑터 매트릭스](../web-desktop-adapter-matrix.md)에는 Electron, NW.js/VSIX, Tauri/Wails, CEF/WebView 소비자로 가는 링크가 있습니다. ASAR 추출이 제공하는 것은 검사와 후속 분석을 위한 불변 멤버이며, 애플리케이션 트리 전체를 디스크에 내보내지는 않습니다.

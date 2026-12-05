**언어**: [English](../process-plugin-sdk.md) | [简体中文](../zh-CN/process-plugin-sdk.md) | [繁體中文](../zh-TW/process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](process-plugin-sdk.md) | [Français](../fr/process-plugin-sdk.md) | [Deutsch](../de/process-plugin-sdk.md) | [Español](../es/process-plugin-sdk.md) | [Italiano](../it/process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← 문서 색인](README.md)

# 외부 프로세스 플러그인 SDK

> 이 문서는 [영문 가이드](../process-plugin-sdk.md)를 요약한 것입니다. 제공자 수명 주기, 프로토콜 제한, 결과와 산출물 규칙, 번들 예제, 검증 명령을 담고 있습니다.

외부 제공자는 독립 실행형 프로그램입니다. Python 도우미 `pluginsdk/gui/neverd_gui_plugin.py`는 Python 3.8 이상과 표준 라이브러리만 필요합니다. 매니페스트 이름 `neverd.gui-plugin.v1`은 호환성을 위해 유지합니다. 프로세스 프로토콜은 Qt나 내장 Python에 의존하지 않으므로, 따로 빌드한 C++ 실행 파일을 포함해 어떤 언어로도 같은 프레이밍을 구현할 수 있습니다.

## 제공자 수명 주기

- 호스트는 매니페스트의 실행 파일과 인자 목록을 셸 없이 실행합니다. 프레임은 4바이트 빅 엔디언 길이 뒤에 UTF-8 JSON이 오며, JSON 중첩은 최대 64단계입니다.
- 제공자가 먼저 `hello`를 보내면 호스트가 캡처한 `start` 호출을 하나 보냅니다. 진행률, 로그, 쿼리와 그 응답에는 정확한 작업 식별자가 붙습니다. 그다음 제공자는 `result`를 하나 보내고 종료합니다. 이 교환은 `run(handler)`가 맡습니다. 표준 출력은 프로토콜 프레임 전용으로 남겨 두세요.
- 종료와 취소는 제공자의 프로세스 트리 전체(Windows 작업 또는 POSIX 프로세스 그룹)를 종료합니다. 자체 세션이나 그룹을 시작한 POSIX 자손은 이 트리 밖에 있으며, 제공자가 종료하고 1초 뒤에도 제공자의 파이프를 쥐고 있으면 작업이 실패합니다.
- `Task`는 컨텍스트, 검증된 매개변수, 출력 디렉터리, 진행률, 로그, 선언된 쿼리, 서비스, 이벤트 구독을 제공합니다. 쿼리 실패는 구조화된 상태와 오류 코드를 유지합니다. 필수 쿼리는 실패를 전파해야 하고, 선택 섹션은 적용 범위의 제한을 명시해 보고할 수 있습니다.

## 결과와 산출물

결과는 텍스트, 표, 그래프 보기와 산출물 기술자로 구성됩니다. 산출물은 작업 출력 디렉터리 안에서 해석되고 상대 경로를 사용하며 파일의 SHA-256 다이제스트에 묶입니다. 루트나 형제 디렉터리로의 이탈, 심볼릭 링크를 통한 이탈, 예약된 영수증 경로는 거부되며 Python 3.8에서도 마찬가지입니다. 분석 섹션 후보는 기존 SDK 계약에 따른 호스트의 명시적 쓰기 작업으로 남으며, 제공자가 직접 입력을 변경하지는 않습니다.

## 독립 예제

- Workbench Explorer(`pluginsdk/gui/examples/workbench-explorer`)는 함수 보고서, 명령어 표, CFG 보기, 내보낼 수 있는 산출물을 만듭니다. 별도의 개발자용 매니페스트는 매개변수, 백그라운드 진행률, 실패 처리, 이미지 추가 후보를 보여 줍니다.
- Host Observer(`pluginsdk/common/examples/host-observer`)는 호스트 서비스를 찾아 호출하고 프로젝트 컨텍스트 이벤트를 관찰합니다.
- Tool Roundtrip(`pluginsdk/common/examples/tool-roundtrip`)은 동작 선언과 Tools 소비자를 위한 결정적 호출자를 제공합니다. 이 소비자는 별도의 Tools 계층과 CLI 계층이 제공합니다.

각 prepare 스크립트는 완전한 제공자 패키지를 복사하고 정확한 Python 실행 파일을 기록하므로, 예제는 소스 트리 밖에서도 `PYTHONPATH`나 내장 SDK 설치 없이 실행됩니다. Workbench 보고서 쿼리에는 로드된 프로젝트가 필요하며, 워커와 GUI/CLI 어댑터가 이를 제공합니다. 제공자는 분석 엔진을 링크하지 않습니다.

## 검증

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK`는 NPH 테스트 빌드에 같은 스위트를 등록합니다. 검증하려는 지원 인터프리터마다 실행하세요. 이 스위트는 분할된 프레이밍, 작업 식별자, 오류, 서비스와 이벤트, 산출물 격리, 예제 보고서 구성을 분석 엔진을 로드하지 않고 검증합니다.

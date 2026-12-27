**언어**: [English](../jvm-recovery.md) | [简体中文](../zh-CN/jvm-recovery.md) | [繁體中文](../zh-TW/jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](jvm-recovery.md) | [Français](../fr/jvm-recovery.md) | [Deutsch](../de/jvm-recovery.md) | [Español](../es/jvm-recovery.md) | [Italiano](../it/jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← 문서 색인](README.md)

# Java 클래스 및 JAR 복원

파일을 [워크벤치](gui.md)에 끌어 놓으면 소스와 원래 명령어를 나란히 볼 수 있습니다.

> 이 페이지는 [영문 가이드](../jvm-recovery.md)의 요약 번역입니다. 명령, 버전별 지원 범위, 멤버 선택, 결과 상태, SDK 진입점, 제한을 담았으며, 버전별 근거와 검증 절차, 측정값은 영문 가이드를 참고하세요.

`neverd java`는 클래스 파일, JAR, 함께 제공된 UTF-8 Java 소스를 읽습니다. 엔진은 입력의 클래스 파일 버전을 따르며 JVM 설치가 필요 없습니다. CLI, C SDK, 워커, 워크벤치는 같은 `language-recovery-v1` 보고서와 메서드별 진단을 공유합니다.

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## 버전별 지원 범위

| 클래스 파일 버전 | 지원 범위 |
| --- | --- |
| 45.0–45.3(Java 1.0 / 1.1) | 짧은 `Code` 길이를 쓰는 초기 형식과, 스택 맵 이전 바이트코드를 포함한 실제 컴파일러 출력입니다. 샘플의 산술, 제어 흐름, 타입이 있는 catch가 Java로 복원됩니다 |
| 46–65(Java 1.2–21) | 메이저 버전마다 컴파일러 클래스 하나씩이며 네이티브 8, 11, 17, 21 출력을 포함합니다. 타입 IR, 메서드 단위 Java 리프팅, 동작 검증 |
| 66–71(Java 22–27) | 메이저 버전마다 컴파일러 클래스 하나씩이며 범위와 검증은 같습니다 |
| 프리뷰 | 메이저 56부터 마이너 65535에는 해당 런타임 릴리스를 명시하고 `--enable-preview`를 지정해야 하며, 마이너 0은 일반 바이트코드를 선택합니다 |
| Kotlin 메타데이터 1.9.0 및 2.4.0 | 메이저 61 클래스에 기록된 두 메타데이터 버전입니다. 메서드 뷰는 JVM 의미론과 Java 표기를 사용합니다 |

클래스 파일 버전이 식별하는 것은 언어 릴리스가 아니라 형식입니다. 45.3 헤더는 Java 1.0과 1.1 모두를 나타낼 수 있고, 최신 컴파일러가 오래된 형식을 대상으로 삼을 수도 있습니다. 인식, 인벤토리, 디코딩, 타입 리프팅, Java 복원은 각각 별도의 결과를 내며, 미래의 메이저 버전은 버전 진단을 냅니다. 공식 규칙은 [JVM 사양](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html)에 있습니다.

## 멤버 선택과 근거

- 기본 JAR 뷰는 기본 항목을 선택합니다. 런타임을 명시하고 메인 매니페스트의 `Multi-Release` 속성이 켜져 있으면 논리 경로마다 적용 가능한 가장 높은 변형을 선택하므로, Java 17 요청이 `META-INF/versions/11/`의 항목을 선택할 수 있습니다. 모든 물리 변형은 멤버 경로와 저장 범위와 함께 계속 표시되고, 읽을 수 있는 각 파일에는 압축을 푼 바이트의 SHA-256이 붙습니다. 컴포넌트 선택기로 선택되지 않은 항목도 검사할 수 있습니다. 아카이브 처리는 [JAR 사양](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html)을 따릅니다.
- 클래스 식별자는 입력, 포함하는 아티팩트, 물리 멤버, 변형, 요청한 런타임, 내부 이름에서 도출되며, 메서드는 원시 이름과 디스크립터를 사용합니다. 명령 행에는 메서드 기준 PC, 물리 오프셋, 후속 명령, 매핑된 Java 행이 담깁니다. 컴파일러가 만든 행 번호 테이블, 지역 변수 테이블, 제네릭 시그니처도 따로 볼 수 있으며, 표시되는 매개변수와 지역 변수 이름은 결정적인 자리표시자입니다.
- `--dependency` 옵션을 반복하면 순서가 있는 로컬 클래스 파일이나 JAR을 제공할 수 있습니다. 컴포넌트 그래프에는 누락된 정의, 모호한 후보와 그 순서가 기록되며, 필요한 정의가 없거나 모호하면 타입 프런트엔드는 대입 가능성을 미해결로 남깁니다. 리플렉션, 라이브러리 로딩, 동적 링크는 명시적인 미해결 간선으로 남습니다. 부트스트랩 메서드, 정적 초기화자, 클래스 로더는 실행되지 않습니다.

## 메서드 뷰와 결과

- 바이트코드 뷰는 디코딩한 명령, 상수 풀 참조, 디스패치 순서의 핸들러, 원래 위치를 보여 줍니다. 타입 IR은 지역 변수, 할당과 생성자의 동일성, 병합, 정상 및 예외 후속을 추적합니다. 형식이 잘못되었거나 지원하지 않는 메서드는 고유한 진단과 마지막으로 사용 가능한 뷰를 유지하며, 다른 메서드는 계속 접근할 수 있습니다.
- Java 렌더러는 한정 식, 필드 효과, 생성자, 구조화된 분기와 루프, switch 영역, 단일 타입 catch, 지원되는 정수 SAM 람다와 문자열 연결을 처리합니다. 일반 모니터 영역, 레거시 서브루틴, 복잡한 합류, 다중 핸들러 정리, try-with-resources, 지원하지 않는 동적 호출은 바이트코드 또는 IR 범위로 다룹니다.
- `reconstructed_source` 행은 한 메서드에 대해 생성한 Java를, `extracted_source`는 함께 제공된 원본 텍스트를, `disassembly_only`는 디코딩 결과(타입 IR이 함께 있을 수도 있음)를 담습니다. 컴포넌트나 작업은 `partial_reconstruction`, `malformed`, `budget_exceeded`, `unsupported`, `cancelled`를 가능한 경우 이유와 입력 오프셋과 함께 보고합니다. Kotlin 어노테이션은 고유한 메타데이터 버전과 값을 유지하며, [Kotlin 메타데이터 문서](https://kotlinlang.org/docs/metadata-jvm.html)를 참고하세요.
- 워크벤치에서 **명령 팔레트 → JVM 클래스 및 JAR 검사…** 를 열어 릴리스를 고른 다음 물리 멤버와 원시 메서드 키를 선택합니다. 탭에는 Java, 바이트코드, 타입 IR, 아티팩트 근거가 표시됩니다. 명령을 선택하면 해당 소스 행으로 이동하고, 소스 행을 선택하면 대응하는 명령이 강조됩니다. 복사는 활성 탭에 적용되고, 내보내기는 새 파일을 만들며, 전체 보고서 내보내기에는 열지 않은 탭도 포함됩니다.

## SDK와 제한

- C 진입점은 `neverd_jvm_recover_json_v1(path, options_json, stop, context)`이며, 반환된 문자열은 `neverd_free_string`으로 해제합니다. 워커 작업은 `jvm_recover`이고 경로와 같은 옵션을 받습니다. 선택자는 `release`, `preview`, `inventory`, `class`, `method`, `component`, 순서가 있는 `dependencies`입니다. 콘텐츠 다이제스트, 입력 이름과 순서, 런타임 뷰, 수용 한도가 모두 같으면 프로세스 내 유한 인덱스가 연속된 메서드 요청을 처리합니다.
- 기본 한도는 의존성을 포함한 입력 전체 32 MiB, 압축을 푼 아카이브 64 MiB, 클래스 또는 소스 멤버당 4 MiB, 컴포넌트 4,096개, 의존성 32개, 보고서 4 MiB입니다. SDK 옵션으로 `max_member_bytes`, `max_expanded_bytes`, `max_method_work`, `max_job_items`를 더 작게 지정할 수 있습니다.
- 아카이브 리더는 단일 디스크 ZIP32 프레이밍, 저장(무압축) 항목, deflate를 받아들입니다. ZIP64와 다중 디스크 컨테이너는 명시적인 진단을 내고, 중첩 아카이브는 불투명하게 남습니다. 컨테이너 전체 오류는 컨테이너를 거부하고, 멤버별 오류는 각자 독립된 결과를 유지합니다. 취소는 파일 및 파싱 경계와 바이트코드 분석 중에 확인합니다.
- `unittests/jvm/fixtures`의 픽스처에는 자체 소스, 컴파일러 플래그, 해시, 독립적인 `javap -v -p -c -s` 관측값이 기록되어 있습니다. `qualify.py`가 로컬 툴체인으로 이를 다시 생성하며(`--jdk8`, `--jdk11`, `--jdk17`, `--jdk21`, `--current`, `--ecj`, 반복 가능한 `--kotlin`), `qualify_behavior.py`는 원본 빌드와 복원한 빌드를 같은 하네스로 실행합니다. 프로덕션 분석은 아티팩트 바이트만 읽습니다.

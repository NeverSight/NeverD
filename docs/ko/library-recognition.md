**언어**: [English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← 문서 색인](README.md)

# 라이브러리 인식과 소스 보기

> 이 문서는 [영문 가이드](../library-recognition.md)를 요약한 것입니다. 픽스처별 세부 사항과 접기의 세부 예외는 영문 가이드에 있습니다.

라이브러리 특징 팩은 기존 함수와 명령어에 근거를 붙여, HighC와 LLVMC에서 읽기 쉬운 식별 정보와 복원 가능한 소스 접기를 제공합니다. 인식은 함수 본문을 바꾸거나, 인라인 연산에 피호출 함수를 추가하거나, 호출 인자를 바꾸거나, 바이너리 재작성을 승인하지 않습니다.

## 지원하는 프로필

고정된 `signatures/features` 트리에는 규칙이 59개 있습니다. 적용 범위 표(`signatures/features/COVERAGE.md`), 매니페스트, 보관된 컴파일러 출력에 소스 출처, 해시, 툴셋, 구성이 기록되어 있습니다.

| 프로필 | 연산(규칙 수) |
| --- | --- |
| libc++ `cc7be199`, Clang 22.1.6, arm64 Mach-O, C++17, O2 | `basic_string<char/wchar_t>`, `vector<uint32_t/uint64_t>`의 size, empty, data, capacity(16개) |
| MSVC STL 14.44.35207, x64 PE/COFF, `/MT`, C++17, O2 | 같은 문자열·vector 접근자(16개) |
| MSVC 프로필의 ATL/MFC 문자열, `StrTraitATL<ChTraitsCRT>` | 생성, 복사, 대입, GetBuffer, ReleaseBuffer(함수 전체 바이트 규칙 10개), length, empty, data(식 규칙 6개) |
| MSVC 프로필의 ATL COM, `CComPtr<IUnknown>` | 생성, 복사, 대입, 해제, 소멸(6개) |
| musl 1.2.5, Clang 22.1.6, x64 ELF | memcpy, memmove, memset, memcmp, strlen(함수 전체 바이트 규칙 5개) |

모든 규칙에는 독립적인 근거가 필요합니다. STL과 ATL/MFC 문자열은 멤버 심벌 또는 인증된 리시버 타입에 더해 레이아웃과 데이터 흐름이, COM은 리시버 식별에 더해 가상 함수 슬롯, 가드, 스토어, AddRef/Release 순서가, libc는 완전히 검증된 바이트 패턴이 필요합니다. CString과 libc 규칙은 함수 전체 범위만 보장합니다.

C++의 생성자, 소멸자, 대입 연산자라는 일반적인 이름만으로는 어느 라이브러리인지 알 수 없으며, 소스 리비전은 규칙의 출처를 가리킬 뿐 대상을 빌드할 때 쓴 버전을 뜻하지 않습니다. 다른 레이아웃, 할당자나 트레이트, `vector<bool>`, 디버그 또는 하드닝 구성, 다른 아키텍처, LTO, 독립적인 리시버 식별이 없는 심벌 제거 상태의 구조적 유사 코드는 분류되지 않은 채로 남습니다.

## 불러오기와 확인

특징 파일 하나를 지정하거나 시그니처 트리에서 자동으로 고릅니다.

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json`은 `schema_version:1`과 C 소스 페이지 배열을 반환합니다. `--func`와 기본 C 언어(선택적으로 `--llvm`)가 필요하며 `--no-opt`나 가상화 해제와는 함께 쓸 수 없습니다. 한도는 페이지당 2 MiB, 함수당 32 MiB, CLI JSON 결과 64 MiB이며 초과하면 오류가 납니다.

워크벤치에서 바이너리를 열고 **파일 → 파일 불러오기 → FLIRT 시그니처 파일...** 항목을 선택한 다음, `.json` 특징 팩이나 `.pat` 파일을 고릅니다. C와 LLVMC 창에서 **라이브러리 코드 접기** 토글을 켜면 인식된 각 라이브러리 연산이 한 줄 요약으로 표시됩니다. 요약을 클릭하거나 숫자 키패드의 +를 누르면 원래 소스가 복원됩니다. 복사와 내보내기에는 항상 전체 소스가 쓰입니다. 다른 팩을 불러오면 분석과 접기 상태가 무효화되고, 거부된 팩은 이전의 유효한 스냅샷을 그대로 둡니다.

## 식별과 매핑 규약

세션은 원본 이름, 링키지 이름, 표시 이름, 출력되는 C 식별자를 따로 보관합니다. 우선순위는 사용자 이름이 가장 높고, 그다음이 디버그 정보, 심벌, 임포트/익스포트, 링커 MAP 데이터입니다. 함수 전체에 유일하게 일치한 결과는 권위 있는 이름이 없을 때만 표시 이름이 됩니다. 인식은 STL 타입 라이브러리를 만들어 내지 않으므로, PDB 정보를 쓰는 보기가 `vector`나 `basic_string` 같은 외부 레코드 타입을 참조하더라도 그것만으로는 컴파일되지 않습니다.

`neverd_resolve_addr` 함수는 선택 항목인 `display_name`, `linkage_name`, 이름과 표시 이름의 출처, `recognition_state`, `library_annotations`를 제공합니다. 함수 목록, 상호 참조, 호출 그래프, 소스 페이지가 이 식별 정보를 공유합니다. 분석 전의 질의는 “일치 없음”이 아니라 `pending`을 반환합니다.

`neverd_ir_view_json`은 C 페이지에 `function_identity`와 `library_regions`를 추가합니다. 영역은 범위(`whole-function`, `inline-expression`, `inline-region`, `call-site`), 원래 출현 위치, 규칙/프로필/근거 해시, UTF-8 바이트 범위를 가집니다. 호출 지점 영역은 원래의 `callee` 주소와 `callee_identity`도 가집니다. C ABI 구조체는 커지지 않으며 기존 클라이언트는 이 선택 필드를 무시해도 됩니다. [워커 프로토콜](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping)을 참고하세요.

인식과 접기 가능 여부는 별개의 결과입니다. 접으려면 유지되는 모든 출현 위치가 실제로 출력된 소스에 완전히 대응되어야 하며, 어떤 범위든 공개하기 전에 표시가 붙은 출력이 일반 C와 바이트 단위로 같아야 합니다. 삭제되었거나 모호한 관측은 알 수 없음으로 남고, 겹치는 영역은 펼쳐진 상태를 유지합니다. 다만 증명된 포함 연산이 중첩 접기를 소유하는 경우는 예외입니다. 예외 처리는 보증하지 않습니다. 알 수 없는 정리 대상, 불완전한 메타데이터, 지원하지 않는 예외 경로로는 COM 정책을 증명할 수 없습니다.

## 검증

[테스트 가이드](testing.md)의 설명대로 `NeverDLibraryRecognitionTests`와 `NeverDSessionCAPITests`를 빌드하고 실행합니다. 이 테스트는 특징 저장소의 원본 컴파일러 출력을 사용하며 프로필 다섯 개 전부, 근접 불일치 사례, 충돌, 이름 우선순위, 복원 가능한 소스 매핑을 다룹니다. [소비자 영수증](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md)에는 테스트한 엔진 리비전, 정확한 개수, 기준선 실패, 건너뛴 범위가 기록되어 있습니다. 프로필 매트릭스가 통과해도 저장소 전체 테스트 집계가 녹색이라거나 테스트하지 않은 런타임 구성을 지원한다는 뜻은 아닙니다.

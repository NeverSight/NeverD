**언어**: [English](../lua-recovery.md) | [简体中文](../zh-CN/lua-recovery.md) | [繁體中文](../zh-TW/lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](lua-recovery.md) | [Français](../fr/lua-recovery.md) | [Deutsch](../de/lua-recovery.md) | [Español](../es/lua-recovery.md) | [Italiano](../it/lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← 문서 색인](README.md)

# Lua 소스 복원

파일을 [워크벤치](gui.md)에 끌어 놓으면 소스와 원래 명령어를 나란히 볼 수 있습니다.

> 이 페이지는 [영문 가이드](../lua-recovery.md)의 요약본으로, 명령, 버전·프로필 표, 결과 상태, 안전 한도, 검증 명령을 담고 있습니다. 릴리스별 레이아웃과 소스 생성의 세부 사항은 영문 가이드를 참고하세요.

`neverd lua`를 실행하거나 **명령 팔레트 → Lua 소스 복원…** 메뉴를 선택합니다. 두 방법 모두 같은 오프라인 C++ 리더를 사용하며, 워크벤치는 요청을 분석 워커에 보냅니다. 표준 컴파일러가 만든 산출물에는 **공식 Luau**를, 해당 릴리스의 바이트코드와 타입 버전을 반드시 맞추려면 **공식 Luau 0.659**를 선택합니다. Luau 바이트코드에는 식별용 시그니처가 없어서 파일 이름만으로는 오피코드 인코딩을 알 수 없습니다.

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

기본 소스 뷰는 진입 프로토타입을 선택합니다. JSON 보고서에는 0부터 시작하는 프로토타입 ID, 코드, 진단, 탐색 정보가 담깁니다. 워크벤치에서 프로토타입과 바이트코드 행을 선택하면 해당하는 소스 줄로 이동하며, **근거**에는 헤더, 디버그 메타데이터, 입력의 SHA-256이 표시됩니다. 복사와 소스 내보내기는 선택한 프로토타입을 대상으로 하고, 보고서 내보내기에는 모든 프로토타입이 포함됩니다. 파일 내보내기는 항상 새 파일을 만듭니다. CLI의 Ctrl+C와 대화상자의 **취소**는 중지를 요청하며, 대화상자를 닫으면 워커가 해제됩니다.

## 버전별 지원 범위

| 입력 또는 선택한 프로필 | 식별 방법 | 검증 대상 |
| --- | --- | --- |
| UTF-8 `.lua`, `.luau` | 확장자와 텍스트 검사 | 추출, 복사/내보내기, CLI와 GUI의 일치 |
| PUC Lua 1.0, 1.1, 2.1, 2.2 | 소스 입력. 이 릴리스들은 외부 바이너리 컴파일러가 나오기 전에 배포됨 | UTF-8 추출 |
| PUC Lua 2.4 | 시그니처와 디스크 버전 0x23 | 2.4(원본 32비트 생성 도구 포함) |
| PUC Lua 2.5와 3.0 | 공용 디스크 버전 0x25 | 2.5와 3.0 |
| PUC Lua 3.1과 3.2 | 서로 다른 디스크 버전 0x31과 0x32 | 3.1과 3.2.2 |
| PUC Lua 4.0 | 시그니처, 버전 0x40, 숫자 표현 판별 | 4.0.1 |
| PUC Lua 5.0 | 시그니처, 버전 0x50, 명령어 레이아웃, 숫자 표현 판별 | 5.0.3 |
| PUC Lua 5.1 | 시그니처, 버전 0x51, ABI 헤더 | 5.1.5 |
| PUC Lua 5.2 | 시그니처, 버전 0x52, ABI 헤더와 꼬리 부분 | 5.2.4 |
| PUC Lua 5.3 | 시그니처, 버전 0x53, 숫자 표현 판별 | 5.3.6 |
| PUC Lua 5.4 | 시그니처, 버전 0x54, 숫자 표현 판별 | 5.4.8 |
| PUC Lua 5.5 | 시그니처, 버전 0x55, 네 가지 표현 판별 | 5.5.0 |
| LuaJIT 1.0과 1.1 | 명시적인 런타임 프로필과 공용 Lua 5.1 헤더 | 1.0.3과 1.1.8 |
| LuaJIT 2.0 | ESC-LJ, 덤프 v1 | 리비전 `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ, 덤프 v2와 호환성 플래그 | 리비전 `3bfb8fa4ab970b36d42d108ead04e92341c49998`의 두 가지 덤프 프레임 레이아웃 |
| 공식 Luau 0.659 | 명시적인 프로필, 바이트코드 6, 타입 버전 3 | 컴파일러 `f8a1e0129dce62c8c07ed5828781438e74452671`, `-O0`, `-t1` 타입 메타데이터 포함 |
| 공식 Luau | 명시적인 프로필, 직렬화 버전 1~14, 타입 버전 1~3(있는 경우) | 직렬화 버전별, 그리고 세 가지 타입 인코딩 모두에 대한 자체 컴파일러 출력 |
| 그 밖의 리비전, 인코딩, 임베딩 | 확보한 버전·프로필 근거를 유지하며, 지원하지 않는 레이아웃은 그 경계에서 멈춤 | 미검증 |

- 생성 도구가 LuaJIT 1.0임을 알고 있다면 `luajit-1.0`을 선택합니다. 이 도구의 Lua 5.1 알파 헤더는 이후 파일 시그니처와 같지만 프로토타입 레이아웃은 다릅니다. `luajit-1.1` 프로필은 안정 5.1 형식에 대해 호출자가 지정한 런타임을 기록합니다. 자동 감지는 직렬화 형식 계열을 보고하고, 안정 레이아웃이 실패하면 알파 레코드 순서를 시도합니다. 두 시도는 같은 작업 예산을 공유합니다.
- PUC 픽스처는 32비트 C `int`, binary64 숫자, 리틀 엔디언 명령어 워드를 사용합니다. 리더는 헤더의 바이트 순서와 직렬화된 4/8바이트 `size_t`를 따르며, 정수형 `lua_Number`, 비표준 청크 형식 번호 및 그 밖의 숫자 표현은 '지원하지 않음' 결과가 됩니다.
- LuaJIT 덤프의 바이트만으로는 생성 도구의 리비전과 GC64 구성을 알 수 없습니다. Luau 프로필은 업스트림 태그부터 0.748까지의 안정적인 직렬화 형식을 다룹니다. 실험적인 class 바이트코드 100과 사용자 정의 오피코드 인코더에는 각각 별도의 레이아웃이 필요합니다.

## 결과 읽기

- `language-recovery-v1`에는 입력의 SHA-256, 선택한 프로필, 헤더 근거, 루트 프로토타입, 함수 목록이 기록됩니다. 명령어 오프셋은 파일 바이트 오프셋이고, PC는 직렬화된 워드 단위이며, 소스 줄 번호는 1부터 시작합니다. 원래의 디버그 이름과 줄 번호는 생성된 레지스터·upvalue 이름과 별도로 유지됩니다.
- 파일 전체와 각 함수에는 명시적인 상태가 있습니다. 일반 텍스트는 `extracted_source`, 완전히 표현된 본문은 `reconstructed_source`가 됩니다. 해석하지 못한 명령어, 열린 결과 구간, 캡처 수명, 분기가 있으면 `partial_reconstruction`이 되고 해당 프로토타입에 대한 진단이 붙습니다. 완료된 형제 함수와 바이트코드 근거는 계속 확인할 수 있습니다.
- 잘못된 레코드, 알 수 없는 프로필, I/O 실패, 예산 초과, 취소는 각각 다른 결과가 됩니다. CLI는 복원이 불완전하면 0이 아닌 값으로 종료하며, 그 경우에도 `--json`으로 근거를 내보낼 수 있습니다.
- 파서는 변경 불가능한 바이트만 읽으며 Lua 로더, VM, 플러그인을 호출하지 않습니다. 한 번의 요청에서는 입력 512 KiB, 명령어 워드 8,192개, 목록·디코딩 항목 32,768개까지 받아들입니다. 텍스트 확장과 중첩에도 각각 독립적인 한도가 있습니다. 디버그 정보가 제거된 데이터에서 원래의 식별자나 생성 도구의 버전을 유추하지는 않습니다.

## 검증

- `unittests/lua/fixtures`의 자체 소스와 컴파일러 매니페스트는 디버그 정보가 있는/제거된 산출물, 제어 흐름, 가변 인자, 정수 하위 타입, 메타메서드 순서, 종료 처리를 다룹니다. 동작 검증 스크립트는 이 자체 입력을 컴파일하고 기록된 바이트 해시를 확인한 뒤, 원본과 복원된 **소스 텍스트**를 각각 맞는 인터프리터로 실행합니다. 제출된 바이트코드는 절대 실행하지 않습니다.
- 릴리스 매니페스트에는 컴파일러, 플래그, 입력 해시, 독립적인 명령어 관측 결과가 기록되어 있습니다. 항목 하나를 재현하려면 `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH`를 실행합니다.
- `unittests/lua/LuaRecoveryTests.cpp`는 손상된 피연산자, 누락된 보조 워드, 대표 청크의 잘린 모든 접두부, 취소를 검증합니다. `tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp`는 실제 CLI와 데스크톱 내보내기 결과를 비교합니다.

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

직렬화 형식 참고 자료로는 [PUC Lua 릴리스](https://www.lua.org/versions.html), [LuaJIT 덤프 정의](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h), [Luau 0.659 바이트코드 정의](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h)가 있습니다.

**언어**: [English](../web-bun-profile.md) | [简体中文](../zh-CN/web-bun-profile.md) | [繁體中文](../zh-TW/web-bun-profile.md) | [日本語](../ja/web-bun-profile.md) | [한국어](web-bun-profile.md) | [Français](../fr/web-bun-profile.md) | [Deutsch](../de/web-bun-profile.md) | [Español](../es/web-bun-profile.md) | [Italiano](../it/web-bun-profile.md) | [Русский](../ru/web-bun-profile.md) | [العربية](../ar/web-bun-profile.md)

[← 문서 색인](README.md)

# Bun 독립 실행 파일 추출 프로필

> 이 문서는 [영문 가이드](../web-bun-profile.md)를 요약한 것입니다. 고정된 레이아웃 소스 파일, 필드 단위 허용 규칙, 검증 해시는 영문 가이드에 있습니다.

C++ 오프라인 리더는 이 Bun 1.4.2 컨테이너 규약을 지원합니다. `neverd web bun FILE`을 실행하거나, 허용된 원본 산출물에 `neverd_web_bun_extract_json`을 호출합니다. 페이지는 `neverd_web_bun_records_json`을 쓰며 종류는 `modules` 또는 `regions`이고, 워커는 `web_bun_extract`와 `web_bun_records`를 제공합니다. `bun-71d0d439-prelinked-linux-x64-elf-v1`은 공식 Claude Code 2.1.296 Linux x64 산출물에서 확인된 사전 링크 그래프와 런타임 옵션 확장도 허용하며, 선택은 파일 이름이 아니라 검증된 그래프 플래그로 결정됩니다.

| 대상 | 컨테이너 | 기준 레이아웃 프로필 |
|---|---|---|
| Linux x64 | ELF64 리틀 엔디언 | `bun-1.4.2-linux-x64-elf-v1` |
| Linux ARM64 | ELF64 리틀 엔디언 | `bun-1.4.2-linux-arm64-elf-v1` |
| macOS x64 | 단일 아키텍처 Mach-O 64 리틀 엔디언 | `bun-1.4.2-macos-x64-macho-v1` |
| macOS ARM64 | 단일 아키텍처 Mach-O 64 리틀 엔디언 | `bun-1.4.2-macos-arm64-macho-v1` |
| Windows x64 | PE32+ | `bun-1.4.2-windows-x64-pe-v1` |
| Windows ARM64 | PE32+ | `bun-1.4.2-windows-arm64-pe-v1` |

여섯 대상 모두 목록 작성, JS와 에셋 추출, 원본 맵과 캐시 보존을 지원합니다. 맵 디코딩에는 별도의 네이티브 Zstd 기능이 필요하고 바이트코드 디코딩은 지원하지 않습니다. 같은 그래프 리더는 `bun-71d0d439-prelinked-<target>-v1` 프로필에서 사전 링크와 런타임 확장도 인식하며, [캡처한 Claude npm 플랫폼 패키지 8개](../web-claude-code-cross-platform-qualification.md)가 여섯 대상에서 이를 검증합니다. 유니버설 Mach-O, 32비트 및 빅 엔디언 컨테이너, ARM64e, FreeBSD/Android 전용 규약, 스트립된 ELF 섹션 테이블은 검증되지 않았습니다.

이것은 선택한 레이아웃 프로필일 뿐 생성기나 그 버전을 인증하는 것이 아니므로, 응답은 항상 `producer_version_verified:false`를 보고합니다. NeverD는 Bun 실행, 실행 파일 구동, JSC 캐시 로드, 가상 경로 해석, 사용자 설치 환경 조사, 누락된 산출물 다운로드를 하지 않습니다. 레이아웃은 고정된 Bun 리비전 [`744846f844374847c902b5e7fd59b4342a51ef99`](https://github.com/oven-sh/bun/tree/744846f844374847c902b5e7fd59b4342a51ef99)(`bun-v1.4.2` 태그의 커밋)을 따르고, 확장 부분은 [`71d0d439973bb327e57ff90032bfb72ba30c34ef`](https://github.com/oven-sh/bun/blob/71d0d439973bb327e57ff90032bfb72ba30c34ef/src/standalone_graph/StandaloneModuleGraph.rs)를 따릅니다. 이 데이터 형식을 NeverD가 C++로 구현한 것이며 Bun 코드, 런타임, JavaScriptCore는 링크되지 않고, 업스트림 라이선스 고지는 [LICENSES/bun](../../LICENSES/bun/LICENSE.md)에 보존되어 있습니다.

## 허용과 증거

각 컨테이너 리더는 헤더와 테이블의 범위를 제한하고 그래프 레코드를 읽기 전에 모든 범위를 검사합니다. ELF64 리틀 엔디언의 x86-64 또는 AArch64 이미지에는 쓰기 가능하고 실행 불가인 PT_LOAD 안에 고유한 `.bun` PROGBITS 섹션이 필요합니다. Mach-O 이미지에는 읽기/쓰기 가능하고 실행 불가인 세그먼트 안에 `__BUN,__bun` 섹션이 하나 필요하고, PE 이미지에는 그래프 전체가 파일로 뒷받침되는 읽기 전용 초기화 데이터 `.bun` 섹션이 하나 필요합니다. 분석기는 네이티브 라이브러리를 로드하지 않고 코드 서명도 검증하지 않으며, 별칭이 된 섹션, 지원되지 않는 머신 유형, 모호한 매핑은 그래프 내용이 공개되기 전에 실패합니다.

섹션은 8바이트 그래프 길이로 시작해 32바이트 오프셋 레코드와 고정된 16바이트 트레일러로 끝나며, 모듈 레코드는 하나당 52바이트입니다. 이 프로필은 라이터가 설정하는 연속 소스, 소스 해시, 내장 테이블, 시작 카운트 플래그를 요구하고 알 수 없는 플래그는 실패 처리합니다. 페이로드는 메타데이터나 다른 페이로드와 겹칠 수 없고, 해시는 검증이 끝난 뒤에만 시작됩니다. 플래그 11은 불투명한 사전 링크 데이터 블록을, 플래그 12는 불투명한 8바이트 런타임 옵션 레코드를 추가하며, 둘 다 호스트를 설정하지 않습니다. 플래그 13의 링크된 바이트코드 레이아웃은 다른, 지원되지 않는 규약이라 `bun_unsupported_graph_flags`로 실패합니다. 로컬 증거 매니페스트는 `startup_count`, `flags`, `side_id`, `prelinked_module_files`, `runtime_options_bytes`, `compile_exec_argv_file`을 노출합니다.

한도는 원본당 256 MiB, 모듈과 내장 항목 4096개, 세션당 캐시된 추출 결과 4개이며, 취소나 프로세스 전체 메모리는 보장하지 않습니다. 모듈 페이지는 원시 내용, 이름, 소스 맵, 캐시, 모듈 정보, 캐시 출처의 범위로 연결되고, 영역 페이지에는 컨테이너 오프셋, 크기, SHA-256, 출현 위치 식별자가 들어 있습니다. 이름, 소스, 컴파일 인자, 캐시 바이트는 일반 JSON 출력에 나타나지 않습니다. 가상의 `/$bunfs/`와 Windows의 `B:/~BUN/` 키는 불투명한 증거일 뿐 호스트 경로가 아니며, 저장된 `..` 세그먼트가 있어도 파일 시스템 조회나 내보내기는 일어나지 않습니다.

## 로컬 증거 내보내기

`neverd web bun-export FILE NEW_DIRECTORY`는 `neverd_web_bun_export_json(session, revision, extraction_id, output_directory)`을 사용하며, 이미 캡처한 원본과 검증된 추출 결과를 이용합니다. 이는 이름과 내장된 비밀 정보를 포함해 로컬에서 원시 데이터를 명시적으로 공개하는 것이며 네트워크 업로드 권한은 주지 않습니다. 워커에는 내보내기 작업이 없습니다. `neverd web archive-bun-export ROOT FORMAT ARTIFACT_INDEX MEMBER_INDEX NEW_DIRECTORY`는 명시적으로 허용한 `tar`, `tgz`, `zip` 아카이브에서 사용 가능한 멤버 하나를 골라 `original.bin`으로 보존하고, 그 아카이브와 멤버의 식별자를 `original_origin`에 남깁니다.

라이터는 비공개 디렉터리를 만들고 생성한 순번 파일 이름으로 배타적이며 링크를 따르지 않는 쓰기를 하며, 이미 있는 대상(심볼릭 링크 포함)은 거부됩니다. `original.bin`은 원본 전체를, `rNNNNN.bin`은 정확한 각 영역을, `mNNNNN.js`는 엄격하게 디코딩한 UTF-8 소스를 보관합니다. 모든 출력은 다시 읽어 SHA-256을 검사하고 `manifest.json`은 검증 뒤에만 공개되므로, 실패한 내보내기는 일부만 있는 디렉터리나 `manifest.pending`을 남길 수 있습니다. 지원되지 않는 투영은 빈 대체물을 쓰지 않고 원본 바이트를 보존한 채 실패 코드를 보고합니다.

`mNNNNN.readable.js`는 파서가 인식한 토큰 경계에만 공백을 넣으며 모든 원본 바이트, 주석, 라이선스를 순서대로 유지합니다. NeverD는 공개 전에 이를 다시 파싱하지만, 상태 `verified_same_parser_tree`는 런타임 동등성의 증명이 아닙니다. 파싱 실패, 예산 초과, 불일치가 있으면 읽기 쉬운 파일은 만들어지지 않고 진단 코드만 매니페스트에 남습니다. 인덱스에는 JavaScript가 없고 `default-src 'none'`을 선언합니다. 내보내기는 대상 코드 실행, 패키지 설치, 포매터 호출을 하지 않으며, 삭제된 이름, 주석, 타입, 원본 TypeScript 모듈, 네이티브나 JSC 기계어를 복원하지도 않습니다. 실제 산출물 실행과 측정한 복원 한계는 [Claude Code 검증](../web-claude-code-qualification.md)을 참고하세요.

## 소스와 네이티브 소비자

JavaScript 모듈에는 독립된 `source_artifact_id`도 있습니다. 소스 API는 Latin-1 또는 UTF-16LE를 엄격한 UTF-8로 디코딩하거나 저장된 UTF-8 클라이언트 코드를 검증하며, 단독 UTF-16 서로게이트는 투영을 거부하고 원본 바이트는 그대로 남습니다. 소스 해시는 디코딩된 바이트에 대한 것이고, 연결된 원시 영역은 원본 해시와 컨테이너 오프셋을 유지하며, `source_anchor`는 UTF-8 선택 범위를 정확한 원본 범위로 되돌립니다. `bun-navigate`, `bun-view`, `bun-anchor` 명령은 모듈 인덱스와 소스 유형을 명시해 동작하며 외부 추출기나 임시 파일이 필요 없습니다.

모듈 정보, JSC 캐시, 공유 테이블은 불투명한 해시 범위로 남으며, JSC 캐시 ABI나 V8 바이트코드 해석은 지원하지 않습니다. 원본 컨테이너와 네이티브 에셋 멤버는 [네이티브 인계](web-analysis.md)를 통해 독립된 네이티브 세션으로 들어갈 수 있지만, 인코딩된 소스, 맵, 캐시를 독립된 네이티브 이미지로 선택할 수는 없습니다. SEA/pkg/nexe 어댑터에는 각각 [버전이 붙은 규약](../web-native-javascript-matrix.md)이 있습니다.

## 직렬화된 소스 맵

`bun-1.4.2-serialized-source-map-v1`은 명시적으로 요청할 때 추출한 모듈의 비공개 맵을 디코딩합니다. 그 `source_map_region_id`를 `source_map_analyze`에 전달하거나 `neverd web bun-map FILE MODULE_INDEX`(0부터 시작)를 실행하세요. 추출 자체에는 맵 디코딩이 필요 없으므로, 손상된 맵도 원본 증거로 남고 디코딩 요청만 실패합니다. NeverD는 별칭, 틈, 겹침, 잘못된 UTF-8, 뒤에 붙은 바이트를 거부하고 모든 윈도, 레인, 순서 필드를 검증하며, 입력 바이트를 네이티브 구조체로 캐스팅하지 않습니다.

Zstd 압축 해제는 같은 프로세스 안에서 LLVM Support의 네이티브 라이브러리를 쓰고, LLVM에 Zstd가 없으면 정확히 Zstandard 1.5.7 정적 SDK(`zstd::libzstd_static`)를 선택적으로 쓸 수 있습니다. 그 [BSD 고지](../../LICENSES/zstd/README.md)는 바이너리와 함께 배포됩니다. 아무것도 다운로드하지 않고 명령줄 도구도 실행하지 않습니다. 각 프레임은 누적 출력 예산에 맞춰 사전 검사되고, 실패는 빈 소스로 대체하지 않고 고정된 진단이 되며, 기능은 `available_on_request` 또는 `zstd_unavailable`로 보고됩니다. 디코더가 없으면 `bun_source_map_zstd_unavailable`을 반환합니다. 이 누락을 테스트하려면 `-DCMAKE_DISABLE_FIND_PACKAGE_zstd=ON`을 설정하고, 설치된 SDK를 고르려면 `zstd_DIR`을 그 CMake 패키지 디렉터리로 지정합니다. 한도는 저장된 맵 8 MiB, 소스 10000개, 앵커 100000개이며, 디코딩된 소스는 하나당 4 MiB, 합계 8 MiB입니다.

생성기는 심볼 이름과 필드가 하나뿐인 매핑 없는 세그먼트를 버리고 `sourceRoot`, `file`, 무시 목록을 직렬화하지 않으므로, 응답은 이런 누락을 보고합니다. `mapping_coverage`는 `retained_mapped_anchors_only`이고 `name_present`와 `ignored_claim`은 null이며, 이는 해당 속성이 없다는 주장이 아닙니다. 앞의 앵커가 그 사이 텍스트의 상태를 정하지는 않으므로 조회는 `mapping_scope: anchor_only_intervening_boundaries_unknown`을 보고합니다. 모듈의 디코딩된 소스와의 연결은 `provenance_verified:false`가 붙은 `container_assertion`이고, 다른 소스를 조회에 전달하는 것은 `caller_assertion`입니다.

## 검증

자체 제작한 코퍼스의 기록과 재생성 입력은 [`unittests/web/fixtures/bun`](../../unittests/web/fixtures/bun/README.md)에 있습니다. 고정된 공식 컴파일러로 만든 실제 Linux x64 기준 실행 파일 다섯 개는 실행하지 않고 읽었으며, [교차 컨테이너 코퍼스](../../unittests/web/fixtures/bun/cross/README.md)는 컴파일러 산출 이미지 20개를 추가합니다. 기본 C++ 테스트는 합성임을 명시한 컨테이너 래퍼와 악의적 변형을 사용합니다. 전체 컨테이너 테스트에는 따로 제공되는 코퍼스가 필요하며, 일반 로컬 실행은 입력이 없으면 건너뛰고 [필수 생성기 검증](../web-producer-corpus-qualification.md)은 입력 누락을 실패로 처리합니다.

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceMapTests NeverDWebSDKTests
NEVERD_BUN_142_CORPUS=/path/to/pinned-corpus NEVERD_BUN_142_CROSS_CORPUS=/path/to/cross-images build-release/bin/NeverDWebArtifactTests --gtest_filter='WebBun.*'
build-release/bin/NeverDWebSDKTests --gtest_filter='WebSDK.Bun*'
build-release/bin/NeverDWebSourceMapTests --gtest_filter='WebBunSourceMap.*'
ctest --test-dir build-release/tools/neverd-worker -R NeverDWorkerWeb --output-on-failure
```

코퍼스 컴파일러와 기록기는 분석, 빌드, 테스트의 전제 조건이 아니며, CLI와 워커 테스트는 사용할 수 없는 외부 도구 PATH를 씁니다. 전체 코퍼스는 macOS arm64 Release 리더에서 검증되었고, [Windows Server 2025 x64 제품](../web-windows-product.md)은 네이티브 소유권과 선택한 Bun 소비자를 따로 검증합니다. 2026-10-12의 네이티브 정적 SDK 검증에서는 선택적 Zstandard 1.5.7 SDK가 완전한 Bun 1.4.2 이미지 12개를 디코딩했고, `neverd web bun-map <image> 0`은 `PATH=/neverd-no-external-tools` 아래에서 전부 성공했습니다. 보고서 해시는 영문 가이드에 있습니다.

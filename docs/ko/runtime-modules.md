**언어**: [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← 문서 색인](README.md)

# 명시적 바이너리 모듈과 디버그 정보

> 이 페이지는 [영문 가이드](../runtime-modules.md)를 요약한 것입니다. 전체 계약, 한도, 모든 연산은 영문 가이드에 있습니다.

`NeverDModules`는 호출자가 제공한 바이너리 파일과 디버그 파일의, 형식에 독립적인 카탈로그를 관리하며, 시스템 파일과 직접 빌드한 모듈이 같은 인터페이스를 사용합니다. 준비는 즉시 또는 지연으로 이루어지고, 디버그 ID는 엄격하게 검증되며, 게스트 매핑은 트랜잭션으로 처리되고, 리소스는 검증된 CPU 정지 지점에서 복구할 수 있습니다. C SDK, Python 바인딩, JSON Lines CLI는 `buffer` 및 `linux-kernel`을 지원하는 영속 실행 컨텍스트를 공유합니다. Windows 드라이버와 Ring3 어댑터는 별개입니다.

## 입력 선언과 준비

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

[구성 스키마](../../resources/modules/schema/modules.schema.json)가 이 파일을 규정합니다. 명시적인 절대 기준 디렉터리가 상대 경로를 해석합니다. 등록은 파일에 접근하지 않으므로 파일은 나중에 제공해도 되며, 알 수 없는 필드, 중복 ID, 잘못된 정책, 과도한 선언은 파일을 읽기 전에 실패합니다.

`prepareEager()`는 모든 즉시 선언을 한 번의 카탈로그 갱신으로 준비하며, 입력이 하나라도 실패하면 그 배치는 아무것도 게시되지 않습니다. 모듈의 `load`는 기본값 `eager`를 덮어쓰고, `lookupSymbol(id, name)`은 필요할 때 해당 모듈을 준비합니다. 이 작업들은 게스트 주소 공간을 매핑하지 않고 초기화도 실행하지 않습니다. `reviseUnprepared(id, image, optionalDebug)`는 입력이 관찰 결과를 한 번도 게시하지 않은 선언을 고치고, `attachDebug`는 기존 관찰 결과에 디버그 정보를 추가하며, `moduleOptionsFromFile(path)`는 크기가 제한된 JSON 파일을 읽어 그 `base_directory`(없으면 파일의 상위 디렉터리)로 상대 경로를 해석합니다.

## C SDK와 모듈 CLI

[`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h)를 포함합니다. `neverd_module_set_t`는 프로세스 내부의 불투명한 64비트 ID이며(0은 무효이고 재사용되지 않습니다) 디컴파일러 세션이나 CPU 에뮬레이션이 필요 없습니다. `neverd_module_set_create_v1`은 크기가 정확한 버전 구조체를 받고, `neverd_module_set_from_file`은 이름이 지정된 구성을 읽으며, 나머지 연산(`add_json`, `revise_unprepared_json`, `prepare`, `prepare_eager`, `attach_debug_json`, `inspect_json`, `lookup_symbol_json`, `destroy`)에는 모두 `neverd_module_set_` 접두사가 붙습니다. 실패하면 0 또는 NULL과 호출자가 소유하는 UTF-8 진단(최대 64 KiB)을 반환하고, JSON 결과도 호출자 소유이며(최대 64 MiB), 둘 다 `neverd_free_string`으로 해제합니다. 같은 카탈로그에 대한 동시 연산은 busy를 보고합니다.

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

CLI는 이 함수들만 호출합니다. `inspect`는 입력을 준비하지 않고 선언을 보고하고, `validate`는 즉시 입력을 준비하며, `lookup`은 조회한 소스만 준비합니다. 종료 코드 0은 성공 또는 발견, 1은 잘못된 구성 또는 연산 실패, 2는 일치 항목 없이 성공한 쿼리를 뜻하며, JSON은 stdout으로, 진단은 stderr로 출력됩니다.

## 파일 식별과 수명

준비 단계에서는 크기가 제한된 소스 바이트를 읽어 비공개 읽기 전용 사본을 보관하므로, 파싱, 지연된 심볼 읽기, 이후의 실행이 하나의 스냅샷을 공유합니다. 호출자의 파일을 교체해도 이미 준비된 관찰 결과는 바뀌지 않으며, 사본은 마지막 관찰 결과와 함께 삭제됩니다. `ModuleImage`는 원본 바이트, 불변 `BinaryImage`, SHA-256 식별자, 디버그 제공자를 노출하고 게스트, 프로세스, 세션, CPU, OS 객체를 소유하지 않으며, `ModuleInstance`는 실행에 특화된 바인딩을 제공합니다. 호출자는 연산을 직렬화해야 하고, 호스트 라이브러리는 실행되지 않으며 파일도 다운로드되지 않습니다.

## 명시적 디버그 파일

`debug.kind`는 `pdb`, `dwarf`, `map` 중에서 고릅니다. 선언이 없으면 모듈은 이미지 전용이며, 빌드 경로와 인접 파일은 검색하지 않습니다. 선언된 동반 파일이 기준이며 다른 형식으로 대체되지 않습니다. PDB는 공유 PE/PDB 식별 로더를 쓰고, 분할 DWARF는 동반 파일에 대한 신뢰를 유지하며, MAP은 인증된 ABI나 레이아웃 주장 없이 이름만 제공합니다. `attachDebug(id, input)`은 같은 바이너리 스냅샷을 공유하는 새 관찰 결과를 게시하며, 첨부에 실패해도 아무것도 바뀌지 않습니다. `lookupSymbol()`은 원본 이미지 주소와 심볼 종류를 반환하고 암묵적으로 고른 게스트 주소는 반환하지 않으며, 모호한 이름은 실패합니다. 심볼 이름과 디버그 정보의 존재는 네이티브 실행을 허가하지 않습니다.

## 검사와 한도

`inspect()`와 `moduleSetJSON()`은 지연 입력을 구체화하지 않으며, 경로, 로드 정책, 준비 상태, 크기, 해시, 형식, 원본 기준 주소, CodeView 식별, 제공자 기능을 보고합니다. `debug_loaded`는 제공자가 로드되었다는 뜻이고, `debug_identity_verified`는 현재 일치하는 PDB에만 적용됩니다. 기본값은 모듈 256개, 이미지당 256 MiB, 디버그 파일당 512 MiB, 보관하는 소스 바이트 합계 1 GiB, 쿼리당 심볼 관찰 결과 1000000건이며, `limits`로는 스키마 상한까지의 유한한 값을 설정할 수 있고 구성 JSON은 2 MiB로 제한됩니다.

## 실행 모듈 인스턴스

`NeverDEmulationModules`는 `ModuleBindings`, `ModuleBinding`, `ModuleInstance`와 공유 리소스 요청 경로를 제공하며 Windows에 의존하지 않습니다. 바인딩은 리소스 하나, 인스턴스 ID, 게스트 이름, 범위, 주소 공간, 선택적 기준 주소와 범위를 지정하고, 선언해도 파일은 읽지 않습니다. `materialize(batch, builder)`는 모든 관찰 결과와 매핑 계획을 먼저 준비한 뒤 RAM, 인스턴스 상태, 익스포트를 함께 게시하고, `adopt(batch, validator)`는 환경이 이미 소유한 매핑 위에 관찰 결과를 고정할 수 있게 합니다. 기본 OS 로더는 없으며 재배치, 임포트, 권한, 런타임 데이터에 대한 지식은 호출자의 빌더가 맡습니다. `lookupSymbol(instance, name)` 또는 `lookupExport`로 얻은 익스포트 주소는 메타데이터일 뿐이며 읽기나 실행 권한을 주지 않습니다.

## 리소스 요청과 게시

`requestModule`, `requestDependency`, `requestAddress`는 바인딩 소유자마다 보류 중인 요청을 하나 만듭니다. 접근을 덮는, 선언되었지만 매핑되지 않은 범위만 모듈 ID를 지목하고, 알 수 없는 주소는 파일 이름을 추측하지 않은 채 `UnmappedCandidate`로 남으며, 완전히 매핑된 메모리는 보호 실패를 포함해서 누락된 모듈로 재분류되지 않습니다. `supply(token, batch, builder)`는 파일 IO 전에 소유자, 버전, 시퀀스를 검증하고, 제공이 실패하면 요청과 상태를 유지하며, 성공하면 토큰을 한 번만 소비하고, 매핑된 인스턴스는 교체되지 않습니다. `resolveModuleRequest`는 정지 경계에서 리졸버를 한 번 실행하며 실행 시작, 파일 다운로드, 호스트 디렉터리 검색을 하지 않습니다. `ModulePublicationPreparer`와 `ModuleMappingFinalizer`는 어댑터가 메타데이터를 준비하고 배치 전체를 링크하게 하며, `ModuleExport::Forwarded`는 환경이 해석하는 외부 대상을 표시하고, `AddressSpace::prepareMappings`는 임시 쓰기 가능 매핑 없이 최종 권한을 게시하며, 소스, 링크, 패치 준비가 실패하면 아무것도 게시하지 않습니다.

## 검증된 CPU 리소스 정지

`BackendHooks::ResourcePause`는 선택적이고 순수한 허용 정책이며 파일 IO, 모듈 해석, CPU 실행을 해서는 안 됩니다. 이후에 오는 타입이 있는 `ExecutionExitKind::ResourcePause`만이 최종 백엔드 검증을 게시하며, `ResourcePause`는 결함, 접근, 실제 `ResumePC`, 재시작 종류, 필요한 전체 권한 마스크를 기록합니다. 소프트웨어 Unicorn x64 어댑터는 명령어 페치 경계, 스칼라 정수 MOV/MOVZX/MOVSX/MOVSXD 로드, 정확한 `REP MOVSB` 반복을 허용하고, 그 밖의 형태는 기존 동작을 유지합니다. 일시 정지가 보류 중인 동안에는 CPU 변경과 스냅샷이 거부되며, `ExecutionSession::acknowledgeResourcePause()`는 필수 연속 PC를 유지하고 다음 실행은 반드시 그것을 사용해야 합니다. `ExecutionEnvironment::prepareExecution`은 어댑터 메타데이터를 마무리하고, `ExecutionEnvironment::prepareCPUEntry`는 CPU에 진입하기 전마다 커밋된 RAM의 OS 투영을 새로 고치며, `SessionModelHooks`는 `Stop`, `Emulate`, `Defer`로 독립된 OS 허용 경계를 더합니다.

ARM64에서 Unicorn은 정렬된 주소에서 명령어 인출을 재개할 수 있습니다. LDR 또는 LDUR 계열에서 자연 정렬된 정수 한 개를 읽고 베이스 레지스터를 갱신하지 않는 명령어는 다시 시도할 수 있습니다.

## 일시 정지를 가로지르는 시간 정책

`ExecutionBudget::create()`는 절대 기한 정책을 유지하고, `createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)`는 `enterWork()` 범위를 통해 누적 활동 작업 시간을 계산하므로 정지된 구간은 시간을 소모하지 않습니다. 명령어와 이벤트 크레딧은 유지되며 다시 채워지지 않습니다. 이것은 임의의 호스트 콜백에 대한 엄격한 실제 시간 한도가 아닙니다.

## 영속 실행 C API

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h)는 분석 세션과 독립된 실행 익스포트 15개를 제공합니다. 크기가 정확한 `neverd_execution_options_v1`은 `struct_size`, 유효한 `module_set` 핸들, 필수 `configuration_json`을 담고, 호출자가 그 핸들을 파괴한 뒤에도 실행은 소스 상태를 유지합니다. 구성에는 명시적인 `environment`와 선택적인 `run` 제어 및 `bindings`가 있습니다. `buffer` 종류는 OS 로더 없이 호출자가 제공한 명령어 바이트와 데이터 바이트를 받습니다. [`linux-kernel`](../linux-kernel.md) 환경에서는 커널 함수와 모듈을 실행할 수 있습니다. 알 수 없는 종류를 지정하면 오류가 발생합니다.

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

리전은 비어 있지 않고 페이지 경계에 맞춰져 있으며 서로 겹치지 않는 RAM 범위로서 메모리 한도 안에 있어야 합니다. `permissions`에는 중복 없는 `r/w/x/u` 문자를 넣고, `bytes_hex`는 크기가 제한된 앞부분을 초기화합니다. 생성 시에는 초기 RAM을 매핑하지만 아무것도 실행하지 않습니다. `stop_pc`에 도달하면 선택된 경우 `stopped` 단계가 되고, 선택적인 유한 호출 계획에는 `stack_base`, `stack_size`, `return_pc`가 필요합니다.

| 연산 | 계약 |
|---|---|
| `create_v1`, `destroy` | 워크로드 하나를 유지하거나 해제합니다. 오래된 ID나 종류가 다른 ID는 실패합니다 |
| `run_json` | 다음 이벤트까지 실행을 진행합니다. 실패한 게스트는 유효한 보고서이고 API 실패는 NULL을 반환합니다 |
| `state_json`, `request_pause` | 실행 중에도 호출할 수 있으며 일시 정지는 협력적입니다 |
| `resume` | Paused에서 Ready로 바꿉니다. 실행도 쿼터 보충도 없습니다 |
| `inspect_json`, `instances_json` | 상태와 게시된 인스턴스의 정지 시점 스냅샷 |
| `declare_binding_json`, `supply_json` | 인스턴스 하나를 선언하거나 보관된 토큰을 제공합니다 |
| `invoke_json` | 명시적 ABI로 크기가 제한된 호출을 설치합니다 |
| `read_memory`, `write_memory` | 호출자 소유의 크기가 제한된 버퍼이며, 종료된 실행은 쓰기를 거부합니다 |
| `lookup_symbol_json` | 매핑된 인스턴스의 게스트 주소를 반환합니다. 일치 항목이 없어도 성공입니다 |
| `command_json` | 명령 봉투 하나를 검증하고 같은 프리미티브를 통해 디스패치합니다 |

모든 연산 이름에는 `neverd_execution_` 접두사가 붙습니다. 호출 중에 입력은 빌려 쓰며, 오류와 JSON 결과는 `neverd_free_string`으로 해제하는 호출자 소유의 문자열입니다. 다른 동시 연산은 호출 중의 destroy를 포함해 busy를 반환하지만, `state_json`과 `request_pause`는 busy 가드를 거치지 않습니다. 모듈 API로 소스를 추가해도 게스트 인스턴스는 바뀌지 않고 CPU도 재개되지 않습니다. 버퍼 매퍼는 임포트, 재배치, 리베이스 요청이 없는 고정 링크 주소 이미지만 받으며, OS 재배치, 임포트, 모델 정책은 별도로 등록되는 어댑터의 몫입니다. CPU 에뮬레이션을 끄더라도 익스포트는 링크할 수 있고 실행이 비활성화되었다고 보고합니다([기능 비활성 빌드 안내](../testing.md#runtime-module-resources-and-persistent-buffers) 참조).

## 대화형 실행 CLI

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

CLI는 초기 정지 스냅샷이 담긴 `created` 레코드를 하나 내보낸 다음, stdin 한 줄마다 JSON 명령 하나를 읽습니다. `--modules`는 선택 사항입니다. 각 명령에는 비어 있지 않은 `id`와 `op` 필드가 필요하고, 응답에는 그 ID, `schema_version: 1`, `ok: true`, `result` 객체가 담깁니다. ID는 응답을 대응시키는 데만 쓰이며 리소스 요청의 토큰을 대신하지 않습니다. 연산이 실패하면 `ok: false`와 `error` 문자열을 내보내고 워크로드는 그대로 유지됩니다. CLI는 원본 바이트를 `neverd_execution_command_json`으로 전달하므로, 허용과 디스패치는 SDK만 담당합니다.

| `op` | 추가 필드 |
|---|---|
| `state`, `pause`, `resume`, `run`, `inspect`, `instances`, `modules`, `quit` | 없음 |
| `declare` | `binding`: 모듈 인스턴스 객체 하나 |
| `supply` | `supply`: 보관된 `token`과 `bindings` 배치 |
| `invoke` | `invocation`: 아래에서 설명하는 유한 호출 객체 |
| `read` | `address`, `size` |
| `write` | `address`, `bytes_hex` |
| `lookup` | `instance_id`, `symbol` |
| `module_add`, `module_revise` | `module`: 모듈 C API와 같은 소스 입력 |
| `module_debug` | `module_id`, `debug`: 명시적 동반 파일 서술자 |

앞선 응답을 받은 뒤에 다음 종속 명령을 보냅니다.

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

위 구성에서는 원시 Win64 함수가 두 인수를 더해 42를 반환합니다. `awaiting_resource` 이벤트가 오면 소스를 추가하거나 고치고, 그 이벤트의 정확한 토큰과 명시적 바인딩으로 `supply`를 보낸 다음 `run`을 한 번 더 보냅니다.

`run` 하나는 워커에서 실행되므로 `state`와 `pause`를 계속 쓸 수 있고, 그래서 응답이 순서 없이 도착할 수 있으니 ID로 맞춰야 합니다. `quit` 또는 EOF는 협력적 일시 정지를 요청하고 두 핸들을 해제하며, 암묵적 재개나 재시도는 없습니다. 종료 코드 0은 전송 세션이 성공했다는 뜻이므로 게스트의 결과는 `result.state`에서 읽습니다. 시작 또는 IO 오류는 종료 코드 1이고, 복구 가능한 명령 오류가 있으면 세션이 끝날 때 종료 코드 2가 됩니다.

## 공유 실행 JSON 프로토콜

C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) 코덱은 `NeverDEmulationWorkload`에 있으며 영속 C API와 CLI가 공유하는 프로토콜 경계이고, `executionRunOptionsFromJSON`은 제어 옵션만 디코딩합니다.

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

시간 정책은 `active_work` 또는 `absolute_deadline`이며, 디코딩해도 예산은 생성되거나 초기화되지 않습니다. `executionSupplyFromJSON`은 `token`과 `bindings`만 받으며, 토큰은 `owner`, `version`, `sequence`로 이루어집니다. `guestInvocationFromJSON`에는 명시적 진입점과 스칼라 ABI(`win64`, `linux_kernel_i386`, `linux_kernel_i386_cdecl`(모든 인수를 스택으로 전달), `sysv_amd64`, `aapcs64`)가 필요합니다. 비어 있는 `instance_id`는 절대 게스트 주소를 선택하고, 비어 있지 않으면 `entry`가 RVA가 되며, 버퍼 포인터는 `buffer`와 선택적 `offset`을 씁니다. 모든 입력은 최대 2 MiB이고, 알 수 없거나 중복된 필드, 소수, uint64 오버플로는 명시적으로 실패하며, 부호 없는 필드는 JSON 정수 또는 십진/`0x` 문자열을 받습니다. 인코더는 `schema_version: 1`을 반환하고 모든 uint64 값을 16진 문자열로 씁니다.

i386 커널에서는 게스트 주소와 인수 슬롯이 각각 32비트입니다. 64비트 정수를 전달하려면 `{"u64":"0x1234567800000001"}`을 사용합니다. 호출 객체에 `"return_u64":true`를 지정하면 반환값의 두 워드를 하나로 합칩니다. 두 워드를 함께 스택에 놓기 위해 건너뛴 레지스터도 64워드 제한에 포함됩니다.

## 영속 워크로드와 환경

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h)은 CPU 하나, `ExecutionSession`, 예산, 모듈 인스턴스 표, [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h)를 보유합니다. 환경은 정규 OS 객체와 단계 상태를 소유하고 CPU를 실행하는 것은 실행 객체뿐이므로, 환경은 훅을 교체하거나 다른 CPU 루프를 실행하거나 리소스 정지를 확인 응답해서는 안 됩니다. 실행 객체는 생성 시 단계 목록과 호출자의 `PauseStages`를 검증하고, `StageBoundary`는 선택된 경우에만 일시 정지합니다. 동기 수명 주기는 다음과 같습니다.

- `create`는 환경을 한 번 초기화하고 `Ready`를 반환합니다.
- `run`은 `Ready`를 요구하며 `Paused`, `AwaitingResource`, `Completed`, `Failed` 중 하나의 이벤트를 반환합니다.
- `resume`은 `Paused`를 `Ready`로 바꿉니다.
- `supply(token, bindings)` 또는 성공한 `resolve`는 게스트 명령어를 실행하지 않고 `AwaitingResource`를 `Ready`로 바꿉니다.
- `Completed`와 `Failed`는 재개, 제공, 게스트 메모리 변경을 거부합니다.

파일 준비가 실패하면 보류 중인 동작과 요청이 유지되므로, 입력을 고쳐도 이미 끝난 작업은 반복되지 않습니다. 복구에 성공하면 정지를 확인 응답하고 `ResumePC`에서 이어 가며, 잘못된 입력이나 토큰은 재시도를 위해 요청을 유지하고, 복구할 수 없는 실패와 소진된 예산은 실행을 종료시킵니다. `state`와 `requestPause`는 스레드 안전하고, 그 밖의 모든 호출은 호출자가 직렬화해야 합니다.

## 선택한 단계에서의 유한 게스트 호출

`ExecutionRun::invoke(GuestInvocationRequest)`는 선택한 단계에서 일시 정지된 동안 호출을 시작하고 명령어를 실행하지 않은 채 `Ready`를 반환하며, 이후에는 `run`, 리소스 제공, 사용자 일시 정지, `resume`이 호출을 진행시킵니다. 요청은 명시적인 `IntegerCallingConvention`, 절대 게스트 `Entry` 또는 `InstanceID`와 RVA, 스칼라 인수, 크기가 제한된 버퍼, 유한한 한도를 지정하며, 파일 주소나 ABI는 추측하지 않습니다. 환경의 `planInvocation`은 비공개이며 이미 매핑된 RAM 스택과 실행 가능한 반환 경계를 제공하고, `beginInvocation`은 중첩 프레임에 들어가며, 예약된 반환 지점에서 `finishInvocation`이 소유권을 복원합니다. 이후 실행 객체는 이유 `InvocationComplete`와 함께 `Paused`를 반환하며, 스칼라 반환값, 버퍼, 회계 정보를 담은 `GuestInvocationResult`가 딸려 옵니다. 설치 후 실패, 불균형한 반환, 소진된 한도, 게스트의 종단 결함은 이전 CPU 스냅샷으로 되돌리는 대신 워크로드를 종료시킵니다.

## 검증

`NEVERD_ENABLE_CPU_EMULATION=ON`과 `NEVERD_ENABLE_DRIVER_EMULATION=OFF`로 빌드하면 독립된 CPU 경계를 검증할 수 있습니다. `NeverDModuleTests`와 `NeverDModuleCAPITests`는 파일 리소스와 순수 C 경계를, `NeverDExecutionRunTests`, `NeverDExecutionRunJSONTests`, `NeverDExecutionCAPITests`는 재개, 유한 호출, 엄격한 JSON 허용을, `NeverDExecutionCAPIDisabledTests`와 `NeverDExecutionSDKDisabledTests`는 비활성 빌드를 다룹니다. 이 검사들은 OS 환경이나 Ring3 런타임을 보증하지 않습니다.

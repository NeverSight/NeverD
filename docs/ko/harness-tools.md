**언어**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← 문서 색인](README.md)

# Harness 도구 센터와 MCP 게이트웨이

> [영어 원문](../harness-tools.md)

프로그램은 Harness에 한 번만 등록합니다. 각 외부 CLI에는 모든 서버의 설정을 복사하는 대신 게이트웨이 항목 하나만 추가하면 됩니다. **설정은 공유하지만 실행 중인 프로세스와 요청 ID는 공유하지 않습니다.** Qt 창을 계속 열어 둘 필요도 없습니다.

## 도구 제공자 등록

`neverd-harness-gui`에서 **작업 공간 설정 → 일반 → 도구 센터**를 열거나 `--show-tool-center` 옵션으로 시작합니다. 로컬 실행 파일을 선택하고 셸 따옴표 없이 한 칸에 인수 하나씩 입력합니다. 프로세스 플러그인은 매니페스트와 [도구 카탈로그](tools-layer.md)를 선택합니다. 등록 시 패키지를 설치하거나 프로젝트를 검색하지 않습니다.

새 제공자는 기본적으로 활성화되지만 양쪽 모두 사용 권한이 없습니다. **NeverD Harness**(`agent`)와 **외부 클라이언트**(`external`) 중 하나 또는 둘 다 선택하면 즉시 저장됩니다. 아래 예에서는 문서 서버를 양쪽에 허용하고 계산 플러그인은 Harness에만 허용합니다. 경로는 실제 값으로 바꾸세요.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

제공자와 권한은 Harness 데이터 디렉터리의 `tools.json`에 저장됩니다. 플러그인 자체 카탈로그와는 다른 파일입니다. 별도 설정을 사용하려면 창, 관리 CLI, 게이트웨이에 같은 `--data-dir`를 지정합니다. 권한은 제공자 전체에 적용되며 같은 디렉터리를 쓰는 모든 외부 클라이언트가 외부 권한을 공유합니다.

## 외부 클라이언트 연결

도구 센터에서 **외부 클라이언트 연결**을 엽니다. 각 행은 사용자 설정 파일 경로와 등록 상태를 표시하며 실제 연결을 테스트하지 않습니다. 외부에서 설정을 변경한 경우 **새로 고침**으로 다시 확인하세요.

원하는 클라이언트 옆의 **연결**을 클릭한 다음 해당 클라이언트를 다시 시작하세요. 사용자 설정에 `neverd` 게이트웨이 하나만 등록하며 CLI를 설치하거나 도구를 시작하거나 호출을 승인하지 않습니다. 예를 들어 `codex exec`에서는 여전히 승인이 필요할 수 있습니다.

- Codex CLI: `~/.codex/config.toml` 또는 `$CODEX_HOME/config.toml`에 등록합니다. `codex mcp get neverd`로 확인하세요.
- Claude Code: `~/.claude.json` 또는 `$CLAUDE_CONFIG_DIR/.claude.json`에 등록하며 프로젝트의 `.mcp.json`은 변경하지 않습니다. `claude mcp get neverd`로 확인하세요.

다른 클라이언트의 기본 사용자 설정 파일:

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

연결, 연결 테스트, 연결 해제는 해당 행에 표시된 경로를 사용합니다. 경로가 바뀌면 새로 고침 후 다시 확인하세요. OpenCode의 `opencode.json`과 `opencode.jsonc`가 모두 있으면 자동으로 선택하지 않습니다. `OPENCODE_CONFIG`에 사용할 파일의 절대 경로를 지정하세요.

Qt와 클라이언트에서 같은 환경 변수를 사용하세요. 도구 센터는 잘못된 설정 파일(비어 있거나 주석이 있는 JSON 포함), 심볼릭 링크로 연결된 파일이나 디렉터리, 하드 링크가 여러 개인 파일을 수정하지 않습니다. 다시 연결해도 비활성화된 도구와 승인 규칙은 유지됩니다. `neverd`가 다른 대상을 가리키면 게이트웨이를 다른 이름으로 직접 추가하세요.

**연결 해제**는 도구 센터에서 등록한 후 변경되지 않은 게이트웨이에만 표시됩니다. Harness는 파일을 다시 읽고 `NEVERD_HARNESS_REGISTRATION` 표시, 명령, 데이터 디렉터리를 확인한 뒤 해당 게이트웨이만 제거합니다. 다른 클라이언트, 다른 서버, 도구 권한은 유지됩니다. 해당 클라이언트를 다시 시작하세요.

수동으로 또는 이전 버전에서 등록해 표시가 없는 항목은 같은 게이트웨이를 가리켜도 관리 대상이 아닙니다. 사용자 지정 항목, 비활성화된 항목, 이름이 충돌하는 항목도 보호됩니다. 대상 항목을 확인하고 직접 제거하기로 한 경우에만 `codex mcp remove neverd` 또는 `claude mcp remove --scope user neverd`를 실행하세요.

### 백업 기록 및 복원 미리 보기

**연결**, **연결 해제**, **복원**으로 파일을 변경하기 전에 Harness는 파일 전체를 저장하거나 파일이 없었다고 기록합니다. 기본적으로 등록 대상별로 최근 10개 버전을 Harness 데이터 디렉터리의 `client-backups`에 보관하며 이전 단일 백업도 읽을 수 있습니다. 백업에 실패하면 쓰기를 중단합니다. 새로 고침, 미리 보기, 연결 테스트, 실제 변경이 없는 작업은 기록을 추가하지 않습니다.

클라이언트 옆의 **백업 기록**을 열고 최신순으로 표시된 시간과 작업을 보고 버전을 선택하세요. 각 버전은 해당 작업 **직전**의 상태입니다. 추가(`+`)하거나 제거(`-`)할 `neverd` 항목을 확인한 뒤 **복원**을 누르고 클라이언트를 다시 시작하세요. 미리 보기에는 다른 설정과 환경 변수가 표시되지 않습니다. 나중에 추가한 서버와 변경한 설정은 유지됩니다. 복원을 취소하려면 ‘복원 전’을 선택하세요.

미리 보기 후 파일이 변경되면 새로 고침하고 다시 확인하세요. 이미 일치하거나 항목이 보호되었거나 파일을 직접 삭제했거나 백업이 유효하지 않으면 쓰지 않습니다. 마지막 변경을 취소하고 파일이 그대로인 경우에만 원래 바이트를 복원하거나 도구 센터에서 만든 파일을 삭제합니다.

**백업 기록**에서 **보관할 백업 수**를 1–50개로 설정하고 **저장**을 누르세요. 한도를 낮춰 이전 버전을 삭제해야 한다면 삭제할 개수를 확인한 후 승인하세요. **이 버전 삭제…**는 마지막 백업이라도 선택한 한 개만 삭제합니다. **이전 백업 정리…**는 한도를 변경하지 않고 최신 백업만 남깁니다. 삭제는 취소할 수 없습니다. 해당 등록 대상의 백업만 관리하며 현재 설정이나 다른 클라이언트에는 영향을 주지 않습니다. 목록이 바뀌면 다시 확인하세요.

**백업은 비공개로 보관하세요.** 설정에 인증 정보가 포함될 수 있습니다. Base64는 암호화가 아닙니다. 백업을 업로드하거나 현재 설정 전체에 덮어쓰지 마세요.

### 백업 개요

**외부 클라이언트 연결 → 백업 개요**에서 현재 등록 대상별 백업 수, 최근 백업 시각(현지 시간), 한도와 사용 공간을 확인하세요. 합계에는 색인과 색인에 등록된 보관 파일만 포함하며, 관련 없는 파일과 사용할 수 없는 항목은 제외합니다. 백업이 없어도 보관 정책에 약간의 공간이 필요할 수 있습니다.

클라이언트를 선택하거나 **모두 선택**을 누르세요. **한도 설정…**으로 첫 백업 전에도 1–50개를 일괄 설정할 수 있습니다. **이전 백업 정리…**는 한도를 바꾸지 않고 각 클라이언트의 최신 백업 하나만 남깁니다. 보관 및 삭제 개수와 예상 확보 공간을 검토하고 **변경 사항 적용**을 누르세요. 취소하면 쓰지 않습니다. 확인할 때 선택 항목을 다시 검사하므로 기록이 바뀌었다면 새로 고친 후 다시 미리 보세요. 삭제는 취소할 수 없으며 클라이언트 설정은 변경되지 않습니다.

**여러 클라이언트 복원.** 클라이언트를 선택하고 각각 버전을 지정하세요(기본값은 최신 버전). **복원 미리 보기…**에서 `neverd` 항목의 추가 및 삭제를 한 번에 확인할 수 있습니다. 백업이 없는 클라이언트는 제외됩니다. 선택을 바꾸려면 **취소**를 누르세요. **복원**을 누르면 각 항목을 다시 확인합니다. 충돌하거나 이미 일치하는 항목, 미리 보기 이후 설정 파일이나 백업이 바뀐 항목은 건너뛰고 나머지는 계속 복원합니다. 쓰기 전에 **복원 전** 버전을 저장하며 나중에 변경한 다른 설정은 유지합니다. 결과를 확인한 후 복원된 클라이언트만 다시 시작하세요.

**일괄 복원 취소.** **복원 기록**에서 시간과 클라이언트를 보고 작업을 선택한 뒤 **실행 취소 미리 보기…**에서 `neverd`의 역방향 변경 사항을 함께 확인하세요. **일괄 복원 취소**는 당시 복원에 성공했고 아직 취소하지 않은 항목만 처리합니다. 충돌, 백업 누락, 이후 게이트웨이 작업 또는 미리 보기 후 파일 변경이 있으면 해당 항목만 건너뜁니다. 다른 서버와 나중에 수정한 설정은 유지됩니다. 충돌을 해결한 후 같은 작업을 다시 미리 보면 남은 항목을 재시도할 수 있습니다. 변경된 클라이언트만 다시 시작하세요.

기록에는 실제 변경이 있었던 최근 50개 작업이 최신순으로 표시됩니다. 설정 내용은 저장하지 않고 결과만 기록합니다. 백업을 삭제하면 취소하지 못할 수 있습니다. 이 기능이 도입되기 전의 복원은 각 클라이언트의 **백업 기록**에서 확인하세요.

**선택적 실행 취소 및 중단 복구.** 미리 보기 전에 그대로 둘 클라이언트의 선택을 해제하세요. 복원에 성공하고 아직 취소하지 않은 항목만 선택할 수 있습니다. 복원이나 실행 취소가 중단되면 Harness를 다시 시작하고 복원 기록을 확인하세요. 최근 50개 작업에 중단된 작업도 포함될 수 있습니다. 대기 중인 기록과 설정 및 백업을 대조하며 클라이언트 변경을 다시 실행하지 않습니다. 미확인 항목은 직접 확인하세요. 실행되지 않은 항목은 건너뜁니다.

**백업 암호화…** 는 선택 사항입니다. 확인하면 현재 프로필의 기존 백업과 이 Harness 데이터 디렉터리에서 만들 모든 백업을 암호화합니다. 활성화하기 전까지 기존 백업은 그대로 읽을 수 있습니다. 실제 설정, 작업 기록, 다른 프로필의 이전 백업은 제외됩니다. 시스템 자격 증명과 `client-backups/protection` 파일 중 하나라도 잃으면 백업을 읽지 못할 수 있습니다. 잠겼다면 자격 증명 저장소를 잠금 해제하고 새로 고치세요. 변환이 중단되면 일부 파일이 평문으로 남을 수 있으므로 **암호화 확인…** 으로 마무리하세요. 키를 사용할 수 없으면 평문으로 저장하지 않고 쓰기를 중지합니다.

암호화를 켜면 백업 개요에서 **키 및 이전** 을 열 수 있습니다.

- **복구 키 만들기**: 접근 권한이 있을 때 새 `.ndkey` 파일을 Harness 데이터 디렉터리 밖에 저장하고 백업과 분리해 안전하게 보관하세요. 둘 다 가진 사람은 백업을 읽을 수 있습니다. 시스템 자격 증명을 잃어버렸다면 보호 파일을 그대로 두고 해당 키로 **액세스 복구** 를 선택하세요. 미리 만들어 두지 않았다면 자격 증명을 잃은 뒤에 복호화 키를 발급할 수 없습니다. Windows에서는 `D:\Offline keys\recovery.ndkey` 같은 로컬 경로를 직접 입력할 수 있습니다. 새 파일 이름을 사용하고 경로에 `..`을 넣지 마세요.
- **암호화 키 교체**: 보호된 기록을 다시 암호화하고 새 복구 파일을 만듭니다. 중단되면 새 파일을 보관하고 **키 교체 재개** 를 선택하세요. 이전에 내보낸 백업에는 당시의 키가 필요합니다.
- **암호화된 백업 내보내기**: 현재 프로필용 `client-backups` 폴더를 새로 만듭니다. 전체 폴더와 키를 따로 전송하세요. 새 기기에서 암호화를 켜고 **다른 기기에서 가져오기** 를 선택한 다음 미리 보기를 확인하세요. 기존 기록은 건너뜁니다. 가져온 기록만 로컬 키로 다시 암호화하며 설정은 바꾸지 않습니다. 복원은 별도로 미리 보고 확인하세요. 로컬 경로로 관리 대상 `neverd` 항목만 추가하거나 삭제하며 충돌은 건너뜁니다.

**운영체제 간 이전.** Harness는 macOS 키체인, Windows DPAPI 또는 Linux Secret Service를 사용합니다. macOS에서 클라이언트 프로필 경로를 바꿀 때 계정의 `HOME` 값은 그대로 두세요. Linux에서는 현재 데스크톱 세션의 Secret Service를 시작하고 잠금을 해제하세요. Windows에서 `credentials` 디렉터리를 다른 계정으로 복사해도 복호화 권한은 이전되지 않습니다. 어느 방향으로 옮기든 시스템 자격 증명 대신 암호화된 내보내기 폴더와 해당 `.ndkey` 파일을 사용하세요. 대상 기기에 복구 키가 없다면 가져온 후 별도로 만드세요. 복원을 확인할 때까지 원본을 보관하세요.

**GUI 복원 확인.** 원본 기기의 `.ndkey`는 해당 내보내기 파일을 열 때 쓰며, 대상 기기의 로컬 기록은 열 수 없습니다. 개인 설정을 건드리지 않고 확인하려면 `gh workflow run harness-native-backups.yml --ref dev`를 실행하세요. 세 운영체제에서 임시 프로필로 `neverd-harness-gui`를 조작하여 백업을 만들고 키를 교체한 다음 시스템 자격 증명을 잃은 상태에서 다시 시작해 접근 권한을 복구합니다. 여섯 가지 전송 방향 모두에서 가져오기가 기존 설정을 바꾸지 않는지 확인한 뒤 별도로 복원 내용을 미리 보고 확정합니다.

**시스템 파일 선택기.** ‘키 및 이전’에서 새 `.ndkey` 파일의 저장 위치를 지정하거나 기존 키 파일을 엽니다. 내보낼 때는 상위 폴더를, 가져올 때는 `client-backups` 폴더 자체를 선택하세요. 테스트는 입력란에 반영된 경로가 정확한지, 선택기를 다시 열고 취소해도 이전 선택이 유지되는지 확인합니다. macOS의 AppKit, Windows의 공용 항목 대화 상자 또는 Linux의 GTK 3를 사용해야 합니다. Qt Quick 대체 창으로는 테스트를 통과할 수 없습니다.

**작업이 차단되면** 백업에 맞는 키인지 확인하세요. 키를 저장할 때는 사용하지 않은 파일 이름을, 내보낼 때는 `client-backups`가 없고 쓰기 권한이 있는 폴더를 선택하세요. GUI 테스트에서는 한자, 공백, `#`, 문자열 `%23`이 포함된 파일 이름과 300자가 넘는 내보내기 경로를 사용합니다. 잘못된 키를 선택해도 기록이 잠긴 상태로 유지되고, 이름이 중복되거나 쓰기 권한이 없어도 기존 파일, 백업 기록과 클라이언트 설정이 바뀌지 않는지 확인합니다.

### 연결 테스트

현재 게이트웨이와 일치하는 행에서 **연결 테스트**를 클릭하세요. Harness는 새 게이트웨이를 시작하고 MCP 핸드셰이크 후 `tools/list`를 읽어 공개 이름과 유형(MCP 서버 또는 프로세스 플러그인)을 표시합니다. 외부 액세스가 허용된 활성 소스만 사용하며 모델 프롬프트나 `tools/call`을 보내지 않습니다.

도구 이름을 확인한 주체가 클라이언트인지, 클라이언트의 MCP 모듈인지, 게이트웨이뿐인지 구분해 표시합니다. Harness는 `PATH`에서 클라이언트를 찾아 이 게이트웨이만 포함한 임시 설정으로 테스트합니다. 패키지를 설치하거나 인증 정보를 복사하지 않습니다.

- **Codex CLI, Claude Code, Grok Build, Cursor, GitHub Copilot CLI, Qwen Code**는 도구 이름을 직접 반환합니다. Copilot은 오프라인 세션을 사용하며 Qwen은 로컬 `/about` 명령의 초기화 이벤트를 읽습니다.
- **OpenCode**는 준비된 도구 정의를 이름만 반환하는 임시 로컬 공급자에게 전달합니다. 이름을 가져오지 못하면 `mcp list`로 연결을 확인합니다.
- **OMP(Oh My Pi)**는 공식 MCP 모듈을 사용합니다. `PATH`에 `bun`과 `omp`가 있어야 하며, `omp`는 설치된 `@oh-my-pi/pi-coding-agent` 패키지를 가리켜야 합니다. 모듈이 없는 독립 실행 파일만 있으면 게이트웨이 결과만 표시합니다.
- **Gemini CLI**는 Node.js와 CLI 옆에 설치된 `@google/gemini-cli-core`를 사용합니다. 모듈이 없으면 `mcp list`로 연결만 확인합니다.
- **VS Code**는 별도 프로필과 확장 디렉터리를 사용하는 임시 창을 엽니다. Harness는 `neverd`만 시작하고 `vscode.lm.tools`가 공개한 이름을 읽습니다. 호환되는 데스크톱 버전(`PATH`의 `code` 또는 macOS 기본 위치의 앱)이 필요합니다. 포터블 버전도 별도의 임시 프로필을 사용합니다.
- **Kiro, Windsurf(Cascade), Claude Desktop**에서는 평소 사용하는 클라이언트에서 `neverd`를 새로 고치거나 클라이언트를 다시 시작한 후 연결을 유지한 채 다시 테스트하세요. 도구 센터에서 등록한 연결이 현재 활성 상태이고 동일한 `tools/list`를 요청했는지 확인합니다. VS Code에서 목록을 가져올 수 없을 때도 같은 방식으로 확인합니다. 로그인 정보를 읽거나 복사하지 않습니다. 이는 게이트웨이가 보낸 목록이지 클라이언트가 필터링하거나 승인한 결과가 아닙니다. 일치하는 연결이 없으면 게이트웨이 결과만 표시합니다.

**데스크톱 클라이언트에서 도구 이름을 확인하세요.** 필요하면 해당 클라이언트에서 로그인합니다. Kiro의 MCP 서버 패널, Windsurf의 Cascade MCP 설정 또는 Claude Desktop의 커넥터 메뉴에서 `neverd`를 펼치고 도구 센터에 표시된 이름과 클라이언트의 활성화 상태를 비교하세요. 예를 들어 Harness에 `lab__stamp`와 `math__square`가 있어도 후자가 비활성화되어 있다면 `lab__stamp`만 포함합니다. 연결 상태나 개수만 보이면 이름은 미확인 상태입니다. 목록을 맞추기 위해 권한을 변경하지 마세요.

임시 테스트는 **앱을 시작하기 전에** 클라이언트 설정을 백업하고 별도 프로필을 사용하며 실제 사용되는 디렉터리를 확인하세요. macOS에서는 `HOME`만 변경해도 Claude Desktop이 격리되지는 않습니다. 로그인 전에도 앱이 시작되면서 환경설정을 다시 쓸 수 있습니다.

클라이언트 확인이 불가능하거나 실패하면 게이트웨이 결과임을 표시합니다. 연결에 성공했지만 목록이 비어 있다면 외부 액세스 권한을 확인하고 다시 테스트하세요. 실제 세션에는 프로젝트 정책 및 승인 절차가 계속 적용됩니다.

### 수동 설정

**외부 클라이언트 연결 → 구성 복사**를 선택합니다. 생성된 설정에는 실제 CLI 경로와 데이터 디렉터리가 들어 있습니다. `mcpServers` 형식에서 기본 데이터 디렉터리를 사용할 때의 예입니다.

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

다른 형식에서도 실행 파일과 인수 배열은 같습니다. `serve --stdio`는 데스크톱 전용 내부 프로토콜입니다. [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp)는 MCP 도구만 제공하며 대화, 프로젝트 작업, 모델 인증 정보, 연결된 워크벤치 세션을 노출하지 않습니다. 리소스, 프롬프트, HTTP도 중계하지 않습니다.

## 도구 호출 경로

```text
neverd-harness-gui ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. 창은 기존 연결을 통해 [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml)를 호출합니다. CLI와 공통으로 쓰는 [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp)와 [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp)가 설정을 검증하고 원자적으로 저장합니다. 목록 조회는 프로그램을 시작하지도, 인수를 표시하지도 않습니다.

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp)는 활성화되고 권한이 있는 제공자를 골라 해당 사용자의 [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp)에 등록합니다. [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp)는 모델 단계별로 또는 게이트웨이 연결별로 정확한 등록 항목을 고정합니다. `docs` 서버의 `search`는 `docs__search`로 표시됩니다. 길거나 지원되지 않는 문자가 포함된 이름에는 해시 접미사가 붙으므로 목록에 나온 이름을 사용하세요.

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp)는 프로세스를 초기화하고 `tools/list` 페이지를 모두 읽은 뒤 입력 스키마를 유지한 채 `tools/call`을 전달합니다. 인수 검증은 제공자가 담당합니다. 파괴적이거나 읽기 전용이 아니라고 명시한 도구는 제외합니다. 별도의 ND 어댑터 [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp)은 파일 동일성 확인과 리소스 읽기를 계속 담당합니다.

4. [프로세스 플러그인](plugin-host.md)은 [`installProcessTools`](../../lib/tools/ProcessTools.cpp)가 [`ProcessActions`](../../lib/plugin/ProcessActions.cpp)를 통해 작업을 연결합니다. 독립 실행이 가능한 헤드리스 `read` 작업 중 `context: "none"`이고 호스트 서비스가 필요 없는 것만 허용됩니다. 반환값 9는 `{"data":9}`로 감쌉니다. 취소는 NPH가 처리하며 연결을 닫으면 해당 클라이언트의 제공자만 종료합니다.

## 권한과 문제 해결

**주석만 믿지 말고 신뢰할 수 있는 실행 파일에만 권한을 부여하세요.** 프로그램은 샌드박스 밖에서 현재 사용자 권한으로 실행됩니다. 주석이 없는 MCP 도구도 사용 가능할 수 있습니다. 인수는 로컬에 저장되므로 비밀 정보를 넣지 마세요. 결과는 모델 입력과 대화 기록에 포함될 수 있습니다.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **도구가 보이지 않음:** 데이터 디렉터리, 활성화 상태, 권한을 확인하세요. 추가하거나 권한을 부여한 뒤에는 Harness에서 새 작업을 시작하거나 다시 연결합니다. 권한 취소, 비활성화, 등록 항목 변경 후에는 이전 목록에 이름이 남아 있어도 재검사 시 후속 호출이 차단됩니다. 이미 시작된 작업이 되돌려지지는 않습니다.

- **초기화 실패:** `doctor`는 로컬 파일과 카탈로그 헤더만 확인하며 실제 연결을 시도하지 않습니다. 해당 제공자를 수정하거나 비활성화하고 다시 시도하세요. `remove`는 등록 항목만 지우고 파일은 남깁니다.

- **회귀 검사:** 테스트를 활성화해 CLI와 테스트 프로그램을 빌드한 뒤 프로토콜, 제공자, 작업 공간을 로컬에서 확인합니다. 유료 모델은 필요하지 않습니다.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

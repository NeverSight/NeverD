**语言**：[English](../harness-tools.md) | [简体中文](harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← 文档索引](README.md)

# Harness 工具中心与 MCP 网关

> [英文原文](../harness-tools.md)

把本地 MCP 服务器和进程插件统一登记在 Harness 中。每个外部 CLI 只需配置一个网关入口，不用逐个配置工具。**共享的是配置，不是进程或请求 ID。** 使用网关时不需要一直打开 Qt 窗口。

## 添加工具来源

在 `neverd-harness-gui` 中打开**工作区设置 → 常规 → 工具中心**，或用 `--show-tool-center` 直接进入。选择本地可执行文件，每个参数单独填一项，不加 shell 引号。进程插件需要选择清单和[工具目录](tools-layer.md)。登记时不会安装软件包，也不会扫描项目。

新增来源默认启用，但 Harness 和外部客户端都还没有使用权限。按需勾选 **NeverD Harness**（`agent`）、**外部客户端**（`external`）或两者，修改立即保存。请将下例中的路径换成本机实际路径。这里让双方都能使用文档服务器，但只允许 Harness 使用数学插件：

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

Harness 数据目录下的 `tools.json` 保存来源与授权，不是插件自己的工具目录。若需要隔离配置，请给桌面程序、管理命令和网关指定相同的 `--data-dir`。授权以来源为单位；使用同一数据目录的外部客户端共享外部授权。

## 连接外部客户端

在工具中心打开**连接外部客户端**。每行显示对应客户端的用户配置路径和注册状态，不检测实时连接。若在外部修改过配置，点击**刷新**重新检查。

在目标客户端旁点击**接入**，然后重启对应客户端。此操作只为当前用户登记一个 `neverd` 网关，不安装 CLI、不启动工具，也不代替客户端批准调用。例如，`codex exec` 仍可能要求单独审批。

- Codex CLI：写入 `~/.codex/config.toml`（或 `$CODEX_HOME/config.toml`），用 `codex mcp get neverd` 检查。
- Claude Code：写入 `~/.claude.json`（或 `$CLAUDE_CONFIG_DIR/.claude.json`），不修改项目的 `.mcp.json`。用 `claude mcp get neverd` 检查。

其他客户端的默认用户配置文件：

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

接入、测试连接和断开都以该行显示的路径为准。路径有变时，先刷新再核对。如果 OpenCode 的 `opencode.json` 和 `opencode.jsonc` 同时存在，工具中心不会自行选择。请用 `OPENCODE_CONFIG` 指定目标文件的绝对路径。

请确保 Qt 和客户端使用相同的环境变量。工具中心不会改写无效配置（包括空的 JSON 文件和带注释的 JSON）、符号链接指向的文件或目录，也不会拆开硬链接。重复接入会保留已禁用的工具和审批规则。如果 `neverd` 已指向别处，请另取名称手动添加网关。

只有工具中心登记且未被改动的网关才会显示**断开**。点击后，Harness 会重新读取文件，核对 `NEVERD_HARNESS_REGISTRATION` 标记、命令和数据目录，只移除该客户端的网关。另一个客户端、其他服务器和工具授权不变。请重启刚断开的客户端。

手动添加或旧版登记的条目没有标记，即使指向同一网关也会显示为“已注册 · 非托管”。自定义、已禁用或同名冲突的条目也不会自动删除。只有在核实具体条目并决定手动移除后，才使用 `codex mcp remove neverd` 或 `claude mcp remove --scope user neverd`。

### 备份历史与恢复预览

**接入**、**断开**或**恢复**需要写入时，Harness 会先备份整个配置文件，原来没有文件则记录为“不存在”。每个注册目标在 Harness 数据目录的 `client-backups` 下默认保留最近 10 个版本，兼容旧版的单份备份。备份失败就不写入。刷新、预览、测试连接和没有实际变更的操作都不会产生新版本。

点击客户端旁的**备份历史**，按时间和操作选择版本，最近的排在最前。每个版本记录的是该操作**之前**的状态。例如，选择“断开前”可以重新接入。核对预览中将添加（`+`）或移除（`-`）的 `neverd` 条目，再点击**恢复**并重启客户端。预览不展示其他配置或环境变量。后来添加的服务器和修改的偏好设置都会保留。想撤销恢复，可选“恢复前”。

预览后文件又有变化，请刷新并重新核对。如果网关状态已一致、条目受保护、文件被手动删除或备份无效，就不会写入。只有撤销最近一次操作且文件未被改动时，才会逐字节还原原文件，或删除工具中心当时新建的文件。

在**备份历史**中将**保留份数**设为 1–50，点击**保存**。如果降低上限需要删除旧版本，先核对待删除的份数，再确认。**删除此版本…**只删除选中的备份，包括最后一份。**清理旧备份…**只保留最新一份，不改变保留上限。删除不可撤销。这些操作只管理当前注册目标的备份，不改客户端配置，也不影响其他客户端。若列表已变化，请重新核对。

**请妥善保管备份。** 配置可能包含凭据，Base64 编码不是加密。不要上传备份，也不要用它整份覆盖当前配置。

### 备份总览

打开**连接外部客户端 → 备份总览**，即可查看每个客户端当前注册目标的备份份数、最近备份时间（本地时间）、保留上限和占用空间。汇总按索引及其列出的归档文件大小计算，不计入无关文件和不可用的注册目标。即使备份为零，保留策略也可能占用少量空间。

勾选客户端或点击**全选**。**设置上限…**可批量设置 1–50 份，首次备份前也能设置。**清理旧备份…**为每个所选客户端保留最新一份，不改上限。先预览每项保留和删除的份数、预计释放的空间，再点**确认应用**。取消不会写入。确认时会重新核对所选目标；若历史有变化，请刷新后重新预览。删除不可撤销，客户端配置保持不变。

**批量恢复。** 勾选客户端，分别选择历史版本（默认最新），点击**预览恢复…**，统一核对每个 `neverd` 条目的增删。没有备份的客户端不参与。取消可返回调整选择。点击**恢复**后逐项复核：存在冲突、状态已一致，或预览后配置文件或备份又有变化的都会跳过，不影响其他客户端。每次写入前会保存“恢复前”版本，后来改动的其他设置会保留。请核对结果，只重启恢复成功的客户端。

**撤销批量恢复。** 打开**恢复记录**，按时间和客户端选择批次，点击**预览撤销…**，统一核对 `neverd` 条目的反向差异。点击**撤销此批次**只会处理当时恢复成功、尚未撤销的客户端。遇到冲突、备份缺失、后来又操作过网关或预览后文件变化时，跳过该项，继续处理其他客户端。后来添加的服务器和修改的偏好设置都会保留。解决冲突后，可再次预览同一批次，重试剩余项。只需重启本次撤销成功的客户端。

恢复记录按时间倒序保留最近 50 个实际产生变更的批次，只记录操作结果等信息，不存配置内容。删除备份可能导致相应操作无法撤销。此功能上线前的恢复没有批次记录，请使用单个客户端的**备份历史**。

**选择性撤销与中断恢复。** 预览前，取消勾选不想撤销的客户端。只有当时恢复成功且尚未撤销的项可以勾选。恢复或撤销中断后，重启 Harness 并打开**恢复记录**。最近 50 个批次也可能包含中断的操作。Harness 会对照待处理记录核实配置和备份，不会重新执行客户端写入。请手动核对“结果未确认”的项；未执行的项会跳过。

**加密备份…** 需要主动开启。确认后会加密当前配置的已有备份，以及此 Harness 数据目录今后的所有新备份。未开启时旧备份仍可直接读取。客户端配置、操作记录及其他配置的历史备份不在加密范围内。请保管好系统凭据和 `client-backups/protection` 文件，丢失任一项都可能导致备份无法读取。若备份锁定，请解锁系统凭据存储后刷新。若转换中断，部分文件可能仍为明文，点击**验证加密…**可继续。密钥不可用时停止写入，不会退回明文备份。

启用加密后，打开**备份总览 → 密钥与迁移**。

- **创建恢复密钥**：趁还能访问备份时，将新的 `.ndkey` 文件保存在 Harness 数据目录外，妥善保密并与备份分开存放。同时拿到两者就能读取备份。若系统钥匙串丢失，保留完整的保护文件并用对应密钥**恢复访问**。未事先创建恢复密钥，丢失系统凭据后无法补办解密。Windows 支持直接输入 `D:\Offline keys\recovery.ndkey` 这样的本地路径。请使用未占用的文件名，路径中不要含 `..`。
- **轮换加密密钥**：重新加密受保护的历史版本，生成新的恢复文件。若中断，请保留新密钥并选择**继续轮换**。以前的导出仍需当时的密钥。
- **导出加密备份**：为当前配置新建 `client-backups` 文件夹。请将整个文件夹与密钥分开传输。新电脑先启用加密，再选择**从其他设备导入**并预览。已有历史的客户端会跳过。导入只用本机密钥重新加密历史版本，不改客户端配置。恢复时另行预览并确认，只按本机路径增删受管的 `neverd` 条目，遇到冲突会跳过。

**跨系统迁移。** Harness 使用 macOS 钥匙串、Windows DPAPI 或 Linux Secret Service。在 macOS 上更换客户端配置目录时，请保留系统账户原有的 `HOME`。在 Linux 上请确认当前桌面会话的 Secret Service 已启动并解锁。在 Windows 上，复制 `credentials` 目录不能把解密权限转给另一个账户。无论迁移方向，都请使用加密导出和对应的 `.ndkey`，不要搬运系统凭据。导入后，若目标端还没有恢复密钥，请单独创建一份。确认能恢复后再处理源备份。

**验证 GUI 恢复流程。** 源设备的 `.ndkey` 只能解锁对应的导出包，不能解锁目标设备的本地历史。想验证流程而不动自己的配置，可运行 `gh workflow run harness-native-backups.yml --ref dev`。工作流在三个系统上用临时配置操作 `neverd-harness-gui`，创建备份、轮换密钥，在系统凭据丢失后重启并恢复访问。六个跨系统方向都会先检查导入未改动现有配置，再单独预览并确认恢复。

**系统原生选择器。** 在“密钥与迁移”中，点击“选择密钥文件…”可指定新 `.ndkey` 的保存位置，或打开已有密钥。点击“选择文件夹…”时，导出要选父目录，导入要选 `client-backups` 目录本身。工作流核对回填的路径，并检查重新打开选择器后取消是否保留上次选择。测试要求使用 macOS 的 AppKit、Windows 的通用项对话框或 Linux 的 GTK 3；回退到 Qt Quick 选择器不算通过。

**系统询问是否替换密钥文件时**，点“取消”回到保存窗口，换一个未占用的文件名。即使点了“替换”，选择器也只会返回路径。无论是创建恢复密钥还是轮换加密密钥，点击“应用更改”时 Harness 都会拒绝覆盖，原密钥保持不变。

**操作被阻止时。** 请确认密钥与备份匹配。保存密钥要用未占用的文件名，导出要选可写且尚无 `client-backups` 的目录。GUI 测试使用包含中文、空格、`#` 和字面值 `%23` 的文件名，以及超过 300 个字符的导出路径。测试会确认选错密钥后历史仍锁定，文件重名或目录不可写时，已有文件、备份历史和客户端配置均保持不变。

### 测试连接

在与当前网关匹配的客户端旁点击**测试连接**。Harness 会启动新的网关，完成 MCP 握手并读取 `tools/list`，逐项显示公开工具名及其来源类型（MCP 服务器或进程插件）。仅加载已启用且允许外部访问的来源，不发送模型提示词，也不发起 `tools/call`。

结果会注明工具名是由客户端、客户端的 MCP 模块还是仅由网关确认。Harness 从 `PATH` 查找客户端，在只包含这个网关的临时配置中测试，不安装软件包，也不复制你的凭据。

- **Codex CLI、Claude Code、Grok Build、Cursor、GitHub Copilot CLI 和 Qwen Code** 直接返回工具名。Copilot 使用离线会话，Qwen 读取本地 `/about` 命令的初始化事件。
- **OpenCode** 把准备好的工具清单交给临时的本地适配器，适配器只返回工具名。未取得名称时，改用 `mcp list` 确认连接。
- **OMP（Oh My Pi）** 使用官方 MCP 模块。请确保 `PATH` 中有 `bun` 和 `omp`，且 `omp` 指向已安装的 `@oh-my-pi/pi-coding-agent` 包。只有独立可执行文件而没有模块时，仅显示网关结果。
- **Gemini CLI** 使用 Node.js 和与 CLI 安装在一起的 `@google/gemini-cli-core`。缺少模块时，`mcp list` 只验证连接，不确认工具名。
- **VS Code** 会打开临时窗口，使用独立的配置和扩展目录。Harness 只启动 `neverd`，读取 `vscode.lm.tools` 实际公布的工具名。需要兼容的桌面版（`PATH` 上的 `code` 或 macOS 默认位置的应用）。便携版也会使用独立的临时配置。
- **Kiro、Windsurf（Cascade）和 Claude Desktop**：在你平时使用的客户端里刷新 `neverd` 或重启客户端，保持连接后重新测试。对于工具中心注册的网关，Harness 会检查是否有仍在线的连接请求过与当前一致的 `tools/list`，VS Code 无法枚举时也会这样检查。无需读取或复制登录信息。这只能确认网关发出的清单，**不代表**客户端筛选或批准后的工具列表。没有匹配的连接时，仅显示网关结果。

**在桌面客户端核对工具名。** 如需登录，直接在客户端完成。在 Kiro 的 MCP 服务器面板、Windsurf 的 Cascade MCP 设置或 Claude Desktop 的连接器菜单中展开 `neverd`，逐项核对工具中心列出的名称和客户端启用状态。例如，若 Harness 列出 `lab__stamp` 和 `math__square`，但客户端禁用了后者，则只计入 `lab__stamp`。若只能看到连接状态或数量，工具名仍未验证。不要为了让两边一致而更改权限。

临时测试时，请在**启动应用前**备份客户端配置，使用独立配置，并确认应用实际使用的目录。在 macOS 上，仅修改 `HOME` 不能隔离 Claude Desktop。即使尚未登录，应用启动也可能改写偏好设置。

客户端验证不可用或失败时，界面会标明工具名来自网关。如果连接成功但列表为空，请检查外部访问授权后重测。实际会话仍受项目策略和客户端审批限制。

### 手动配置

选择**连接外部客户端 → 复制配置**。生成的配置含有实际的 CLI 路径与数据目录。支持 `mcpServers` 的客户端使用默认数据目录时，可以这样写：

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

其他格式也使用同一个程序和参数数组。不要填 `serve --stdio`，那是桌面端私有协议。[`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) 只提供 MCP 工具，不开放对话、项目操作、模型凭据或已连接的工作台会话，也不代理资源、提示模板或 HTTP。

## 一次调用如何到达工具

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

1. 窗口通过已有连接调用 [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml)。桌面端与命令行共用 [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) 和 [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) 校验配置并原子保存。列出来源不会启动程序，也不显示启动参数。

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) 选出已启用且对当前使用方授权的来源，注册到该使用方的 [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp)。每轮模型请求或每条网关连接都通过 [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) 固定本次使用的注册项。例如，`docs` 服务器的 `search` 对外名为 `docs__search`。过长或含不兼容字符的名称会加上摘要后缀，请使用实际列出的名称。

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) 初始化进程，分页读取 `tools/list`，保留工具的输入参数定义并转发 `tools/call`。参数由提供方校验。明确标注为破坏性或非只读的工具会被过滤。独立的 ND 适配器 [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) 仍负责文件身份校验和资源读取。

4. 对于[进程插件](plugin-host.md)，[`installProcessTools`](../../lib/tools/ProcessTools.cpp) 通过 [`ProcessActions`](../../lib/plugin/ProcessActions.cpp) 绑定动作。只开放可独立执行、无需界面的 `read` 动作，且必须为 `context: "none"`、不依赖宿主服务。返回值 9 会封装为 `{"data":9}`。取消操作走 NPH；关闭一个客户端只会清理它自己的工具进程。

## 授权与排错

**只授权可信程序，不要只看工具声明。** 程序以当前用户身份运行，不在沙箱中。没有注解的 MCP 工具也可能可用。参数会保存在本机，不要填写密钥；结果可能进入模型输入和对话历史。

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **找不到工具：** 核对数据目录、启用状态与授权。添加或新增授权后，启动新的 Harness 任务或重新连接客户端。撤权、禁用或更改配置项后，即使旧列表仍显示工具名，后续调用也会在复查时被拒绝。已经开始的工作不会因此回滚。

- **初始化失败：** `doctor` 只检查本地文件和工具目录的基本结构，不会启动服务器进行握手。修复或禁用报错的来源后重试。`remove` 只删除配置项，不删除程序文件。

- **回归验证：** 启用测试并构建 CLI 与测试程序后，执行以下协议、提供方和工作区测试，无需付费模型。

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

**语言**：[English](../tools-layer.md) | [简体中文](tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← 文档索引](README.md)

# Tools 层：与模型无关的插件调用

> 本页是[英文指南](../tools-layer.md)的精简版，保留架构、注册与调用规则、操作记录、无界面协议和验证命令；续接调用、取消和关闭的详细语义请见英文指南。

`neverd_tools` 是位于 NPH 之上的 C++20 库。它发现工具、冻结使用方的步骤、调用精确的动作注册、保留操作记录，并路由显式的后续调用。它不依赖 Qt、Harness、模型客户端或分析引擎。`neverd-plugin-host tools` 和 `neverd-harness` 都使用该注册表。

[Harness 工具中心与 MCP 网关](harness-tools.md) — 集中配置本地 MCP 服务器和进程插件，分别授权 Harness 与外部客户端

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## 已实现的能力

| 能力 | 当前实现 |
| --- | --- |
| 工具注册 | NPH 所有者资源和精确的动作令牌；激活时一并发布全部注册 |
| 发现 | 模式、已解析的默认值、所需服务、效果、无界面可用性和不可用原因 |
| 执行 | 同步或异步动作、进度、检查、协作式取消、经过验证的数据和产物 |
| 冻结的使用方步骤 | 精确的工具和动作代际、默认值、配置和项目上下文 |
| 续接调用 | 显式的前序动作，加上已保留的成功父操作 |
| 去重 | 每个使用方会话、步骤和调用 ID 只对应一个存活的操作 |
| 外部提供程序 | 可选的 `tools.json` 目录，引用普通清单动作 |
| 项目适配器 | CLI 通过工作进程读取；显式启用的重命名命令使用修订日志 |

GUI 任务窗格尚不能发现 Tools 目录，C++ 头文件是宿主库接口，而不是冻结的原生插件 ABI。

## 注册与执行

[plugin/Actions.h](../../include/neverd/plugin/Actions.h)、[plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h)、[tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) 和 [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) 分别负责动作声明、提供程序适配器、工具注册表和原子的目录安装。

用 `Actions::add(owner, definition, handler, error)` 注册处理程序，用 `ToolRegistry::add({toolId, actionToken, continuationOf}, error)` 注册工具。组件激活之前，使用方无法发现或调用其中的定义，`failActivation` 只会撤销该组件自己的注册。

`resolve(session, step, user, profile, error)` 捕获一个不可变的工具集。NPH 解析器依次应用默认值 → 用户偏好 → 项目参数 → 显式调用参数，并检查每一层。进程输入沿用现有 v1 的布尔、整数、字符串和选项字段，不支持的输出模式关键字会使注册失败。

`call(set, exactToolToken, callId, parameters, parentOperation, error)` 在 NPH 调用之前检查当前策略、所需服务、所有者和捕获的上下文。策略是由使用方提供的函数，在解析时和准入时各检查一次；宿主绝不会从插件文本推断模型的批准。令牌包含宿主标识，因此同名替换无法重定向旧的工具集。所有变更和回调都在 NPH 控制序列上运行，其他线程要通过它的分派器投递完成通知。

## 操作与取消

- 键 `(consumer session, step ID, call ID)` 在提供程序代码运行之前记录。用相同数据重复该键会返回现有操作，数据不同则返回 `call_conflict`，新的键会启动新的操作。
- 操作 ID 带有新的运行时标识，每个无界面请求都必须重复它；找不到记录时返回 `outcome_unknown`。任何不确定的写入都不会自动重试。
- 续接调用需要来自同一使用方会话的成功父操作，且原始上下文必须仍然匹配，因此 r0 处的报告在 r1 处发生编辑后仍视为过期。
- 取消只是请求：在提供程序退出且已接受的命令回复到达之前，`cancelling` 一直保持非终态。被取消的进程仍可能有成功的重命名回执，系统不会回滚任何内容。
- 每个进程作业都有自己的命令游标，修订冲突和持久提交仍以工作进程为准。
- `ProcessActions::shutdown(done)` 是异步的，因此在它完成之前要让 NPH 宿主、分派器和服务适配器保持存活。

## 外部插件与无界面示例

独立的 [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) 包会检查入口指令窗口，通过工作进程的持久重命名命令应用一个经过审阅的名称，并通过全新的报告验证已持久化的名称。

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

示例调用方会启用项目写入，因此请使用可丢弃的输入副本：项目名称和历史会改变，而原始机器字节保持不变。要嵌入其他调用方：

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

标准输出的第一行是 `event:ready`，带有 `runtime` 和 `context`。向标准输入发送 JSON 行，每行都带有 `id`、该 `runtime` 和 `op`：

| `op` | 其他请求字段 | 结果 |
| --- | --- | --- |
| `resolve` | `session`、`step`，以及可选的 `user` 和 `profile` | `set`、`tools[]` 和 `context` |
| `plugins` | 无 | 已安装的声明、期望状态和诊断信息 |
| `call` | `set`、`registration`、`call_id`，以及可选的 `parameters` 和 `parent_operation` | `value` 中的操作快照 |
| `inspect` | `operation` | 已保留的快照，或未知 |
| `cancel` | `operation` | 已请求取消 |
| `release` | `set` | 工具集失效；操作保留 |

通知使用 `event:operation` 和 `value`，回复会保留请求的 `id`。Ctrl+C 或标准输入 EOF 会停止接收新输入，并在排空已接受命令的同时取消提供程序。输出目录必须是新目录，操作目录包含经过验证的产物和原子写入的 `receipt.json`。提供程序仍使用带帧的协议 v1；只有进程动作适配器接受结果 `data` 或已声明的 `command` 消息，回复使用 `command_reply`。

## 验证

使用 [NPH 独立构建配置](plugin-host.md)：

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` 使用真实引擎、复制的外部插件、实际的重命名回执以及重新打开后的读回，CTest 会在存在真实工作进程时注册它。Windows 已验证；Linux 和 macOS 路径仍需平台验证。

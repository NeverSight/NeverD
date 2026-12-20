**语言**：[English](../harness-architecture.md) | [简体中文](harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← 文档索引](README.md)

# NeverD Harness 与工作台的产品架构

> [英文原文](../harness-architecture.md)

**这是架构提案，不改变现有默认行为。** 建议保留一个桌面发行版、两个入口。问题涉及多个文件或需要跨会话跟进时，从 Harness 开始调查。已经知道要看哪个位置，或需要编辑分析项目时，直接进入工作台。两者各自独立工作时，不必让另一个窗口保持打开。

## 现有能力与职责

| 入口 | 职责 | 边界 |
|---|---|---|
| `neverd-harness-gui` 和 `neverd-harness run` | 围绕多个分析对象管理调查目标、会话、证据和待审阅的修改提案。 | [Harness 运行时](../../tools/neverd-harness/README.md)管理调查项目。两个入口都使用项目选中的会话，但不共用一个实时进程。 |
| `neverd-gui` 和 `neverd-harness-ui` | 检查代码、图、交叉引用和类型。可就当前选区询问 Harness，再从回答跳回地址。 | [插件](gui-plugins.md)是客户端，不是运行时。它单独保存对话，切换工作台项目会取消附着到当前项目的请求。 |
| `neverd`、`neverd-worker` 和 `libneverd` | 分别提供命令行分析、工作进程会话和二进制语义。 | 默认情况下，Harness 为每个对象使用一个工作进程来读取分析结果。工作台插件通过本地桥接读取当前会话。指令语义不由模型决定。 |

[桌面发行包](../../tools/neverd-gui/PACKAGING.md)可以不包含 Harness。两个图形客户端都会启动 `neverd-harness serve --stdio`，但选择的会话模式不同。共用可执行文件不等于共享对话、项目写锁或授权。

**自动推理强度。** Harness 先在本地判断任务、关联追问和工具结果。简短的故障诊断或工具失败可能需要高档，翻译长文则可以用低档。仅当本地无法判断且至少有两个可自动选择的档位时，每轮才可能向同一模型**额外发起一次可能计费的请求**。手动选档不触发评估，重试和工具回合也不会重复评估。

评估只发送当前问题和上一条可用用户问题的节选，不带工具，最多输出 128 个 token，限时 8 秒。返回的档位无效时按本地规则回退。点击时钟可单独查看评估的耗时和 token，均已计入总量。启动时设置 `NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` 可只用本地规则。

如果明确要求先用 `read_project_file` 读取项目文件，且工具和普通会话档位都可用，原本需要额外评估的请求会直接从该档位开始。界面会显示原因。后续仍按实际读取结果和失败情况调档。

可选的 [`ChatEffort.py --study`](../../tools/neverd-harness/README.md#opt-in-text-quality-trials) 实测会产生费用，使用复杂推理题和只读文件链，对比纯本地自动、混合自动与四个固定档位。除了核对答案，还会检查文件内容和读取顺序，并计入评估耗时及 token。评分以用户看到的完整回答为准。只要求数值时，系统会提示模型不要把演算过程放进附注，但不会隐藏模型实际给出的附注。

主聊天和侧边聊天的回答下方会显示最近一次请求实际发送的档位和原因。如果首次选择不同，点时钟即可对比。“服务端默认”表示没有指定档位，不代表已知模型内部的推理量。

## 共享工具不等于共享项目

本地 MCP 服务器和符合条件的进程插件只需在[工具中心](harness-tools.md)登记一次。`ToolHub` 复用现有的[工具层](tools-layer.md)，按授权分别为 Harness 和外部客户端选择工具来源。两类授权默认均关闭。安装工作台插件不会授予其中任何一项权限。

外部客户端通过 `neverd-harness gateway --stdio` 调用工具，无需打开图形窗口。共享的是工具目录，不是运行中的工具进程、凭据或对话。要检查指定输入或明确共享的工作台会话，请使用 [NeverD MCP](../../tools/neverd-mcp/README.md) 的 `--file` 或 `--attach`。两种接入方式默认都注册为 `neverd`。若在同一客户端配置中并用，请用 `--name` 为直连分析入口另取名称。

## 跨窗口操作（无需模型）

1. **从证据定位。** 在[证据检查器](../../tools/neverd-harness-gui/ui/EvidenceView.qml)用原生 worker 按函数名读取结果，选择“在 NeverD 工作台中打开”。[位置链接](gui.md)使用解析后的相对地址和视图，不把查询文字当地址。文件移动或多个项目字节相同时，需明确选择。不同构建会被拒绝；位置或修订无法核实则保留历史证据。
2. **回传一条观察。** 在已连接的工作台选择代码，在插件中输入问题，点 ↗ 而非聊天发送键。核对调查、会话、地址、选区和来源证据 ID。确认后只追加到该会话草稿，不发送给模型。取消或切换项目不会转交，也不会复制私聊、凭据或授权。
3. **审阅重命名。** 在函数入口的证据页提议新名称，再进入“更改 → 在工作台审阅”。附着对话仍不能调用 `propose_change`。[审阅命令](https://github.com/NeverSight/NeverD/issues/2206)仅适用于以输入旁的项目文件保存、版本匹配且无待保存编辑的工作台项目。批准前核对旧名、新名和证据。暂存批注须另行处理并刷新证据。回执丢失时，“核对回执”只读取历史和名称。仅在历史顶端仍匹配时可撤销。

例如，一个函数只接受某字节取值为 1 或 2，不足以证明它是“版本号”。应把可观察的检查条件与业务解释分开。引用有效只能确认出处，不能证明结论正确。

## 验收与产品决策

验证往返流程时，应覆盖输入改名、不同构建、字节相同的两个项目、中途发生编辑以及回执丢失。确认拒绝提案不影响项目，接受后在历史位置仍匹配时可撤销，且网关客户端不会因此获得调查访问权。

比较四种方式：只用工作台、使用内嵌助手、外部智能体调用同一引擎，以及 Harness 与工作台联动。记录得出正确结论并经独立复核所需时间、误采纳的修改、次日恢复工作耗时和模型成本。分别统计单函数与跨对象任务。有数据支持后再调整默认入口。此提案不需要新引擎、全局常驻服务、第二个项目写入方或独立安装程序。

为每位参与者复制一份[空白 CSV 采集表](../../tools/neverd-harness/tests/fixtures/handoff-study-template.csv)，分配不同的匿名组号。用 [HandoffStudy.py](../../tools/neverd-harness/tests/HandoffStudy.py) 汇总记录。缺失的测量值显示为 `NA`，表中不含真人试用结果。

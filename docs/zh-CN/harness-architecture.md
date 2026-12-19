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

## 共享工具不等于共享项目

本地 MCP 服务器和符合条件的进程插件只需在[工具中心](harness-tools.md)登记一次。`ToolHub` 复用现有的[工具层](tools-layer.md)，按授权分别为 Harness 和外部客户端选择工具来源。两类授权默认均关闭。安装工作台插件不会授予其中任何一项权限。

外部客户端通过 `neverd-harness gateway --stdio` 调用工具，无需打开图形窗口。共享的是工具目录，不是运行中的工具进程、凭据或对话。要检查指定输入或明确共享的工作台会话，请使用 [NeverD MCP](../../tools/neverd-mcp/README.md) 的 `--file` 或 `--attach`。两种接入方式默认都注册为 `neverd`。若在同一客户端配置中并用，请用 `--name` 为直连分析入口另取名称。

## 建议的跨窗口工作流

1. **从证据定位原始代码。** 当前[证据按钮](../../tools/neverd-harness-gui/ui/EvidenceView.qml)只传递对象 ID。建议在目标分析项目内解析保存的证据，复用[工作台位置链接](gui.md)，携带输入哈希、已核实的相对地址和目标视图。拒绝跳到不同构建；匹配多个项目时由分析师选择。无法核实位置或分析修订时展示历史记录，不猜测。
2. **把临时问题带入长期调查。** 由分析师选择目标调查，预览要转交的问题、选区和证据。保留来源与适用范围。不因两个对象的哈希相同就合并私有对话或授权。取消后目标调查保持不变。
3. **不关闭工作台也能审阅。** 目前附着到工作台的对话不能调用 `propose_change`，独立写入又需要工作台释放写锁。建议复用 [#2206](https://github.com/NeverSight/NeverD/issues/2206) 规划的重命名审阅流程，显示原名、建议名称、理由和证据，不保存无关编辑。用户批准后，由当前持锁方重新核对输入、修订和旧值，只保存一次并返回回执。拒绝过期修改。写入结果未确认时不自动重试，中间有其他编辑时不跨过它们撤销。

例如，一个函数只接受某字节取值为 1 或 2，不足以证明它是“版本号”。应把可观察的检查条件与业务解释分开。引用有效只能确认出处，不能证明结论正确。

## 验收与产品决策

验证往返流程时，应覆盖输入改名、不同构建、字节相同的两个项目、中途发生编辑以及回执丢失。确认拒绝提案不影响项目，接受后在历史位置仍匹配时可撤销，且网关客户端不会因此获得调查访问权。

比较四种方式：只用工作台、使用内嵌助手、外部智能体调用同一引擎，以及 Harness 与工作台联动。记录得出正确结论并经独立复核所需时间、误采纳的修改、次日恢复工作耗时和模型成本。分别统计单函数与跨对象任务。有数据支持后再调整默认入口。此提案不需要新引擎、全局常驻服务、第二个项目写入方或独立安装程序。

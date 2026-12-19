**语言**：[English](../gui-plugins.md) | [简体中文](gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← 文档索引](README.md)

# GUI 进程插件

> 本页是[英文指南](../gui-plugins.md)的精简版，保留插件管理器、清单、进程协议、任务生命周期、结果视图和各项限制；原生 GUI 模块、右键菜单设置、生成代码的导入和示例演练见英文指南。

GUI 进程插件无需把代码链接进 NeverD，即可为工作台添加外部命令。提供程序可以用任何实现了下述协议的语言编写。工作台通过 [NPH](plugin-host.md) 运行提供程序，`neverd-plugin-host` CLI 使用的也是同一个宿主；引擎的 C++ 对象和 Qt 控件都不会跨越提供程序的边界。它与[原生/Python 引擎插件](plugins.md)相互独立。

## 插件管理器与任务

选择 **插件 → 插件管理器…**，再选择 **导入插件…** 并选中清单。管理器会列出已安装的插件及其版本、保存的启用设置和激活状态；选中一行可查看其稳定 ID、清单路径和诊断信息。**禁用** 会取消正在运行和排队的工作并保留安装，**启用** 会绑定新的组件世代，**重试激活** 会重新读取修复后的清单，**卸载** 会移除安装记录。读取列表不会启动提供程序进程。注册信息会在多次启动之间保留，`--process-plugin`（或 `--plugin`）可在启动时加载清单。

**插件任务和结果** 会重新打开任务窗格。它默认隐藏，运行插件命令时才会打开。任务历史按插件名称和稳定的插件 ID 分组，**显示日志** 会显示所选任务保留的日志。

原生 GUI 插件则可以在工作台内挂载自己的 Qt Widgets：导入它的 `plugin.json`，选中后选择 **启用**。启用会加载该模块，因此只应启用你信任的模块。[GUI SDK 头文件](../../pluginsdk/gui/GuiPluginUi.h)声明了 `neverd.gui-ui.v1` 契约；模块必须使用与工作台相同的 Qt、C++ 工具链、架构和构建配置来构建。

## 清单 v1

根模式为 `neverd.gui-plugin.v1`：

| 字段 | 约定 |
| --- | --- |
| `id`, `name`, `version` | 唯一的小写 ID、显示名称、提供程序版本字符串 |
| `program` | 绝对路径的可执行文件、相对于清单的文件，或导入时在 PATH 中解析的可执行文件名 |
| `arguments` | 显式的字符串数组，绝不是 shell 命令；工作目录是清单所在目录 |
| `queries` | 声明的子集，取自 `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` |
| `icon` | 可选的插件分组图标：`builtin:extensions`，或相对于清单的本地文件 |
| `actions` | 1–32 个条目，包含 `id,title,context`，另有可选的 `context_menu,icon,parameters,timeout_ms` |

动作的 `context` 为 `none`、`project`、`address` 或 `function`。动作会出现在“插件”菜单和命令面板中，`context_menu:true` 还会把它们加入反汇编和代码的右键菜单。动作 ID 会成为 `plugin.<plugin-id>:<action-id>`。参数字段包含 `id,title,type,default`；类型有 `string`（最多 4096 个字符）、`boolean`、有界的 `integer` 和 `choice`（最多 32 个互不相同的字符串）。

限制：清单 64 KiB，已安装插件 16 个，参数或动作定义各 32 个，参数字段 16 个，未完成的作业 8 个，内存中的历史记录 64 行。

## 捕获的上下文与查询

`start.context` 携带项目标识，并在可用时携带当前地址、函数和选中的文本。提供程序用唯一的请求 ID 发送已声明的只读查询，宿主按捕获的确切修订版本把它们转交给工作进程（[工作进程协议](../../tools/neverd-worker/PROTOCOL.md)）。未声明的操作会失败，没有注释、重命名、补丁或打开命令，同时最多只能有 16 个未完成的查询。会话或项目一旦变化，未完成的作业就会过期，其提供程序也会被停止。

## 进程协议 v1

消息由 4 字节无符号大端长度加 UTF-8 JSON 组成，每帧最大 1 MiB。标准输出只承载协议消息；诊断信息请用 `log` 或 stderr。每条消息都带有 `protocol:1`。

1. 提供程序须在五秒内发送 `{type:"hello",protocol:1}`，收到 `start` 之前不得开始任何工作。
2. 宿主发送 `start`，其中包含 `task_id,action,context,parameters,output_dir`。
3. 提供程序可以发送 `progress`、`log` 或 `query`；每条都带有 `task_id`。
4. 提供程序只发送一条 `result` 或 `error`，然后退出。只有在成功退出、帧完整、会话归属仍然有效且产物检查通过之后，结果才会发布。

| 消息 | 除 `protocol,type,task_id` 外的字段 |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`；计数为非负整数且 `done≤total`；总数未知时可省略 |
| `log` | `text`，最多 8192 个字符 |
| `query` | `id,operation,payload` |
| 宿主的 `query_reply` | `id,reply`，其中 reply 是工作进程的响应信封 |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

一个作业最多可包含 10000 条消息、16 MiB 协议输出，以及合计 64 KiB 的日志和 stderr。默认的动作超时为 60000 ms，清单可选择 100–3600000 ms。

## 任务与结果

作业按顺序运行：`queued → starting → running → succeeded/failed`，另有终止状态 `cancelled`、`timed_out` 和 `stale`。第 1 版的取消会终止提供程序，在 Windows 上通过作业对象，在 Unix 上通过单独的进程组；没有协作式取消消息。关闭结果停靠窗格不会取消工作。

一个结果最多包含 16 个视图：`text`（最长 262144 个字符的纯文本）、`table`（最多 16 列、512 行；按 Enter 或双击会跟随可选的地址）和 `graph`（最多 128 个节点、512 条边）。最多 16 个 `artifacts`，是 `{title,path,sha256}` 记录，路径相对于作业目录。文件最大 64 MiB，其字节在发布和导出前都会检查，导出会复制到新文件并校验其摘要。提供程序可以提供一个 `image_addition`，由用户通过 **将代码导入映像** 导入；它通过[分析节区 API](analysis-sections.md) 应用。

## 开发与验证

提供程序辅助库和可运行的源码：[GUI SDK](../../pluginsdk/gui/README.md) 和 [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md)。

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

离屏测试无法证明真实桌面的键盘、屏幕阅读器或平台打包行为；这些需要单独验证。

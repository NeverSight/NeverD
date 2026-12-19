**语言**：[English](../plugin-host.md) | [简体中文](plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← 文档索引](README.md)

# NPH：NeverD 进程插件宿主

> 本页是[英文指南](../plugin-host.md)的精简版，保留边界、构建和测试命令、进程能力扩展、命令行和当前限制；所有者与租约规则、服务与事件的完整语义以及内部测试清单见英文指南。

NPH 是外部进程插件的、不依赖 Qt 的所有者与任务运行时。`include/neverd/plugin` 中的 C++ 接口是宿主内部接口，不是稳定的二进制插件 ABI，现有的原生插件和内嵌 Python 引擎插件仍使用各自的加载器。

## 边界

| 目标 | 职责 | 依赖 |
| --- | --- | --- |
| `neverd_plugin_host` | 所有者树、分阶段激活、精确的注册标识、调用租约、任务、进程管道和子进程关闭 | C++20、Threads 和操作系统进程 API |
| `neverd_plugin_protocol` | 清单与参数验证、动作分派、分帧、产物和回执 | NPH、nlohmann JSON、操作系统加密库（Linux 上为 OpenSSL Crypto） |

两个库都不会加载分析引擎、Qt 或 LLVM。二进制语义和项目修改仍由 SDK 与工作进程负责。协议验证接受文本、表格和图视图，以及产物和分析节区候选项；它不会把候选项安装到输入映像中。

任务在准入时捕获其项目上下文、参数和配置。共享的解析器按插件默认值、用户偏好、项目配置和显式调用覆盖的顺序依次应用，然后验证完整的有效配置。进程提供程序交换有界的、带长度前缀的 UTF-8 JSON 帧，产物描述符把相对路径和 SHA-256 摘要绑定到任务的输出目录。

## 构建与验证

小型独立构建可以在不加载引擎的情况下测试所有者和任务：

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

独立的 CLI 构建不会查找 Qt，也不会构建分析引擎：

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## 服务与事件

`Services` 和 `Events` 是不依赖 Qt 的宿主注册表，`HostServices` 为 GUI、CLI 和 Tools 调用方适配项目上下文和现有的查询操作。服务有稳定的 ID、精确的正整数主版本和一致性策略：`none`、`project` 或 `revision`。多个版本可以并存，解析绝不会回退到不同的主版本。内置的查询映射为 `analysis.<query-name>@1`，例如 `analysis.functions` 和 `analysis.disasm`；`project.context@1` 是显式的当前状态读取，即使没有加载输入也能使用。

事件有 ID 和精确的主版本。内置事件源均为版本 1，分别是 `project.context_changed`、`project.revision_changed`、`selection.changed`、`task.changed` 和 `plugin.installation_changed`。通知不提供持久化、重放或送达确认的约定。

### 进程能力扩展

现有的 v1 清单接受可选的 `services` 和 `events` 声明：

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

它们是对完整清单的扩展，条目必须恰好包含 `id` 和 `version`。声明只允许调用和订阅，不授予操作系统沙箱权限。提供程序发送带有任务或请求 ID、操作和对象载荷的 `type:host` 帧，响应使用 `type:host_reply`。每个任务最多可持有 32 个有效的事件订阅。

| 操作 | 载荷 | 成功答复的载荷 |
| --- | --- | --- |
| `services.list` | `{}` | `services` 描述符和 `missing` 的已声明版本 |
| `services.call` | `registration` 字符串、`payload` 值 | 服务结果载荷 |
| `events.list` | `{}` | `events` 描述符和 `missing` 的已声明版本 |
| `events.subscribe` | `registration` 字符串 | `subscription` 字符串 |
| `events.unsubscribe` | `subscription` 字符串 | 订阅 ID 和 `active:false`；幂等 |

Python 的 `Task` 提供 `services()`、`service(id, version=1, **payload)`、`events()`、`subscribe(id, version=1)`、`next_event()` 和 `unsubscribe(id)`。独立的 [Host Observer 示例](../../pluginsdk/common/examples/host-observer/README.md)演示了发现、上下文读取、事件投递和导出的报告。

## 命令行

准备 Workbench Explorer 示例，然后列出并运行它的动作：

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

标准输出只有一条 JSON 记录；进度、诊断信息和回执路径输出到 stderr。退出码：0 表示成功，1 表示提供程序任务失败或超时，2 表示配置或启动错误，130 表示取消。`--output` 必须是新目录；省略时 CLI 会在 `neverd-plugin-results` 下创建一个。没有工作进程和输入时，只有所需上下文为 `none` 的动作才能运行。同一份清单也能在 GUI 中使用，命令模式、参数和完成规则完全一致。

无界面管理安装目录的方式如下：

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

读取目录不会启动任何提供程序，启用失败时会连同诊断信息保存用户请求的意图，移除则保留提供程序文件。`neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` 接受 JSON Lines 格式的 resolve、call、inspect、cancel 和 release 操作（见 [Tools](tools-layer.md)）；写入项目需要 `--allow-project-writes` 和已声明的命令。

## 当前限制

本系列实现了外部进程插件托管和不依赖模型的 Tools 库。原生包协商、LowIR、MedIR 和 HighIR 遍的注册以及持久的项目提供程序仍属于单独的工作。工作台管理进程清单（见 [GUI 进程插件](gui-plugins.md)），尚不能发现 Tools 目录。

NeverD Harness 和 `neverd-harness gateway --stdio` 使用同一个 Tools 库。在 `neverd-harness-gui` 的[工具中心](harness-tools.md)添加进程插件或 stdio MCP 服务器后，需分别为 Harness 和外部客户端授权。两者都不会自动扫描项目或从工作台任务窗格导入插件。

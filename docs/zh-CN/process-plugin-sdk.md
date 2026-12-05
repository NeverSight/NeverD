**语言**：[English](../process-plugin-sdk.md) | [简体中文](process-plugin-sdk.md) | [繁體中文](../zh-TW/process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](../ko/process-plugin-sdk.md) | [Français](../fr/process-plugin-sdk.md) | [Deutsch](../de/process-plugin-sdk.md) | [Español](../es/process-plugin-sdk.md) | [Italiano](../it/process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← 文档索引](README.md)

# 外部进程插件 SDK

> 本页是[英文指南](../process-plugin-sdk.md)的精简版，保留提供程序生命周期、协议限制、结果与产物规则、自带示例和验证命令。

外部提供程序是独立运行的程序。Python 辅助库 `pluginsdk/gui/neverd_gui_plugin.py` 需要 Python 3.8+，只依赖标准库。清单名称 `neverd.gui-plugin.v1` 为兼容而保留。进程协议不依赖 Qt 或内嵌 Python，因此任何语言（包括单独构建的 C++ 可执行文件）都可以实现同样的帧格式。

## 提供程序生命周期

- 宿主不经过 shell，直接启动清单中的可执行文件和参数列表。帧由 4 字节大端长度加 UTF-8 JSON 组成，JSON 嵌套最多 64 层。
- 提供程序先发送 `hello`，宿主随后发送一次捕获的 `start` 调用。进度、日志、查询及其答复都带有确切的任务标识。之后提供程序发送一个 `result` 并退出。这套交互由 `run(handler)` 负责。标准输出只留给协议帧使用。
- 退出和取消会终止提供程序的整个进程树：Windows 作业或 POSIX 进程组。如果 POSIX 子孙进程自建会话或进程组，就不在该进程树内；若它在提供程序退出一秒后仍占用提供程序的管道，任务即告失败。
- `Task` 提供上下文、已验证的参数、输出目录、进度、日志、已声明的查询、服务和事件订阅。查询失败会保留结构化的状态和错误码。必需的查询应当传播失败；可选部分可以明确报告覆盖范围的限制。

## 结果与产物

结果包含文本、表格或图视图以及产物描述符。产物在任务输出目录内解析，使用相对路径，并绑定文件的 SHA-256 摘要。越出根目录或同级目录、符号链接越界以及保留的回执路径都会被拒绝，Python 3.8 下同样如此。分析节区候选项仍是显式的宿主写操作，沿用现有 SDK 约定；提供程序自身绝不修改输入。

## 独立示例

- Workbench Explorer（`pluginsdk/gui/examples/workbench-explorer`）生成函数报告、指令表、CFG 视图和可导出的产物。它单独的开发者清单演示了参数、后台进度、失败处理和添加镜像的候选项。
- Host Observer（`pluginsdk/common/examples/host-observer`）发现并调用宿主服务，观察项目上下文事件。
- Tool Roundtrip（`pluginsdk/common/examples/tool-roundtrip`）提供操作声明和确定性的调用方，供 Tools 使用方使用；该使用方由独立的 Tools 层和 CLI 层提供。

每个准备脚本都会复制完整的提供程序包并记录确切的 Python 可执行文件，因此示例可以脱离源码树运行，无需 `PYTHONPATH` 或内嵌的 SDK 安装。Workbench 报告查询需要已加载的项目，由工作进程和 GUI/CLI 适配器提供；提供程序不链接分析引擎。

## 验证

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK` 在 NPH 测试构建中注册同一套测试。请用每个要验收的受支持解释器运行它。该套件覆盖分片的帧、任务标识、错误、服务与事件、产物限制，以及示例报告的构造，全程不加载分析引擎。

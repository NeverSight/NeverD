**语言**：[English](../web-electron-profile.md) | [简体中文](web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← 文档索引](README.md)

# Electron 清单与源码证据

> 本页是[英文指南](../web-electron-profile.md)的精简版；路径表达式规则和完整的预算表留在英文指南中。

这些是进程内的 C++ 证据使用方，处理显式选定的已捕获制品和已解析的源码单元。它们是对 [ASAR 读取器](web-asar-profile.md)的补充；不会认证 Electron 发行版，不推断其运行时版本，不执行应用代码，也不构建完整的应用图。

## 清单入口候选

`electron-40-package-entry-candidates-v1` 从原始文件或可用的 ASAR 成员中读取有界 JSON。`main` 缺失、为 null、false、零或空字符串时，选用文档约定的 `index.js` 回退；非空字符串视为一项声明，其他类型的值保持不受支持。`.mjs`、`.cjs` 和 `type` 字段只给出源码类型候选，绝不是经过验证的运行时模式。

清单的哈希必须与其已捕获的出现项一致。入口路径只与同一已捕获命名空间中、清单所在目录下精确且可用的成员比较，其中 ASAR 成员使用提取结果的虚拟命名空间，包括已关联的包外文件。不做扩展名、index 或包查找，不回退到宿主，也不远程获取；含父级成分的路径以及绝对、设备或不安全路径永远不会授权另一次读取。名称、版本和产品名称字段只记录是否存在；声明了 Electron 依赖只是元数据，并不证明装有特定运行时；选择结果会报告 `framework_evidence: caller_selected_profile`。

## 源码可见的边界

`electron-static-boundaries-v1` 基于共享的语法、绑定、模块和有限原始值所有者，`javascript-module-origin-candidates-v2` 则提供语法层面的来源追溯：从 ESM 导入和字面量 require 候选出发，经过未被写入的初始化器、解构和静态成员访问。别名绝不能证明初始化、可达性、对象内容、getter 行为或运行时函数值。被遮蔽的 require、被重新赋值的绑定、可能的直接 eval、别名环、计算成员和跨过程传播都不会凭空产生来源，仅凭源码中的名称也无法确认某个 Electron API。

该使用方匹配显式的 `electron`、`electron/main` 或 `electron/renderer` 模块语法（包括重命名导入和 require 解构），分为四个固定类别：

- `BrowserWindow` 的构造、唯一声明的 preload 选项，以及对已构造窗口的 `loadFile` / `loadURL` 调用；
- 已构造窗口的 `webContents.send` / `postMessage` 候选；
- `ipcMain` 的 handle/listen/移除，以及 `ipcRenderer` 的 invoke/send/listen/移除候选；
- `contextBridge.exposeInMainWorld` 和 `exposeInIsolatedWorld` 候选。

每个边界都保留原始的节点和范围、模块请求索引、分析 ID，以及构造、值和 API 节点，因此可以与模块页、导航、源码存储锚点和已审阅的源码视图关联。通道、URL、路径和暴露的 API 键不属于常规输出，动态值保持显式。每份摘要都报告 `analysis_status: partial` 和 `runtime_targets_verified: false`：边界数为零表示在此配置下没有匹配，并不表示没有 IPC，也不会给出任何关于权限、安全默认值、可利用性或运行时消息流的结论。

## 接口与预算

C API 增加了 `neverd_web_electron_manifest_analyze_json`、`neverd_web_electron_source_analyze_json` 和 `neverd_web_electron_source_records_json`；工作进程操作使用相同的名称，只是去掉 `neverd_` 前缀和 `_json` 后缀。未知字段会被拒绝，结果使用精确的 Web 修订号和共享的 `metadata-only-v1` 策略；没有 JavaScript 解析器时清单分析仍然可用，而源码操作返回 `capability_unavailable`。

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

这些索引仅作演示：请选择真实的已捕获制品、成员或 Bun 模块位置；`-` 表示不关联 ASAR 的包外资源。过程中不会产生临时 JavaScript 文件，不会运行外部可执行文件，也不会启动目标。预算（例如清单 1 MiB、2000000 个分析步骤、10000 条边界记录、每页 1–512 条）都是单次分析的上限，并不是对整个进程内存或耗时的硬性保证。

## 显式的源码选择与通道关联

`electron-scoped-channel-candidates-v1` 接受一份已分析的清单以及 1–16 对显式选定的源码/证据，每个源码都是同一出现命名空间中、清单所在目录下精确的已捕获成员。包外文件与其 ASAR 出现项即使字节相同，仍是不同的标识；分析器从不发现或导入源码。私有的常量通道按精确的 UTF-16 相等性比较，其标识来自整个选定范围和首次出现的序号。

结果会对 IPC 候选分组，并统计兼容的配对（renderer invoke 与 main handle、renderer send 与 main listen、webContents send 与 renderer listen），但不会构造每一对。动态、缺失或非字符串的参数保留未解析的端点，ContextBridge 的键不是 IPC 通道名。选项为 `{"schema_version":1,"source_ids":[...]}` 加上清单制品 ID，传给 `neverd_web_electron_ipc_analyze_json` 和 `neverd_web_electron_ipc_records_json`，或工作进程的 `web_electron_ipc_analyze` / `web_electron_ipc_records`。

所有结果都仍然是部分的：`scope_evidence` 为 `caller_selected_manifest_and_sources`，`selection_complete` 为 false，`runtime_routing_verified` / `process_roles_verified` 为 false。字符串相等并不能证明这些调用会运行、所用 API 未被修改、两端处于兼容的进程中，或消息能到达活动的处理程序。

## 已捕获的 preload 与渲染进程入口候选

`electron-captured-entry-candidates-v1` 复用同一个准入所有者。它需要已缓存的清单和源码证据，但不需要 IPC 分析，只与已捕获命名空间中精确且可用的成员比较：不做基名搜索、扩展名回退、文件系统查找、自动 HTML 分析或导入闭包。

`javascript-captured-portable-path-candidates-v1` 负责私有的路径表达式。其根为未被写入的 CommonJS `__dirname`/`__filename`、`app.getAppPath()` 和 `import.meta.url`；简单别名、字符串拼接、模板、原生 `path`/`node:path` 的 join、resolve、normalize 和 dirname 调用，以及 `url`/`node:url` 的 fileURLToPath 和 URL 构造函数，在虚拟的已捕获根命名空间中遵循有限规则。外部绝对字面量、未知的工作目录、越出根目录、不安全的路径成分、动态查找、直接 eval 和跨过程结果都会被拒绝，查询串、片段和绝对 URL 引用不在此配置范围内。

入口会链接到边界、路径根和操作，并带有固定的拒绝原因或精确成员状态，但路径和 URL 绝不会出现在输出中。相关操作为 `neverd_web_electron_entries_analyze_json`、`neverd_web_electron_entry_records_json`、`web_electron_entries_analyze` 和 `web_electron_entry_records`。摘要仍是部分的，其中 `runtime_entries_verified`、`runtime_path_bases_verified` 和 `selection_complete` 为 false，且 `html_analysis: not_analyzed`。

## 边界与相关适配器

独立的 [HTML 配置](web-html-profile.md)检查显式选定的 HTML 和脚本候选，入口关联不会构建完整的 HTML 或导入闭包。运行时的通道路由、通用包装器与数据流、发行版认证以及运行时版本验证仍未纳入验证范围。NW.js/VSIX、Tauri/Wails 和 CEF/WebView 各有自己的[桌面适配器配置](../web-desktop-adapter-matrix.md)；已执行的验证记录在[台账](../web-analysis-implementation.md)中，整个议题的验收则记录在[验收审计](../web-epic-acceptance.md)中。

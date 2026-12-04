**语言**：[English](../web-asar-profile.md) | [简体中文](web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← 文档索引](README.md)

# ASAR 提取配置

> 本页是[英文指南](../web-asar-profile.md)的精简版；精确的路径策略留在英文指南中。

`asar-pickle-json-v1` 是一个离线、进程内的 C++ 读取器，只读取显式选定的原始制品。其格式参考为 [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8)。与该布局兼容，并不能证明生产方的发布版本、Electron 身份或发布者的真实性。

## 准入与完整性

读取器在解析之前会先校验两个 Pickle 头、边界、对齐、零填充和 JSON 范围。包内偏移量是相对于 `8 + headerSize` 的规范无符号十进制数，文件范围的检查不会溢出，非空的包内范围不得重叠，未知的结构元数据和重复的 JSON 键会被拒绝。读取任何成员载荷之前都要先完成全部校验，失败时不发布任何提取结果。

目录、文件和链接各有独立的记录。链接目标保持私有，绝不跟随；输入权限仅为元数据。成员路径使用 `icu-77.1-nfc-casefold-portable-v1`（严格 UTF-8、可移植的路径分量、NFC/完整大小写折叠/NFC 比较键以及 Windows 设备名规则）；比较键不会改写证据，原始名称始终是清单数据，绝不会成为输出路径。

SHA-256 完整性声明是可选的。对受支持的算法，整文件摘要和每个声明的块都必须匹配，格式错误的声明会使提取被拒绝。`verified_bytes` 表示与归档中的声明一致，并不是认证。

| 成员状况 | 可用性 | 完整性状态 |
|---|---|---|
| 字节可读，无声明 | `available` | `missing` |
| 受支持的声明匹配 | `available` | `verified_bytes` |
| 受支持的声明不一致 | `integrity_mismatch` | `mismatch` |
| 存在未知算法，其余字节可用 | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| 未选定包外根目录 | `unpacked_not_selected` | 声明仍未验证 |
| 缺失/类型错误/大小错误 | `missing_member` / `member_type_mismatch` / `size_mismatch` | 声明仍未验证 |
| 逻辑链接 | `link_not_followed` | 无可用载荷 |
| 目录 | `metadata_only` | 无可用载荷 |

不可用的成员不会向源码、映射或原生操作提供字节。成功的元数据结果会以 `extraction_status:partial` 显示它们的限制；`complete` 只覆盖已声明的成员，其中可能包含没有完整性声明的文件。

## 包外关联与使用方

归档及可选的包外目录是同一个不可变快照中的不透明出现 ID。后端从不搜索 `app.asar.unpacked`，也不会重新打开宿主路径：按精确的相对名称选取已捕获的条目，换一个目录选择就会得到不同的提取标识。

包内成员是原始捕获缓冲区的不可变切片，包外成员引用选定的已捕获文件；两者都不会作为可执行文件写出。源码、映射和原生调用接收可用的 `member_id`，源码锚点对包内成员报告归档字节范围，对包外成员报告已捕获文件的范围。原始 ASAR 映射成员在显式关联之前保持 `unbound`。不会运行任何样本或原生插件。

## 接口与限制

C ABI 增加了 `neverd_web_asar_extract_json` 和 `neverd_web_asar_records_json`；工作进程操作为 `web_asar_extract` 和 `web_asar_records`。常规输出不包含成员名称、链接目标和源码文本。

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

这些示例中的索引仅作演示：请使用 `inspect` 页面中从零开始的位置，以及 ASAR 页面中的 `member_index`；`-` 表示没有包外关联。独立的 CLI 运行之间输入必须保持不变；`asar-native-analyze` 还会请求现有的静态原生分析流水线。

| 资源 | 上限 |
|---|---:|
| 头部 / JSON 深度 / JSON 节点数 / 单个字符串 | 8 MiB / 64 / 200000 / 4 KiB |
| 声明的成员数 / 目录嵌套 | 10000 / 24 |
| 单个路径 / 累计私有路径（声明加选定的包外索引） | 4 KiB / 8 MiB |
| 单个文件 / 累计声明的文件字节 | 256 MiB / 512 MiB |
| 完整性块大小 / 每个文件的块数 | 8 MiB / 10000 |
| 缓存的提取结果 / 记录页条目数 | 4 / 512 |

这些上限叠加在捕获、源码、映射和原生各项预算之上，绝不会提高那些预算。

`NEVERD_ENABLE_WEB_ASAR=ON` 需要原生 ICU4C 77.1（可用 `ICU_ROOT` 指向已准备好的安装），运行时需要 Unicode 16.0；缺少它们时，ASAR 会被报告为不可用，且没有辅助程序回退。[Windows 产品](../web-windows-product.md)会打包其经过验证的 ICU 运行时和许可声明。

验证范围以及主机/发布边界记录在[支持矩阵](../web-support-matrix.md)中；[桌面适配器矩阵](../web-desktop-adapter-matrix.md)链接了 Electron、NW.js/VSIX、Tauri/Wails 和 CEF/WebView 的使用方。ASAR 提取为检查和后续分析提供不可变的成员，绝不会把整个应用目录树导出到磁盘。

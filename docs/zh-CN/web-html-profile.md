**语言**：[English](../web-html-profile.md) | [简体中文](web-html-profile.md) | [繁體中文](../zh-TW/web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](../ko/web-html-profile.md) | [Français](../fr/web-html-profile.md) | [Deutsch](../de/web-html-profile.md) | [Español](../es/web-html-profile.md) | [Italiano](../it/web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← 文档索引](README.md)

# 已捕获 HTML 的脚本候选

> 本页是[英文指南](../web-html-profile.md)的精简版；完整的预算表和测试清单留在英文指南中。

`html-utf8-script-candidates-v1` 是一个有界的 C++ 源码扫描器，处理显式选定的已捕获 HTML。它清点脚本和 base 声明，把本地引用与已捕获的出现项比较，并把符合条件的内联字节切片提供给现有的 JavaScript 源码 API。它不会构建 DOM、获取 URL、启动浏览器或工具，也不会执行目标代码；清点和链接的成功摘要始终是 `partial`。

## 来源与上下文约定

由调用方选定 UTF-8 配置，因为字节合法并不能说明浏览器会选择什么编码。NUL、无效的 UTF-8、相互冲突的 charset 声明以及旧式的 `http-equiv=content-type` 声明都会使文档被拒绝；不声称做过编码嗅探、转码或输入预处理。内联正文是原始字节的原样内容，包括 CRLF 和实体写法；重复的属性保留第一个值并设置标志。属性解码器使用全部 2231 个固定版本的 WHATWG 命名字符引用；[夹具与记录器](../../unittests/web/fixtures/html/README.md)记录了快照哈希和[许可证](../../LICENSES/whatwg/LICENSE)。

脚本扫描区分数据态、转义态和双重转义态，HTML 的结束脚本标签无论 JavaScript 如何加引号都会结束正文。注释、raw-text 和 RCDATA 容器、在启用脚本的候选假设下的 `noscript`，以及 `plaintext`，都不会凭空产生嵌套脚本。模板和外来内容的记录不能用于内联源码恢复或入口链接，不受支持的词法单元结构会清空清点结果。经典 MIME 类型、模块、导入映射、推测规则和数据块彼此不同：MIME 参数绝不会匹配 JavaScript 的 MIME 本质，空白只在经典 MIME 检查中被去除（`type=" module "` 是数据块），且 `type` 优先于 `language`。

## 已捕获的本地引用候选

每个脚本都保留源码扫描中它之前第一个符合条件的 `base href`，并按已捕获文档的位置解析。这是按源码顺序得到的候选，不是浏览器最终冻结的基准，也不是其准备顺序：DOM 编辑、CSP、完整性验证和执行时机都不在评估之列。

本地 URL 子集支持相对成分、点段、UTF-8 百分号解码和目录基准，查询串和片段的值保持私有。已编码的分隔符、无效编码、绝对、设备或网络 URL、反斜杠、不安全的名称、控制字符、空路径成分以及越出捕获根的路径遍历都会被拒绝，不受支持的基准绝不会回退到本地目录。只有同一命名空间中精确且可用的成员才能提供目标；ASAR 成员使用其提取命名空间，包括显式关联的包外文件，字节相同也不会取代 ASAR 的出现项。不做宿主、扩展名、index、包或基名查找。独立的 HTML 文件或 Bun 资源没有已捕获的目录基准，但其符合条件的内联字节仍可使用。

内联标识绑定文档出现项和配置、标签位置、正文哈希和源码类型，源码锚点把正文偏移加到存储偏移上。内联标识既不授权原生移交，也不授权递归的 HTML 检查。

## 内联模块文件候选

`html-inline-module-file-candidates-v2` 复用本地 URL 和精确成员规则。符合条件的内联源码中的字面量静态导入、再导出和动态导入，使用其文档位置和之前的基准，并且源码必须已按脚本记录声明的类型解析。没有符合条件的导入映射时，裸名称、绝对 URL、非字面量导入和不受支持的本地 URL 都得不到目标，缺失或远程的基准也不能回退到捕获根。

上下文绑定 HTML 文档、脚本出现项、源码和命名空间，因此不同文档或基准下字节相同的内联源码保留不同的标识，并可能选中不同的文件。通过 HTML 选中外部脚本时，不会给该文件自身的模块分析附加文档上下文，它仍保持 `admitted-relative-file-v1`。这些是文件比较，带有 `link_status: partial` 和 `runtime_base_verified: false`。没有导入映射时，`module_url_identity` 仍为 `not_modeled`，同一文件的两种 URL 写法并不证明运行时的模块标识相同：[HTML 模块解析器](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier)使用脚本基准和导入映射状态，而本配置不重建这些。

## 已捕获的导入映射候选

`import-map-url-evidence-v1` 在 C++ 中解析已捕获的 JSON，并用内嵌、哈希固定的 [Ada 4.0.0 源码](../../LICENSES/ada/README.md)规范化 URL。不会运行任何上游生成器、CLI、浏览器或 JavaScript 运行时，且解析器独立于 JS 语法后端。

所有者校验顶层 `imports`、`scopes` 和 `integrity` 的对象形态。精确定义先于匹配的前缀，最具体的作用域先于较不具体的作用域和顶层导入。无效的地址成为阻断条目，阻断匹配或前缀回溯会终止解析，且没有回退。完整性声明只做清点，不验证获取或摘要；重复的已解码 JSON 键、孤立代理项，以及在 URL 规范化后冲突的键会使该映射被拒绝，而不是去猜测已丢失的顺序。

对 HTML 而言，每个常规上下文的映射都必须先于所有常规的经典脚本或模块脚本，映射按源码顺序组合，先定义者优先。靠后或穿插的声明会得到 `html_import_map_timing_unverified`，无效、外部或未闭合的映射不会悄然消失。这只是按源码顺序得到的候选：DOM 构建、CSP、modulepreload、事件处理程序和动态插入都不会被重建。

映射的键和地址使用映射声明之前的基准，而请求使用它自己脚本的基准。绝对、网络或根相对的键或作用域，在真实来源未知的情况下可能遮蔽相对请求，因此会以 `html_import_map_origin_unverified` 拒绝关联，这类映射地址也绝不会成为已捕获的文件。只有另外通过可移植已捕获文件投影的 URL，才会获得 `module_url_candidate_id`；它按请求顺序分配给每个不同的私有 URL，并绑定到其源码上下文，这类上下文会报告 `module_url_identity: capture_context_url_candidate`。这些标识不是浏览器的模块标识，也不会发布任何字符串。外部源码的文档上下文、浏览器的合并历史和完整的导入闭包仍是后续工作。

## 接口

`neverd_web_html_analyze_json(session, revision, artifact_id)` 和 `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)` 沿用现有的带长度 C ABI 与自有字符串约定。记录类别为 `scripts`、`bases` 和 `import_maps`。分页包含标识、范围、固定类别、存在标志和候选制品 ID；在 `metadata-only-v1` 下，原始属性、路径、URL、正文文本、键、作用域、地址和完整性值绝不会出现。

工作进程操作为 `web_html_analyze` 和 `web_html_records`，未知字段会被拒绝。清点不需要 JS 解析器，而解析内联标识时则返回 `capability_unavailable`。内联标识解析之后，`source_modules_analyze` 和 `source_module_records` 会自动选用 HTML 配置，其 `link_context` 只携带标识和固定状态，绝不含路径或导入映射文本。

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

这些索引仅作演示：先选择已捕获制品或成员的序号，再选择从零开始的脚本记录序号。`-source` 形式在同一会话中解析一个符合条件的内联候选或精确的外部候选，`-` 表示不关联包外资源，`-modules` 形式还会输出模块摘要以及请求、导入、导出和属性分页。完成的部分比较返回退出状态 0，不可用或已耗尽的分析返回 1。

## 预算与验证

主要的上限为：HTML 4 MiB、每个修订版 4 个缓存文档、合计 10000 条脚本和 base 记录、每个内联正文 1 MiB、记录分页 1–512。扫描失败会丢弃全部声明，链接预算失败会丢弃全部链接但保留单独受限的源码清点，内联模块链接、模块比较和导入映射规范化各有自己的计费预算。清点不可用或较早的预算失败，绝不意味着导入映射不存在。这些是协作式的逻辑上限，而不是整个进程的 CPU 或 RSS 保证，导入替换会撤销 HTML 记录和派生的内联标识。

C++ 测试对照固定版本的 JSON 检查完整的命名字符引用表，并检查词法状态、畸形输入、真实的预算耗尽、本地 URL、基准选择和导入映射解析；SDK、CLI 和工作进程用例涵盖不可变捕获、私有输出金丝雀值、包内与包外 ASAR 偏移、出现项隔离和缓存失败。构建配置的结果见[实现台账](../web-analysis-implementation.md)。

这并不能证明完整的 Electron 入口/导入闭包、DOM 等价性、运行时可达性，也不意味着完成 #716。

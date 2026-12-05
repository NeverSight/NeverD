**语言**：[English](../web-source-rewrite-profile.md) | [简体中文](web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← 文档索引](README.md)

# 可逆的 JavaScript 原始值重写

> 本页是[英文指南](../web-source-rewrite-profile.md)的精简版；导出器的失败语义和更细的验证细节留在英文指南中。

`javascript-primitive-rewrite-v1` 对一份不可变的已捕获源码应用一个显式选定的处理步骤。准入决定全部由 C++ 源码前端、绑定分析、原始值求值器和副作用分析作出；不会执行任何输入，也不使用外部 JavaScript 运行时或工具。

该配置验证局部的原始值替换。它不能证明整个程序等价，不保留 `Function.prototype.toString()` 或其他对源码的观察，不恢复原始名称，也不认证转换后的文件可以执行。已捕获的原件保持不变，结构化源码视图和可读源码恢复是另外的操作。

## 处理步骤与前提条件

| 选定的处理步骤 | 可接受的结果 | 候选语法 |
| --- | --- | --- |
| `string_recovery` | 精确的原始值字符串 | 一元、二元或不带标签的模板表达式 |
| `constant_folding` | 其他受支持的原始值 | 一元、二元或不带标签的模板表达式 |

原件必须能按显式选定的 `script`、`module` 或 `commonjs` 目标解析，并保留完整且有界的词素清单。可能存在直接 `eval` 或 `with` 对象环境时，整个处理步骤都会被拒绝。未知值、对象强制转换、调用、getter、可能的异常、副作用和包含的声明都不能授权替换。带标签的模板被排除，候选范围内的注释会使该处替换被拒绝，其余字节保持原样。

最外层的合格表达式优先选取，其子孙被记为 `covered`；被拒绝的表达式仍可能包含独立合格的子表达式，其他处理步骤的值类型记为 `not_selected`。替换结果是带括号的封闭表达式，UTF-16 码元按原样转义；负零保持可区分，NaN 和无穷大写成不依赖全局查找的算术表达式。

完整的候选结果会被重新解析。在选定子树之外，节点种类、严格模式标志、属性和子字段必须与原件一致，每处替换在 SameValue 下必须求值为同一个原始值。这也能发现自动分号插入带来的变化：`foo()\n1+2;` 不能仅因两段文本都能解析，就变成 `foo()\n(3);`。任何不一致都会拒绝整个结果，并且在保留候选之前，精确的逆向应用必须还原出原件的 SHA-256。

上限：原件、候选和逆向结果各 1 MiB，4096 条候选记录，8000000 个规划、应用和验证步骤，每个会话缓存两份结果。预算耗尽时不会发布任何候选字节，也不会发布不完整的补丁列表。

## 元数据与本地导出

`source_rewrite_analyze` 接受源码 ID 和显式指定的处理步骤。`source_rewrite_records` 每页最多返回 512 条已接受、已拒绝、已覆盖或未选定的记录，带有标识、固定的原因、范围、整份源码的哈希和验证限定。替换字节和逐个补丁的哈希保持私有，凭据只是本地求值的证据，不是认证生产方的签名。

`source_rewrite_export` 是单独的本地 C API 操作。它需要分析阶段给出的精确 `export_receipt`；该凭据绑定源码 ID、解析目标、处理步骤、各标识、整份源码的哈希和会话修订号，并且这个操作不在 MCP 和共享工作进程传输中提供。导出器会新建一个私有目录，其中有三个固定文件：

- `original.js`：由撤销操作重建并经哈希验证的精确原始字节。
- `candidate.js`：经过验证的派生候选。
- `receipt.json`：元数据、验证限定以及逆向所需的字节范围。

写入是独占、不跟随链接且有界的，并通过读回校验哈希；失败的事务只会删除它自己创建的文件。Windows 导出器在 Windows Server 2025 x64 上完成了验证；参见 [Windows 产品约定](../web-windows-product.md)。

CLI 首先打印分析元数据及其凭据：

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

Bun 路径使用 NeverD 的提取器和不可变的已解码模块字节；已有的 source map 指令仍作为保字节的证据保留，也不会为候选生成映射。

## 相关配置

[词法重命名配置](../web-scope-rename-profile.md)在完整保留这两个处理步骤及其凭据的同时增加了 `scope_renaming`，[布尔分支配置](../web-boolean-branches-profile.md)则选取已证明的布尔操作数。语句变换和更广泛的控制流去混淆不在这些配置的范围内；[Epic 验收审计](../web-epic-acceptance.md)记录了当前的准则覆盖情况。

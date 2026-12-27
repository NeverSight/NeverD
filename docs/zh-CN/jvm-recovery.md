**语言**：[English](../jvm-recovery.md) | [简体中文](jvm-recovery.md) | [繁體中文](../zh-TW/jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](../ko/jvm-recovery.md) | [Français](../fr/jvm-recovery.md) | [Deutsch](../de/jvm-recovery.md) | [Español](../es/jvm-recovery.md) | [Italiano](../it/jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← 文档索引](README.md)

# Java 类文件与 JAR 恢复

直接把文件拖进[工作台](gui.md)，就能对照源码和原始指令。

> 本页是[英文指南](../jvm-recovery.md)的精简译本，保留命令、版本覆盖、成员选择、结果状态、SDK 入口和限制；各版本的证据、验证流程和测量数据以英文指南为准。

`neverd java` 读取类文件、JAR 和附带的 UTF-8 Java 源码。引擎按输入中的类文件版本工作，无需安装 JVM。CLI、C SDK、工作进程和桌面工作台共用 `language-recovery-v1` 报告以及同一套逐方法诊断。

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## 版本覆盖

| 类文件版本 | 覆盖范围 |
| --- | --- |
| 45.0–45.3（Java 1.0 / 1.1） | 早期较短的 `Code` 长度和真实编译器输出（含栈映射表出现之前的字节码）；示例中的算术、控制流和带类型 catch 可恢复为 Java |
| 46–65（Java 1.2–21） | 每个主版本各有一个编译器类，包括原生 8、11、17 和 21 的输出；带类型 IR、逐方法 Java 提升和行为验证 |
| 66–71（Java 22–27） | 每个主版本各有一个编译器类，子集和验证方式相同 |
| 预览特性 | 自主版本 56 起，次版本号 65535 需要匹配的显式运行时版本和 `--enable-preview`；次版本号 0 选择普通字节码 |
| Kotlin 元数据 1.9.0 和 2.4.0 | 主版本 61 的类中记录了两个元数据版本；方法视图采用 JVM 语义和 Java 渲染 |

类文件版本标识的是格式，而非语言版本：45.3 头部既可表示 Java 1.0，也可表示 Java 1.1，较新的编译器也可以面向较旧的格式。识别、清单、解码、带类型提升和 Java 恢复各有独立结果；未来的主版本会产生版本诊断。正式规则见 [JVM 规范](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html)。

## 成员选择与证据

- 默认的 JAR 视图选择基础条目。指定显式运行时且主清单启用 `Multi-Release` 属性时，每个逻辑路径选择最高的可用变体，因此 Java 17 请求可以选中 `META-INF/versions/11/` 中的条目。所有物理变体连同成员路径和存储范围都保持可见，每个可读文件都有其解压后字节的 SHA-256。组件选择器可以检查未被选中的条目。归档处理遵循 [JAR 规范](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html)。
- 类的标识由输入、所属制品、物理成员、变体、请求的运行时和内部名称派生；方法使用原始名称和描述符。指令行带有方法内 PC、物理偏移、后继和已映射的 Java 行。编译器原有的行号表、局部变量表和泛型签名仍可单独获取，而渲染出的参数和局部变量名是确定性的占位符。
- 重复使用 `--dependency` 选项可提供有序的本地类文件或 JAR。组件图记录缺失的定义、有歧义的候选及其顺序；所需定义缺失或有歧义时，带类型前端会保留可赋值性问题而不下结论。反射、库加载和动态链接仍是显式的未解析边。引导方法、静态初始化器和类加载器从不执行。

## 方法视图与结果

- 字节码视图显示解码后的指令、常量池引用、按分派顺序排列的处理器和原始位置。带类型 IR 跟踪局部变量、分配与构造函数身份、合并点，以及正常和异常后继。格式错误或不受支持的方法保留自己的诊断和最后可用的视图，其他方法仍可访问。
- Java 渲染器可处理限定表达式、字段效应、构造函数、结构化分支和循环、switch 区域、单个带类型 catch，以及受支持的整数 SAM lambda 和字符串拼接。通用监视器区域、旧式子程序、复杂汇合、多处理器清理、try-with-resources 和不受支持的动态调用仍保留字节码或 IR 覆盖。
- `reconstructed_source` 行保存某个方法生成的 Java，`extracted_source` 保存附带的原始文本，`disassembly_only` 保存解码证据（可能附带带类型 IR）。组件或任务可报告 `partial_reconstruction`、`malformed`、`budget_exceeded`、`unsupported` 或 `cancelled`，并尽可能附上原因和输入偏移。Kotlin 注解保留各自的元数据版本和值，参见 [Kotlin 元数据文档](https://kotlinlang.org/docs/metadata-jvm.html)。
- 在桌面工作台中打开 **命令面板 → 查看 JVM 类和 JAR 文件…**，选择发行版本，再选择物理成员和原始方法键。标签页显示 Java、字节码、带类型 IR 和制品证据。选中一条指令会定位其源码行，选中源码行会高亮对应指令。复制作用于当前标签页，导出会创建新文件，完整报告导出包含尚未打开的标签页。

## SDK 与限制

- C 入口为 `neverd_jvm_recover_json_v1(path, options_json, stop, context)`，返回的字符串用 `neverd_free_string` 释放。工作进程操作为 `jvm_recover`，参数为路径和相同的选项。选择器包括 `release`、`preview`、`inventory`、`class`、`method`、`component` 和有序的 `dependencies`。当内容摘要、输入名称与顺序、运行时视图和准入限制都一致时，有界的进程内索引可服务连续的方法请求。
- 默认限制为：含依赖在内的输入共 32 MiB，展开后的归档 64 MiB，单个类或源码成员 4 MiB，4,096 个组件，32 个依赖，报告 4 MiB。SDK 选项可调低 `max_member_bytes`、`max_expanded_bytes`、`max_method_work` 和 `max_job_items`。
- 归档读取器支持单盘 ZIP32 帧、仅存储条目和 deflate。ZIP64 和多盘容器会给出明确诊断，嵌套归档保持不透明。全局容器错误会拒绝整个容器，单个成员的错误则保留各自独立的结果。取消会在文件和解析边界以及字节码分析期间检查。
- `unittests/jvm/fixtures` 中的测试样本记录了自有源码、编译器参数、哈希和独立的 `javap -v -p -c -s` 观测。`qualify.py` 用本地工具链重新生成它们（`--jdk8`、`--jdk11`、`--jdk17`、`--jdk21`、`--current`、`--ecj`，以及可重复的 `--kotlin`），`qualify_behavior.py` 让原始构建和恢复后的构建通过同一测试框架。生产分析只读取制品字节。

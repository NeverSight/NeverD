**语言**：[English](../model-scan.md) | [简体中文](model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](../ko/model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](../es/model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← 文档索引](README.md)

# 离线模型安全扫描

> 本页是[英文指南](../model-scan.md)的精简版，保留命令、报告字段、退出码、主要限制和经过校验的 GGUF 重建；各格式的细节和实测结果见英文指南。

`neverd scan --gguf` 检查本地 GGUF 文件或本地模型包。它以只读方式打开常规文件，并以 `neverd.model-scan.v1` JSON 报告证据。普通的 `neverd scan` 选用的是原生内存安全分析，因此模型检查必须显式加上这个开关。

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

只要文件内容带有 GGUF 文件头，文件就可以叫任何名字。模型包目录会选取其中的模型成员和已识别的配套文件；只含模型子目录的目录，则按排序顺序逐个选取其直接子包。带编号的 GGUF 分卷会归为一组，并对照其拆分声明检查。选择某个 Safetensors 分片时，读取该文件及其配套文件；要校验完整的分片映射，请选择索引文件或目录。`-o` 的目标必须是新文件，默认输出到标准输出。

在工作台中打开 **选项 → 分析 → 模型安全扫描**，选择文件或文件夹，然后点击 **扫描**。选中某一行证据即可查看其 JSON。可选的基线字段、分页、取消和报告导出，与 CLI 使用同一个工作进程操作和 C API。高级 JSON 字段接受与 `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'` 相同的选项，显式的 CLI 开关优先于内嵌选项。

## 阅读报告

模型包内的相对路径在所有主机上都使用 UTF-8 编码和 `/` 分隔符。由外部 ONNX 文件支撑的张量，其路径与它在 `members` 中的条目相同。

| 字段或视图 | 证据 |
| --- | --- |
| `artifacts` | 来源标识、格式、文件大小和与格式相关的目录细节，其中 GGUF 含字节序、版本和对齐，Safetensors 含头部哈希。 |
| `metadata`、`templates` | 带文件坐标和值摘要的 GGUF 类型化元数据，以及模板来源、变体、长度和解码后文本的哈希。模板正文和任意字符串值会被隐去。 |
| `tensors` | 模型包内的相对产物路径、精确的张量名称、声明的维度、元素数、存储类型、绝对字节偏移和存储长度。长度为 null 表示该范围未经验证。 |
| `declared_architectures`、`named_layer_tensor_counts` | 生成方的声明，以及根据带编号的张量名称部分推断出的分组。 |
| `graphs` | 显式的 ONNX 图和函数作用域、算子、输入和输出值名称、端口以及初始化器坐标。 |
| `findings`、`coverage_gaps` | 规则、类别、来源、证据、置信度和复核上下文。缺口的原因包括成员格式错误、不支持的存储、越界路径和预算耗尽。 |
| `file_bytes`、`bytes_read`、`tensor_payload_bytes_read` | 已打开的包成员的大小之和、交给读取器的字节数，以及从权重中读取的字节数。 |
| `comparison` | 针对显式选定的本地基线的计数和逐张量结果、已比较和已跳过的字节数，以及兼容性或预算方面的限制。 |

退出码 **0** 表示请求的检查已完成，且没有需要复核的发现项；**2** 表示已完成，但存在需要复核的发现项；**1** 涵盖覆盖不完整、取消、基线比较不兼容或不完整，以及输入或命令错误。请把状态、发现项和覆盖情况放在一起看；静态报告不对模型行为或训练植入的后门做任何预测。

使用 `--model-text` 可得到终端文本列表。用 `{"search":"attention"}` 搜索张量和算子，用 `graph_scope` 选择图，用 `graph_offset`（图列表）和 `offset`（匹配的节点和张量）分页。导出会写出后端序列化的 JSON，并保留 64 位偏移量。

## 检查与限制

- **GGUF** 支持小端 v2，以及小端或大端 v3。读取器校验类型化元数据、嵌套数组、名称唯一性、对齐、张量维度、存储长度，以及重叠或被截断的范围，并用独立的坐标报告填充和尾部数据。未被引用字节的默认预算为每次请求 4 MiB，可用 `--gap-bytes` 调整。
- **可选的量化检查** 在不超过 `--scale-bytes` 的已验证范围内读取完整的 Q4_0 和 Q8_0 块，并记录缩放系数为零时仍有变化的量化码。默认预算为零。
- **配套模板** 包括 `chat_template.jinja`、`chat_template.json` 和 `tokenizer_config.json`。这是有界的语法审查，扫描器不会调用任何渲染器或模型运行时。
- **Safetensors** 校验头部边界、重复键、形状、dtype 大小、连续覆盖和分片映射，并报告声明了自定义加载器或请求远程代码的配置。引用和文件名一律按数据处理。
- **ONNX** 读取 protobuf 的图、节点、端口、初始化器和函数字段，并跳过按长度分隔的权重。使用 `--onnx-external-data` 时，读取器会先校验每个本地文件、偏移、长度和打包形状，再开放对应范围；仅做清点不会读取任何外部权重字节。
- **基线比较** 默认按精确的张量名称匹配，也接受绑定到两个快照的一对一人工映射。浮点张量报告有限值的配对数和最大有限绝对差，量化张量则按序列化字节比较。两侧的每个字节都只计入一次默认的 64 MiB 权重预算，放不进预算的整个张量会被跳过。
- **资源计量** 包括每次请求 64 MiB 的元数据预算、16 MiB 的 JSON 头部上限、1 MiB 的模板上限、64 层的深度上限和 4 MiB 的序列化报告上限。默认页大小为 32，最大为 512；`--model-offset` 和 `--model-limit` 对张量、GGUF 元数据和 ONNX 节点视图分页。

要复核被重命名的张量，请在下面的选项中填入两个当前的 `snapshot_id` 值。

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

ZIP 检查点会先经过校验，只有被放行的 pickle 成员才会被解码，并受大小、工作量、膨胀比和 CRC 检查约束。Pickle 指令、全局引用和外部缓冲区引用都带有操作码和字节坐标。依赖视图记录加载器引用、远程引用和声明的依赖需求；没有验证结果的签名会标为 `present-unverified`。

## 经过校验的 GGUF 重建

选择独立的 GGUF 文件并点击 **重建 GGUF…** 按钮，或在 `--gguf` 之外再传 `--rebuild-gguf=NEWFILE`。必填的 JSON 字段 `template_policy` 取 `keep`、`remove` 或 `replace`。移除和替换默认作用于已有的内嵌 `tokenizer.chat_template` 字段，可用 `template_key` 选择具名变体，替换则使用调用方提供的精确 UTF-8 `template_text`。

重建会把每个能识别的张量以流式方式写入经过检查的对齐范围，丢弃已验证的未引用存储，并以零填充补齐。随后第二次解析会检查元数据、张量名称、维度、类型、偏移以及每个载荷的摘要。发布要求目标是支持硬链接的文件系统上的新路径，输入和输出各有 64 GiB 的上限。拆分输入、不支持的存储、被修改、取消、验证失败或审计过大，都会阻止发布。

C 入口为 `neverd_model_scan_json_v1` 和 `neverd_model_rebuild_gguf_json_v1`，两者都返回由调用方持有的 UTF-8 报告，用 `neverd_free_string` 释放。工作进程操作是 `model_scan` 和 `model_rebuild_gguf`。

各格式的规范分别维护在 [GGUF 规范](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md)、[GGML 存储定义](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py)、[Safetensors 规范](https://github.com/safetensors/safetensors)和 [ONNX 传输格式定义](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3)中。

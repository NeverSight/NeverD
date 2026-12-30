**语言**：[English](../wasm.md) | [简体中文](wasm.md)

[← 文档索引](README.md)

# WebAssembly 反编译

`neverd wasm` 把 WebAssembly 二进制模块中的函数反编译为 C。它们走与原生代码相同的流水线：先读取并校验，降级为 LowIR，再经过 MedIR、HighIR 和 HighC。

[工作台](gui.md)和 Harness 可对照原始指令与恢复出的 C。文档接口 `neverd_vm_document_json_v1` 使用 `"wasm"` 格式，以模块内的实际函数索引而非列表行号标识函数。指令 PC 是函数体内的偏移。用 `neverd_free_string` 释放报告。

```sh
python3 scripts/build.py build-release --target neverd
build-release/bin/neverd wasm module.wasm --inventory
build-release/bin/neverd wasm module.wasm --function=add --function=1 --json
build-release/bin/neverd wasm module.wasm -o module.c
```

`--inventory` 只列出函数和数据段，以 JSON 输出，不读取函数体。还原时可重复使用
`--function` 指定清单中的 C 名称或十进制索引，不可与 `--inventory` 混用。
`--json` 输出下述 SDK 报告。未选中（`selected: false`）不等于拒绝还原
（`refusal`）。即使退出码为 0，也应检查每个选中函数的结果。

不开会话时，`neverd_wasm_recover_json_v1`（`neverd/sdk/NeverDCAPISession.h`）以 JSON 报告给出同样的 C：源码；模块定义的每个函数的索引、名称、文件偏移以及可能的 `refusal`；每个数据段的字节在文件中的位置，以及活动段放入内存的地址。选项可以只读取按 C 名称或索引指定的函数，也可以只列出函数而不读取任何代码。取消探针在函数之间轮询。

原生加载器不读取的模块，在智能体会话中提供两个工具。`list_wasm_module` 分页列出函数（可按名称过滤）或数据段，小数据段直接给出字节，较大的段用 `read_file_bytes` 读取。`read_wasm_source` 分页读取整个模块的 C，或按名称读取单个函数的 C。函数多于一次读取上限（`tools/common/binary/ResourceLimits.h` 中的 `kToolsWasmWholeSourceMaxFunctions`）的模块按函数逐个读取。

### 通过命令行或 SDK 查看模块

命令行可传入 JSON 查询对象，例如 `neverd wasm module.wasm --inspect='{"part":"calls","function_index":0}'`。该选项输出 JSON，不能与 `--inventory` 或 `--function` 同用。SDK 可以把以下查询作为 `neverd_wasm_recover_json_v1` 的唯一选项 `inspect`，例如 `{"inspect":{"part":"calls","function_index":42,"limit":10}}`。查询指令时只解码指定函数，不生成 C，也不要求整个模块能放入 VM 文档。

| part | 输入和结果 |
| --- | --- |
| `summary` | 分别列出导入和定义函数数目，以及表、标签等模块统计 |
| `imports`、`exports`、`types`、`tables`、`elements`、`tags` | 分页读取对应记录。函数索引包含开头的导入函数。 |
| `slot` | 指定 `slot`，可选 `table`（默认为 0）。查询成功时返回初始函数索引和签名。 |
| `instructions`、`calls`、`exceptions` | 指定 `function_index`。PC 相对首条指令，行内的 offset 是文件偏移。间接调用保留运行时表号和类型索引。 |
| `callers` | 扫描模块定义，列出直接调用 `function_index` 的每个位置，目标可以是导入函数。保留双方索引、签名索引、PC 和文件偏移。 |
| `path` | 从 `function_index` 到 `target_index` 查找一条已知最短直接调用路径，用 `found` 判断是否找到。起终点相同则为零条边。 |
| `flow` | 从 `function_index` 指定的定义追踪实参和正常返回值，列出操作数、调用及定宽内存访问证据。 |
| `fields` | 只列出同一次追踪中的定宽内存访问。 |

例如 `{"part":"fields","function_index":2,"max_depth":2}` 向下追两层直接调用。`max_depth` 范围为 1 到 64，追踪默认一层，路径搜索默认 16 层。`via` 记录沿途各调用点的文件偏移。来源中的参数编号对应根函数签名。`address.steps` 的每次加载都会读出一个新值。例如先从偏移 8 加载地址，再从该地址的偏移 16 读取，不能合并为偏移 24。整数运算记录常量的操作数序号和位模式，按指令宽度回绕。内存指令的 `displacement` 单独处理。若 i32 地址中能识别出一个按常量缩放的操作数，访存行会额外提供 `indexed`。`base`、`index`、`stride` 分别表示基址、下标和字节步长，计算结果再应用 `displacement`。无法排除乘法或加法回绕时，`may_wrap` 为真。即使步长与访问宽度不同，仍可用这些信息检查地址计算。可按函数、偏移和调用上下文将 `computed` 关联到对应的操作数行。字段仅为候选，工具不推定结构体名称、别名关系或写入后的内存内容。批量内存操作可在 `instructions` 查看。

`complete` 只说明分页进度。用 `analysis_complete` 判断遍历覆盖情况，用 `unresolved_address_roots` 查看有多少次访问无法追溯到参数、全局读取或整数。控制流汇合处可能丢失来源，过长的链标为 `truncated`。间接调用计入 `indirect_sites`，不生成直接调用边。追踪时遇到导入、间接调用、递归或达到深度及工作量上限，在该调用点停止展开，保留调用者证据，未解析的返回值标注来源调用位置。子函数无法解码时保留诊断，不推断其访存。路径未找到只针对检查过的直接边。分支和异常处理路径只表示可能性，无法据此断言指令实际执行。

`flow` 和 `fields` 在单次请求内复用函数摘要。`summaries_built` 记录成功构建次数，`summary_hits` 记录实际复用次数，`bodies_read` 包含复用后的实例。可用 `"reuse_summaries":false` 做诊断对照。每次调用都重新绑定实参，分别记录新读取和返回值，重放也会消耗工作量。关闭复用可能提前达到工作量上限。分支汇合只保留所有可达前驱都认可的来源。循环入口值需要所有回边都保持它不变。重新读取同一可变地址无法证明读出的值相同。

`base_max` 和 `index_max` 表示计算发生时的无符号上界，包含端点。`scale_may_wrap` 只描述乘法，`may_wrap` 同时覆盖乘法和加法。上界可来自掩码、移位、无符号比较、可验证的循环条件和直接调用的实参。4294967295 表示 i32 的范围没有缩小。实参和返回值行也可能提供更窄的 `unsigned_max`。范围证明不能确定对象身份、实际分配大小或访存是否合法。

`flow` 的间接调用始终保留 `resolution: runtime`。对于常量槽位或至多 32 个槽位的范围，`initial_candidates` 列出初始表中签名匹配的候选，掩码可以排除区间内不可能的槽位。空槽、未知槽及签名不匹配等情况可查 `initial_issues`。`initial_lookup` 区分常量、有限范围、范围过大和工作量受限。导入表和运行中发生修改的表可能指向其他函数，这些候选不参与直接调用图。

分页参数 `offset` 和 `limit` 按当前视图的行计数，下一页使用 `next_offset`。仅当已知不可变 i32 导入项 `env.tableBase` 的值时，才给 `slot`、`elements` 或 `flow` 提供 `table_base`。未解析槽位不会绑定到相邻函数。请求导入函数的函数体会明确失败。

## 组成

| 部分 | 所在文件 | 职责 |
|---|---|---|
| 模块读取 | `lib/loader/Wasm/WasmModule.cpp` | 读取版本 1 模块的每个段、常量表达式和名称段 |
| 代码读取 | `lib/loader/Wasm/WasmCode.cpp` | 按规范的算法校验每个函数体，记录每条指令的操作数栈高度、所在块和跳转目标 |
| 查询 | `lib/pipeline/WasmAnalysis.cpp` | 查找直接调用路径，按调用位置追踪带类型的操作数和内存访问 |
| 降级 | `lib/lift/Wasm/WasmLowering.cpp` | 把一个校验过的函数降级为 LowIR |
| 恢复 | `lib/pipeline/WasmRecovery.cpp` | 构建模块的映像，降级每个函数并输出 C |

遇到格式错误的模块，或读取器不支持的提案，读取器都会明确报错，说明出错位置和原因。读取器的限额在 `neverd/loader/Limits.h`，映像的限额在 `neverd/pipeline/Limits.h`。

## 读取器接受的内容

- WebAssembly 1.0 二进制格式。
- 符号扩展指令。
- 不陷阱的浮点转整数。
- 多值块类型。
- 批量内存的数据计数段和被动段。
- 导入和导出的可变全局变量。
- 引用类型的表，以及由函数索引组成的元素段。
- 64 位内存。
- 扩展常量表达式：常量之间的整数运算，以及一个全局变量加或减一个常量。
- 标签（读取器会记录）。

以下内容会被拒绝并给出说明：

- 垃圾回收类型。
- 带初始化表达式的表。
- 对全局变量做乘法、组合两个全局变量或减去全局变量的扩展常量。
- 使用未列出的 SIMD、原子或异常处理指令，以及尾调用、类型化函数引用、引用指令或表指令的函数体。

## 函数表初始槽位

模块读取器的 `initialTableFunction` 按指定的 funcref 表和初始槽位返回函数索引。主动元素段按模块顺序写入，后写入的值优先。若未解析的偏移可能覆盖该槽、引用为空或没有目标，查询返回诊断。调用方可提供已知的导入 i32 全局变量值作为段基址。间接调用仍读取运行时表并检查签名。

## C 的写法

### SIMD 子集

向量参数、局部变量和块值按从低到高的顺序拆成四个 i32。直接调用和间接调用使用相同顺序，间接调用仍检查原始 WebAssembly 类型。单个 v128 返回值在 C 中表示为 `unsigned __int128`，分析时低 64 位放入 x0，高 64 位放入 x1。编译此类输出需要编译器支持 128 位整数。向量全局变量暂不支持。

支持 v128 常量、加载和存储、load32_zero、load64_zero、8、16、32、64 位广播加载和单元素读写、按位取反、与、与非掩码（ANDNOT）、或、异或、bitselect 和 i8x16.shuffle。i32x4 和 f32x4 都支持广播、提取和替换单个元素以及加减乘。i32x4 支持相等比较、移位和提取符号位掩码。支持将 i8x16 扩宽至 i16x8、将 i16x8 扩宽至 i32x4，可取低半或高半并做符号扩展或零扩展。f32x4 支持除法、平方根、取绝对值、翻转符号、有序大小比较，以及与有符号或无符号 i32x4 之间的转换。饱和截断逐元素应用标量范围和 NaN 检查。另支持 i64x2 相等比较、元素提取和将低两个 f32 元素提升到 f64x2。

向量访存仅支持非共享的 wasm32 内存 0。首次写入前检查完整范围，零扩展加载只检查实际读取的四或八字节。对齐值仅为提示。其余 SIMD 指令返回诊断。

### 函数名

函数名按以下顺序取模块给出的名字：

1. 名称段。
2. 导出名。
3. 导入函数取字段名；模块名不是 `env` 时加上模块名前缀，例如 `wasi_snapshot_preview1_fd_write`。
4. 否则为 `funcN`。

导入函数如果与 C 库函数同名，也加上模块名前缀：`env.puts` 写作 `env_puts`，并按其 WebAssembly 类型声明（`int32_t env_puts(int32_t)`），因为它是宿主提供的函数，而不是 C 库的函数。全局变量取导出名或导入名，否则为 `globalN`。模块定义的函数或全局变量与 C 关键字或 C 库头文件中的声明同名时，按原生映像的同一规则改名。签名不被 C 接受的 `main` 改名为 `main_<地址>`。

模块内部定义的函数若与 C 库函数同名，生成的 C 使用单独的标识符，即使只选择调用方也保留模块签名。函数清单和 `--function` 仍使用原有查询名。

类型与数值：

- `i32`、`i64`、`f32`、`f64` 分别对应 `int32_t`、`int64_t`、`float`、`double`。
- 函数参数按模块中的顺序命名为 `a0`、`a1` 等。
- 整数运算按回绕处理；比较和除法的有无符号取决于指令本身。
- 移位和循环移位的位数按 WebAssembly 的规则取模。

陷阱：

- 除以零、`INT_MIN / -1`、以及对 NaN 或越界值做浮点转整数，都按 WebAssembly 的规定陷阱，写作 `__builtin_trap()`。`INT_MIN % -1` 的结果是 0。
- `unreachable` 写作 `__builtin_trap()`。
- 饱和转换会截断到范围边界，NaN 转为 0。

浮点：

- `min` 和 `max` 传播 NaN，并且 -0 小于 +0。
- `nearest` 四舍六入五取偶。

线性内存与全局变量：

- 内存 0 按普通内存放在地址 0。访问时把 32 位地址零扩展后加上指令的偏移。
- C 中的数据是实例化完成时内存 0 的内容。模块自己定义的内存初始全为 0，因此其初始页是 0，再由偏移为常量的活动数据段覆盖（后面的段覆盖前面的段）：静态存储区（`.bss`）中的变量在 C 中是值为 0 的对象。导入的内存只有数据段的字节是已知的，其余字节属于宿主，在 C 中没有值。
- 内存的页数是一个 C 变量（取内存的导出名或导入名加 `_pages`，例如 `memory_pages`，否则为 `memory0_pages`）。`memory.size` 读取它。`memory.grow` 在申请的页数不超过内存最大值时增加页数并返回原来的页数，否则返回 -1。实际的引擎也可能拒绝未超限的申请，C 中则从不拒绝。
- `memory.copy` 对应 C 库的 `memmove`（包括区域重叠的情况），`memory.fill` 对应 `memset`，地址的取法与普通读写相同。
- 初值为常量的全局变量，在 C 中是带该初值的全局变量。
- 导入的全局变量声明为 `extern`，作为另一个模块的存储。
- 初值来自导入全局变量的全局变量，在 C 中没有初值，C 按地址读取它。

表与间接调用：

- 每张表对应三个 C 对象：槽（`table0`）、每个槽的类型标识（`table0_types`）和表的大小（`table0_size`）。类型标识是与该类型相同的第一个类型的索引。
- 模块自己定义的表，初值由其活动元素段填入，槽中存放 `&函数`。如果某个元素段的偏移不是常量，这张表在 C 中没有初值。导入的表，其三个对象声明为 `extern`，作为另一个模块的存储。
- `call_indirect` 在索引不小于表的大小、或槽的类型标识与调用的类型不同（空槽没有类型）时，按 WebAssembly 的规定陷阱；否则按调用的类型，把槽中的函数当作函数指针调用。三个对象都在调用时读取，因此宿主修改表，调用的目标也随之改变。

每个函数的 `neverd.entry` 注释给出载体为它分配的地址：2^32 加上其第一条指令的文件偏移左移 16 位。

### 整数原子操作

wasm32 内存 0 支持原子加载、存储、加减、交换和比较交换。读改写返回旧值。窄操作截断输入并零扩展结果。编码必须指定自然对齐，运行时地址未对齐或越界时先触发陷阱。指令视图保留访问宽度和顺序一致性内存序。尚不支持等待、通知、栅栏及按位原子更新。

## 未反编译的函数

降级无法读取的函数不会出现在 C 中，模块的其余部分照常反编译。`neverd wasm` 在输出开头逐一列出这些函数，包括函数索引、代码的文件偏移和原因：

```c
/* neverd.not-decompiled: init (function 7, code at file offset 0x1A3): WebAssembly lowering: memory.init (FC08) is not lowered yet */
```

## 旧版异常处理

读取器校验导入及定义的异常标签和旧版 try、catch、catch_all、throw、rethrow、delegate。局部显式抛出可把标量参数传给已知处理程序。捕获全部异常时丢弃参数。陷阱不会进入 catch。

受保护调用使用分析用 ABI，执行生成的 C 需要兼容的宿主。保存普通返回值后，`__nd_wasm_take_exception` 取走调用的异常标识。零表示正常返回。否则 `__nd_wasm_matches` 按顺序匹配标签，`__nd_wasm_payload_*` 读取参数。重抛保留原始异常标识。委托按照深度跳过处理程序。未匹配的标识交给不返回的 `__nd_wasm_resume` 继续传播。

显式抛出逃逸到函数外、导入标签可能互为别名或重抛缺少原始标识时，输出带文件偏移的拒绝原因。

## 限制

- 以下内容尚未降级：有多个返回值的函数、`memory.init` 和 `data.drop`、对内存 0 以外的内存或 64 位内存的访问，以及 v128 全局变量、局部变量和全局变量及块类型中的引用值。
- wasm32 的内存 0 上，`memory.copy` 和 `memory.fill` 在写入前检查完整范围。长度为零时仍检查各个端点，但跳过 C 库调用。普通标量读写仍省略 WebAssembly 的边界检查，越界访问在 C 中是未定义行为。
- 线性内存位于地址 0，因此 C 中的指针就是模块的 32 位地址。这份 C 用于阅读，只有在这些地址已映射的环境中才能运行。不访问内存的函数可以直接编译运行：测试会用规范给出的值检查它们，并确认每个陷阱都以非法指令或断点结束程序。
- 名称段中的局部变量名、标签名和类型名不会读取。
- 映像最多映射 64 MiB 内存，按地址顺序逐段映射（`kMaxWasmMappedDataBytes`），之后的段在 C 中没有值。
- 表的槽数取其最小大小，最多映射 `kMaxWasmMappedTableElements` 个；宿主把表扩大到超出这些槽的情况不在模型之内。

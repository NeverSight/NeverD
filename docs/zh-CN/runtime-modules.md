**语言**：[English](../runtime-modules.md) | [简体中文](runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← 文档索引](README.md)

# 显式二进制模块与调试信息

> 本页是[英文指南](../runtime-modules.md)的精简版；完整契约、上限和全部操作请见英文指南。

`NeverDModules` 维护一份与格式无关的清单，登记调用方提供的二进制与调试文件；系统文件和私有构建的模块使用同一接口。准备可以即时或延迟进行，调试身份严格校验，来宾映射具有事务性，资源可在经过验证的 CPU 停止点修复。C SDK、Python 绑定和 JSON Lines CLI 共用持久执行接口，支持 `buffer` 和 `linux-kernel` 两种环境。Windows 驱动与 Ring3 适配器各自独立。

## 声明并准备输入

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

[配置模式](../../resources/modules/schema/modules.schema.json)约束此文件。显式的绝对基准目录用于解析相对路径。注册不访问任何文件，因此文件可以稍后再提供；未知字段、重复 ID、无效策略和过多声明会在读取任何文件之前失败。

`prepareEager()` 把所有即时声明作为一次清单更新来准备，只要有一个输入失败，整批都不会发布。模块的 `load` 覆盖默认值 `eager`，`lookupSymbol(id, name)` 会按需准备其模块；这些操作都不会映射来宾地址空间，也不会运行初始化。`reviseUnprepared(id, image, optionalDebug)` 修正输入从未发布过观察结果的声明，`attachDebug` 为现有观察结果追加调试信息，`moduleOptionsFromFile(path)` 读取有大小上限的 JSON 文件，并用其 `base_directory`（否则用该文件的父目录）解析相对路径。

## C SDK 与模块 CLI

包含 [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h)。`neverd_module_set_t` 是进程内的不透明 64 位标识（0 无效，且绝不复用），不需要反编译会话或 CPU 模拟。`neverd_module_set_create_v1` 接受大小精确的带版本结构，`neverd_module_set_from_file` 读取具名配置，其余操作（`add_json`、`revise_unprepared_json`、`prepare`、`prepare_eager`、`attach_debug_json`、`inspect_json`、`lookup_symbol_json`、`destroy`）都带有 `neverd_module_set_` 前缀。失败时返回 0 或 NULL，并附带归调用方所有的 UTF-8 诊断（最长 64 KiB）；JSON 结果同样归调用方所有（最大 64 MiB），均用 `neverd_free_string` 释放。对同一清单的并发操作会报告忙碌。

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

CLI 只调用这些函数：`inspect` 报告声明而不准备输入，`validate` 准备即时输入，`lookup` 只准备被查询的源。退出码 0 表示成功或命中，1 表示配置无效或操作失败，2 表示查询成功但无匹配；JSON 输出到 stdout，诊断输出到 stderr。

## 文件身份与生命周期

准备时会读取有大小上限的源字节并保留私有只读副本，因此解析、延迟的符号读取和后续执行共用同一份快照。替换调用方的文件不会改变已准备的观察结果，副本会随最后一个观察结果一起删除。`ModuleImage` 提供原始字节、不可变的 `BinaryImage`、SHA-256 标识和调试提供者，不拥有任何来宾、进程、会话、CPU 或 OS 对象，而 `ModuleInstance` 提供特定于执行的绑定。调用方必须串行化操作；不会运行任何主机库，也不会下载任何文件。

## 显式调试文件

`debug.kind` 选择 `pdb`、`dwarf` 或 `map`。没有声明时模块只含映像，绝不搜索构建路径和相邻文件。已声明的配套文件具有权威性，也绝不回退到其他格式：PDB 使用共享的 PE/PDB 身份加载器，拆分 DWARF 保留配套文件的信任，MAP 只提供名称，不含经认证的 ABI 或布局声明。`attachDebug(id, input)` 发布共享同一二进制快照的新观察结果，附加失败则不改变任何状态。`lookupSymbol()` 返回原始映像地址和符号种类，绝不返回隐式选择的来宾地址，有歧义的名称会失败。符号名称和调试信息的存在都不授权原生执行。

复用同一份已准备的 Linux 内核时，前八次有效的名称查询会扫描映像表。如果表非空且总条目数未超过符号上限，第九次查询会建立名称索引。每个映像符号、导出项或恢复出的代码导出项额外使用两个 32 位索引项，单独计入内存开销，不计入保留的源字节。索引记录条目位置。每次查询仍会核对完整名称，拒绝地址或类型冲突，并选取匹配项中最小的非零大小。即使未命中，整张表仍计入查询上限。附加调试信息后生成的快照独立计数。

## 检查与上限

`inspect()` 和 `moduleSetJSON()` 从不物化延迟输入，并报告路径、加载策略、准备状态、大小、哈希、格式、原始基址、CodeView 身份和提供者能力。`debug_loaded` 表示提供者已成功加载，而 `debug_identity_verified` 目前只适用于匹配的 PDB。默认值为 256 个模块、每个映像 256 MiB、每个调试文件 512 MiB、保留的源字节共 1 GiB，以及每次查询 1000000 个符号观察结果；`limits` 可设置不超过模式上限的有限值，配置 JSON 限制为 2 MiB。

## 执行模块实例

`NeverDEmulationModules` 提供 `ModuleBindings`、`ModuleBinding`、`ModuleInstance` 和共享的资源请求路径，不依赖 Windows。绑定会指定一个资源、一个实例 ID、来宾名称、作用域、地址空间以及可选的基址和范围，声明它不读取任何文件。`materialize(batch, builder)` 先准备好每个观察结果和映射计划，再一并发布 RAM、实例状态和导出，`adopt(batch, validator)` 让环境对其已拥有的映射固定观察结果。没有默认的 OS 加载器：重定位、导入、特权和运行时数据的知识都由调用方的构建器负责。由 `lookupSymbol(instance, name)` 或 `lookupExport` 得到的导出地址只是元数据，不授予读取或执行权限。

## 资源请求与发布

`requestModule`、`requestDependency` 和 `requestAddress` 为每个绑定所有者创建一个待处理请求。只有覆盖该访问的、已声明但未映射的范围才会指明模块 ID，未知地址保持为不带猜测文件名的 `UnmappedCandidate`，已完全映射的内存（含保护失败）绝不会被重新归类为缺失模块。`supply(token, batch, builder)` 在任何文件 IO 之前验证所有者、版本和序号；提供失败会保留请求和状态，成功则一次性消耗令牌，已映射的实例绝不会被替换。`resolveModuleRequest` 在停止边界上只运行一次解析器，绝不启动执行、下载文件或搜索主机目录。`ModulePublicationPreparer` 和 `ModuleMappingFinalizer` 让适配器准备元数据并链接整批内容，`ModuleExport::Forwarded` 标记由环境解析的外部目标，`AddressSpace::prepareMappings` 无需临时可写映射即可发布最终权限，而源、链接或补丁准备失败时不会发布任何内容。

## 经验证的 CPU 资源停止

`BackendHooks::ResourcePause` 是可选的纯准入策略，不得进行文件 IO、解析模块或执行 CPU。只有随后带类型的 `ExecutionExitKind::ResourcePause` 才会发布最终的后端验证，而 `ResourcePause` 记录故障、访问、实际的 `ResumePC`、重启种类和完整的所需权限掩码。软件 Unicorn 适配器会在后端返回后核对状态和实际 PC，再报告可恢复的资源请求。

x86 和 x64 支持在取指边界、标量整数 MOV/MOVZX/MOVSX/MOVSXD 加载及单次 `REP MOVSB` 字节迭代处暂停。ARM64 支持在对齐的 PC 取四字节指令，或重试一次自然对齐且不写回基址的 LDR/LDUR 系列整数加载。有符号加载按源数据宽度检查。成对、向量、独占、存储和未对齐读操作不在 ARM64 可重试范围内。受检 ARM64 仍使用架构预检。权限错误、MMIO 或模型失败以及终止故障保留原有处理方式。

暂停挂起期间会拒绝 CPU 修改和快照，`ExecutionSession::acknowledgeResourcePause()` 保留一个强制的续行 PC，下一次运行必须使用它。`ExecutionEnvironment::prepareExecution` 完成适配器元数据，`ExecutionEnvironment::prepareCPUEntry` 在每次进入 CPU 之前刷新已提交 RAM 的 OS 投影，`SessionModelHooks` 则通过 `Stop`、`Emulate` 和 `Defer` 增加独立的 OS 准入边界。

## 跨暂停的时间策略

`ExecutionBudget::create()` 保持绝对截止时间策略，`createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` 通过 `enterWork()` 作用域累计活动工作时间，因此停止的间隔不消耗时间。指令和事件额度会保留，且永不补充。这并不是对任意主机回调的严格墙钟上限。

## 持久执行 C API

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) 提供 15 个独立于分析会话的执行导出。大小精确的 `neverd_execution_options_v1` 包含 `struct_size`、有效的 `module_set` 句柄和必需的 `configuration_json`，调用方销毁该句柄后，执行仍保有其源状态。配置包含显式的 `environment`，以及可选的 `run` 控制项和 `bindings`。`buffer` 类型接受调用方提供的指令和数据字节，无需 OS 加载器。[`linux-kernel`](linux-kernel.md) 环境可运行内核函数和模块。指定未知类型会报错。

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

区域必须是非空、页对齐且互不相交的 RAM 范围，且位于内存上限之内；其 `permissions` 包含互不重复的 `r/w/x/u` 字母，`bytes_hex` 初始化有界的前缀。创建会映射初始 RAM，但不执行任何内容。到达 `stop_pc` 时，若已选择则产生 `stopped` 阶段，可选的有限调用计划需要 `stack_base`、`stack_size` 和 `return_pc`。

| 操作 | 契约 |
|---|---|
| `create_v1`、`destroy` | 保留或释放一个工作负载；过期或类型错误的标识会失败 |
| `run_json` | 驱动运行直到下一个事件；失败的来宾是有效报告，而 API 失败返回 NULL |
| `state_json`、`request_pause` | 可在运行期间调用；暂停是协作式的 |
| `resume` | 从 Paused 变为 Ready，不执行也不补充配额 |
| `inspect_json`、`instances_json` | 状态和已发布实例的停止快照 |
| `declare_binding_json`、`supply_json` | 声明一个实例，或提供保留的令牌 |
| `invoke_json` | 以显式 ABI 安装一次有界调用 |
| `read_memory`、`write_memory` | 调用方拥有的有界缓冲区；终止的运行拒绝写入 |
| `lookup_symbol_json` | 返回已映射实例的来宾地址；无匹配仍算成功 |
| `command_json` | 验证一个命令信封，并通过相同的原语分派 |

所有操作名称都带有 `neverd_execution_` 前缀。调用期间输入只是借用，错误和 JSON 结果是用 `neverd_free_string` 释放的、归调用方所有的字符串。其他并发操作（包括调用期间的 destroy）会返回忙碌，而 `state_json` 和 `request_pause` 跳过忙碌保护。通过模块 API 添加源不会改变任何来宾实例，也不会恢复 CPU。缓冲区映射器只接受固定链接地址的映像，不含导入、重定位或重基址请求，OS 重定位、导入和模型策略属于单独注册的适配器。禁用 CPU 模拟时，这些导出仍可链接，并报告执行已禁用（见[禁用功能的构建说明](../testing.md#runtime-module-resources-and-persistent-buffers)）。

## 交互式执行 CLI

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

CLI 先发出一条带初始停止快照的 `created` 记录，然后每个 stdin 行读取一条 JSON 命令；`--modules` 可选。每条命令需要非空的 `id` 和一个 `op`，响应带有该 ID、`schema_version: 1`、`ok: true` 和一个 `result` 对象。ID 只用于关联响应，绝不取代资源请求的令牌。操作失败时发出 `ok: false` 和 `error` 字符串，并保留工作负载。CLI 把原始字节转发给 `neverd_execution_command_json`，因此只有 SDK 负责准入和分派。

| `op` | 附加字段 |
|---|---|
| `state`、`pause`、`resume`、`run`、`inspect`、`instances`、`modules`、`quit` | 无 |
| `declare` | `binding`：一个模块实例对象 |
| `supply` | `supply`：保留的 `token` 和 `bindings` 批次 |
| `invoke` | `invocation`：下文所述的有限调用对象 |
| `read` | `address`、`size` |
| `write` | `address`、`bytes_hex` |
| `lookup` | `instance_id`、`symbol` |
| `module_add`、`module_revise` | `module`：与模块 C API 相同的源输入 |
| `module_debug` | `module_id`、`debug`：显式的配套文件描述符 |

收到上一条响应后，再发送下一条相关命令：

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

使用上面的配置时，原始 Win64 函数把两个参数相加并返回 42。遇到 `awaiting_resource` 事件时，添加或修正源，用该事件的确切令牌和显式绑定发送 `supply`，然后再发送一次 `run`。

一次 `run` 在工作线程上执行，使 `state` 和 `pause` 保持可用，因此响应可能乱序到达，必须按 ID 匹配。`quit` 或 EOF 会请求协作式暂停并释放两个句柄，不会隐式恢复或重试。退出码 0 表示传输会话成功，因此应从 `result.state` 读取来宾结果；启动或 IO 错误的退出码为 1，可恢复的命令错误会使会话结束时的退出码为 2。

## 共享的执行 JSON 协议

C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) 编解码器位于 `NeverDEmulationWorkload`，是持久 C API 与 CLI 共用的协议边界，`executionRunOptionsFromJSON` 只解码控制选项。

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

时间策略为 `active_work` 或 `absolute_deadline`，解码它既不创建也不重置预算。`executionSupplyFromJSON` 只接受 `token` 和 `bindings`，令牌由 `owner`、`version` 和 `sequence` 构成。`guestInvocationFromJSON` 需要显式的入口和标量 ABI，包括 `win64`、`sysv_amd64`、`aapcs64` 和[两种 i386 内核调用约定](linux-kernel.md#调用-i386-内核函数)。`linux_kernel_i386` 使用 regparm(3)，`linux_kernel_i386_cdecl` 将全部参数放在栈上，可用于整数变参。两种约定的来宾地址和参数槽均为 32 位。参数中用 `{"u64":"0x1234567800000001"}` 声明 64 位整数，调用对象中的 `"return_u64":true` 表示合并两个返回字。为避免拆分双字而跳过的寄存器槽也计入 64 个字的上限。空的 `instance_id` 选择绝对来宾地址，非空则使 `entry` 成为 RVA，缓冲区指针使用 `buffer` 和可选的 `offset`。所有输入至多 2 MiB，未知或重复字段、小数和 uint64 溢出会明确失败，无符号字段接受 JSON 整数或十进制/`0x` 字符串。编码器返回 `schema_version: 1`，并把每个 uint64 值写成十六进制字符串。

## 持久工作负载与环境

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) 持有一个 CPU、一个 `ExecutionSession`、预算、模块实例表和一个 [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h)。环境拥有规范的 OS 对象和阶段状态，只有运行本身执行 CPU，因此环境不得替换钩子、运行另一个 CPU 循环或确认资源停止。运行在创建时验证阶段清单和调用方的 `PauseStages`，`StageBoundary` 仅在被选中时暂停。同步生命周期如下：

- `create` 对环境初始化一次并返回 `Ready`。
- `run` 要求处于 `Ready`，并返回 `Paused`、`AwaitingResource`、`Completed` 或 `Failed` 事件。
- `resume` 把 `Paused` 变为 `Ready`。
- `supply(token, bindings)` 或成功的 `resolve` 把 `AwaitingResource` 变为 `Ready`，且不执行来宾指令。
- `Completed` 和 `Failed` 拒绝恢复、提供以及来宾内存修改。

文件准备失败会保留待执行的动作和请求，因此修正输入不会重复已完成的工作。修复成功会确认停止并从 `ResumePC` 继续，无效输入或令牌会保留请求以便重试，不可恢复的失败和预算耗尽会终止运行。`state` 和 `requestPause` 是线程安全的，其他所有调用都需要调用方串行化。

## 选定阶段的有限来宾调用

`ExecutionRun::invoke(GuestInvocationRequest)` 在暂停于选定阶段时启动一次调用，并在不执行指令的情况下返回 `Ready`；随后由 `run`、资源提供、用户暂停和 `resume` 驱动它。请求给出显式的 `IntegerCallingConvention`、绝对来宾 `Entry` 或 `InstanceID` 加 RVA、标量参数、有界缓冲区和有限的上限，且不会猜测任何文件地址或 ABI。环境的 `planInvocation` 提供私有的、已映射的 RAM 栈和可执行的返回边界，`beginInvocation` 进入嵌套帧，到达保留的返回点时由 `finishInvocation` 恢复所有权。随后运行返回 `Paused`，原因为 `InvocationComplete`，并附带含有标量返回值、缓冲区和计量信息的 `GuestInvocationResult`。安装后失败、返回不平衡、上限耗尽或来宾终止性故障会终止工作负载，而不是恢复到更早的 CPU 快照。

## 验证

使用 `NEVERD_ENABLE_CPU_EMULATION=ON` 和 `NEVERD_ENABLE_DRIVER_EMULATION=OFF` 构建，以测试独立的 CPU 边界。`NeverDModuleTests` 和 `NeverDModuleCAPITests` 覆盖文件资源和纯 C 边界，`NeverDExecutionRunTests`、`NeverDExecutionRunJSONTests` 和 `NeverDExecutionCAPITests` 覆盖恢复、有限调用和严格的 JSON 准入，`NeverDExecutionCAPIDisabledTests` 和 `NeverDExecutionSDKDisabledTests` 覆盖禁用构建。这些检查不能证明存在 OS 环境或 Ring3 运行时。

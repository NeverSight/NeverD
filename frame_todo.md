# 栈帧与调用恢复：临时交接

## 当前交接：HighC 和 LLVMC 的栈对象、短调用和共享显示

先看这一节。下方“分支对照”和“上一阶段”保留当时的记录，**不是待办清单**。`267978e5a5` 与 `b7cc731404` 是中间对照，`c6a0c04dbb` 修复了下文的 PowerPC 回归。之后主线合入了另一组帧恢复和异常处理改动。复验时从同一集成点取出修前、修后版本，不能把主线带来的变化算作本次修复。

### 先看这里：本次实测和接手顺序

**从哪里接手**：请用 [`11d9e6606b`](https://github.com/NeverSight/NeverD/commit/11d9e6606b072f9de808bb0005a8ff1e85336517) 或包含它的版本。这里已接入 `dev` 的 [`f740f4d79d`](https://github.com/NeverSight/NeverD/commit/f740f4d79d65dc3b33748cd8861a09b2bda76398)。以下是该版本的本地 Release 结果。下方第一张表已更新到这次实测值。三平台工作流只验证了 `db5fc86227`，见“Windows 终端附加测试”。

- **与上一轮的区别**：相对 [`61ef0477e3`](https://github.com/NeverSight/NeverD/commit/61ef0477e369e944ffd1beeb0c65a0fbb644920f)，47 个入口 × HighC / LLVMC × 默认 / 完整布局 × 两套 Clang 参数，共 376 项。372 项连栈的六项组成也没变，4 项减少 16 字节，没有增加。四处栈变化都来自合入 `dev` 的栈槽生命周期判断，不另算为裁边收益。单独回编均为 47/47；整文件不套用单函数证明。
- **`0x12AE0` 更新**：原 PE 为 280 字节。单独默认布局两路从 296 回到 280；完整布局和整文件仍是 296。拆分依赖早期借用、后续整字使用和中间的零值条件。取消借用证明或将证明覆盖的尾部缩短一字节时，F5 仍保留完整记录。默认 C 仍声明 12 个对象，包括 16 字节未观察尾段。Clang 优化后的局部区从 152 降到 128，机器对齐从 8 增到 16，调用区 80、压栈 56 不变。不要把 24 字节的机器局部差额当成可直接从 C 记录删除的空间。
- **与原 PE 比较**：单独用 `-O2`，默认布局有 5 个入口共 7/94 项更大，完整布局有 9 个入口共 14/94 项更大。这些超出项的局部区与调用区之和仍未超过原固定区。驱动只作静态分析和对象回编，未链接、加载或运行。
- **复验范围**：241 个帧用例、75 项交叉回归、10 项异常作用域、29 项 ARM32 和 51 项 AArch64 测试均通过。Qt 库视图 82 项、源变量类型 27 项通过；94 页 F5 与同布局 CLI 栈一致。切换 Intel / AT&T 后机器码和栈一致：CLI 384 对、F5 376 对。跨架构 23 个目标、558 对普通样例，554 对同栈、4 对缩小。另在 macOS 和 Linux 各执行 120 份合成样例，每份 1,024 组输入。各组有重叠，不相加。
- **复跑记录**：前一版 `61ef0477e3` 在本机出现编译子进程超时。保留原二进制和时限，合成用例优先使用系统 Clang，完整复跑 236/236；驱动回编一直用 Clang 22.1.6。不要把本地超时和下方 Windows 终端三项失败混为一谈。

- **复核栈**：先按下方“回编命令”测 `0x12270`。默认 HighC / LLVMC 为 376 / 392 字节，完整布局 392 / 392，原 PE 为 392。不要把内部字段间距当作无用前缀。
- **继续开发**：先复现 Win64 标量浮点形参问题，确认调用方与被调方的传参位置，再处理 Linux 未知导入。两份最小复现都不需要驱动。
- **合流时注意**：`PipelineCallAbi.cpp` 同时保留内核声明读取和 Thumb 实参查询。先收集浮点返回值需要的签名，再判断哪些被调用方只用于判定栈对象借用，不要把这些函数当成普通签名来源。

#### 前几轮的合流记录

**合流复验**：在 `dev` 的 [`6ae09cab6c`](https://github.com/NeverSight/NeverD/commit/6ae09cab6c092cd62bc900d211ea06e22b8e12fd) 上保留异常处理的新成功分支，同时缩短临时实参记录的生命周期。无返回值的调用结束后，不让记录占着下一次调用的空间；仍需取结果的调用必须先读完结果。对照只还原上游的生成逻辑，10 项测试中 3 项未通过。修复后在 [`97e3e3b853`](https://github.com/NeverSight/NeverD/commit/97e3e3b853afc07afe35dfcbd3f3c3e992a562d8) 重新构建 Release，同一组 10/10 通过。

- **栈**：47 个入口 × 两路 × 两种布局 × 两套编译选项，共 376 份。与下表复验点逐项比较，栈总量和六项组成全部一致，不是说每份都与原 PE 等大。逐函数两路都是 47/47。整文件另算：HighC 有 47 个符号，LLVMC 有 46 个；导入跳板 `0x12F20` 单独导出回编为 0 字节，不能从整文件缺少该符号推断栈为零。188 份独立 C 文件中，18 份文本和表格所用版本不同；分别核对两套参数的 COFF，去掉时间戳后内容一致。复查了 94 页 F5、236/236 项帧用例和 23 个目标的 558 对普通样例。
- **Linux x86-64 的 `stat`**：`FrameRegion` 新增了地址对齐约束，读取边界时改用 `Begin` 和 `End`。不要因为导入分析暂时标记了 `BorrowAlignment` 就一律禁止拆分，也不要把该标记清掉。`SourceFrameObjects.FileStatusNeedsTheCompleteBoundOutput` 在有、无标记两种情况下分别检查 17 种输入。完整绑定的 `stat`、`lstat`、`fstat` 可以独立显示；比较地址、读取地址低位、越界或宽度不符时仍须保留原布局。另用合成 ELF，在两路、两种布局下检查 28 份已知原型的回编对象：相对输出指针的读取偏移、宽度和必要的地址位均保留。另 4 份无原型对照不计入，原因见下文。
- **合成样例实跑**：macOS 120 份、Linux 120 份，Linux 另测 20 份 ABI 样例；在 x86-64 和 AArch64 环境中每份比对 1,024 组输入。另核验 768 次字节布局和 Wasm32、Linux x86、Linux ARM 的 24 份 32 位样例。这些数字不包括被分析驱动，驱动只做静态检查。
- **异常与合流**：四组异常及控制流测试通过 686 项、跳过 15 项；960 份异常输出的可编译状态未变，其中 285 份生成对象核对栈。只换回上游的记录作用域写法会让 8 份嵌套异常样例增栈。修复后，Linux x86-64 从 200 回到 168，macOS x86-64 从 200 回到 184，两平台 AArch64 从 192 回到 176 字节；其余 277 份不变。这是合成样例，不是驱动入口。聚焦回归通过 588 项、跳过 6 项。各组有重叠，不能相加。
- **测试修正**：[`89e5b4a51d`](https://github.com/NeverSight/NeverD/commit/89e5b4a51d602984f37ef0d4ae326f1db0c780c0) 只给合成记录改名，保留原断言。下文的 3 个成员调用用例已纳入本次通过的帧用例。中间集成点 [`9e49790583`](https://github.com/NeverSight/NeverD/commit/9e4979058392131631fd603c8206f7548845c6f0) 另核对了 25 项交叉改动和 36 项上游变更。该点的 835 项控制流测试中 2 项子进程返回 `-2`，同一二进制、原时限复跑 2/2 通过。标量组首次通过 121 项、环境跳过 9 项。
- **留给下一位**：Win64 标量浮点形参，以及 Linux x86-64 未知导入实参，见下方两处独立待办。三平台检查对应下文的 GitHub 提交，不是这次合流重跑的结果；Windows 终端 3 项失败单列在后。

复验点 [`db5fc86227`](https://github.com/NeverSight/NeverD/commit/db5fc862274955ea646b145b244686854b3b0190) 基于 `dev` 的 `411f38b9c8`。这版与下面最新表格相比，只有 `0x12AE0` 的默认布局不同（两路当时都是 296）。历史检查点只与各自注明的版本比较，不能把不同基线的收益相加。

- **栈对象**：HighC 和 LLVMC 按能证明的访问、传输和借用范围裁边。保留地址低位、共享对象之间的距离、未排除的尾部和可能被回读的实参。不是按函数、驱动或固定字节数去头。
- **F5 和短调用**：只有成员偏移、记录大小和对象对齐都安全时才把内部填充换成字段对齐，否则把填充留在上一字段后面。端口读写在正文显示短调用，编译器适配写在正文外，导出会恢复原宏。回编请用完整导出，不要只剪正文。偏移命名和 Intel / AT&T 显示切换分别核对了机器代码。
- **下一步**：先看下方“待办：Win64 标量浮点形参”，其中有不依赖驱动的最小复现。此版复现了 `float` 和 `double`：HighC 入口取自 `xmm0`，LLVMC 回编入口从 `[rcx]` 读取，两路都从 `xmm0` 取得被调用方的返回值。不要把返回值改回整数寄存器。Windows ARM64 仅分析样例的异常边仍可能改写重载的索引，未证明前不要裁短。

#### 逐函数回编：`11d9e6606b` 与原 PE

下表按 Clang 22.1.6 的 `-O2` 列出全部超出项和四个重点对照。单位为字节，斜线前后是 HighC 和 LLVMC。总量包括压栈，不能只看 `sub rsp`。对照 `db5fc86227` 的两套参数，376 项中有 372 项的局部、调用区、压栈、非压栈保存、溢出和机器对齐均未变；4 项变化见开头。

| 入口 | PE | 默认 | 完整 | 先查什么 |
|---|---:|---:|---:|---|
| `0x11000` | 440 | 440 / 440 | 456 / 456 | 完整布局多压栈 16，局部容量相同。 |
| `0x111E0` | 312 | 328 / 328 | 328 / 328 | 局部 272、调用区 32，原来的前缀不在；压栈从 8 到 24。 |
| `0x11850` | 56 | 56 / 72 | 56 / 72 | 无局部对象，LLVMC 压栈和机器对齐各多 8。 |
| `0x119C0` | 16 | 16 / 24 | 16 / 24 | LLVMC 多压栈 8。 |
| `0x11A30` | 0 | 0 / 8 | 0 / 8 | 无局部对象；换固定参数 LLVMC 也是 0。 |
| `0x12190` | 88 | 72 / 72 | 72 / 72 | 原序言的 64 只是固定区，还压栈 24。回编局部 24、调用区 32、压栈 16。 |
| `0x12270` | 392 | 376 / 392 | 392 / 392 | 默认局部都为 264。16 字节差额来自溢出槽和机器对齐，见下。 |
| `0x12360` | 392 | 392 / 392 | 408 / 408 | 完整布局：局部 280、调用区 48、压栈 64，另有溢出槽和机器对齐各 8。 |
| `0x12480` | 280 | 296 / 296 | 312 / 312 | 默认多压栈和对齐各 8。完整布局另有 16 字节非压栈保存，局部仍为 216。 |
| `0x126D0` | 0 | 0 / 0 | 0 / 0 | 两路读端口都只写 `v1 = __inbyte(arg0);`，编译时保留适配定义。 |
| `0x12AE0` | 280 | 280 / 280 | 296 / 296 | 默认局部 128、调用区 80、压栈 56、对齐 16。完整布局压栈和对齐各比原 PE 多 8。 |
| `0x12D30` | 104 | 104 / 104 | 104 / 104 | 第二轮同基线修复中实际缩栈的入口，见下。 |
| `0x12E20` | 152 | 136 / 152 | 152 / 168 | 仅完整布局 LLVMC 超出。局部和调用区 104 比原固定区少 8，多压栈 8、机器对齐 16。 |

**为什么 `0x12270` 不再裁**：默认两路的局部、调用区、压栈都是 264 + 40 + 64。HighC 另有溢出槽 8，LLVMC 是溢出槽 16 加机器对齐 8。完整布局两路都是 280 + 40 + 64 + 8（对齐）。记录中的 14 字节是两个字段间的距离，不是未引用的栈底前缀。对照试验中，单独改成字段对齐会把完整布局从 392 推到 408，`0x12360` 也会从 408 推到 424。因此遇到大小无法证明不变的情况，F5 仍把填充写在上一字段之后。

**修复收益**：首轮两路各 12 个入口变小、35 个不变。第二轮同基线比较（`e39f09e671` → `f957ecd73b`）只有 `0x12D30` 的两路、两种布局从 120 降到原函数的 104，局部从 24 降到 16，同时少了 8 字节机器对齐。两轮都含 `0x12D30`。表中超出项的局部与调用区之和均不超过原固定区，差额能从保存、溢出和对齐中对上；不据此推断每个字节都被读取。

#### 早期复验和三平台交接：`db5fc86227`

**复验**：94 页 F5；切换汇编方言时，CLI 384 对、F5 376 对。该复验点帧用例 231/234 通过；另 3 项 `CMemberCall` 的类型和形参同名，生成器为避免遮蔽而改名，断言仍按原名查找。只把合成类型改名、保留所有断言，单独验证 3/3 通过。合流检查另有 25 项。聚焦组 588 项通过、6 项跳过，各组不相加。跨平台普通样例覆盖 23 个目标，558 对中 554 对同栈、4 对缩小、无增加。另有 285 对可生成对象的异常样例，1,573 个命名栈与 `f957ecd73b` 一致；仅供分析的输出未计入。macOS 和 Linux 各跑 120 组合成用例，Linux 另加 20 组 ABI 对照。

本机复跑：短调用模拟读的编译进程两次超时，整组重跑时只有该测试目标的合成程序改由 LLD 链接，121 项通过、9 项因环境跳过。控制流组首轮有 2 项的子进程返回 `-2`，原测试二进制、原时限逐项重跑通过。

[三平台实际引擎检查](https://github.com/NeverSight/NeverD/actions/runs/53197586869) 对应 `db5fc86227`，Windows、Linux、macOS 上的 `Handoff`、`HandoffStudy`、`ChangeReview`、`gateway_protocol` 均通过，无跳过。**工作流并非全绿**，原因见下节。MSVC 编译时，AArch64 Linux 的签名分组避免了条件链过深，324 种语义各两种模式的结果不变。扩展对象格式仅对 `HighCEmitter.cpp` 启用，解决 C1128，不改变回编栈。驱动仅做静态分析和对象编译，没有链接、加载或运行。复验合流时先跑 `MedFrameRegions.AGuardReadThroughAJoinedBaseStaysWithItsObject`、`MedFrameRegions.ACountedCursorCanReachTheNextSavedWord` 和 `Win64Forwarder.SelectOfAFrameAddressUsesItsIntegerValue`；上游对固定基址的优化不能跳过会移动的索引。

#### Windows 终端附加测试（工作流整体失败）

[Windows 终端结果](https://github.com/NeverSight/NeverD/actions/runs/53197586869/job/164737186096)：34/37 通过。Linux 和 macOS 各 40/40。下面三项不属于上面的四项引擎交接检查；本次未修改终端代码。

- `TerminalRelated`：94 列窗口里的快捷键提示到 Ctrl-F 为止，未见期望的 Ctrl-T。
- `TerminalFollowUps`：输入问题并发送 Esc 后，画面仍是片段问答页，未回到主草稿。
- `TerminalMarkdown`：断言检查菜单时，读到的仍是带有 `[7]`、`[8]`、`[9]` 的原对话。

接手时先核对 [终端回放的独立修复](https://github.com/NeverSight/NeverD/pull/3384) 和对应版本的 Windows 日志。以上是失败现场，不代表已在本分支修复。

#### 回编命令

要单独重测表中数值，用 Clang 22.1.6，沿用下文的 `N`、`IMAGE`、`MINGW_INCLUDE`。在空目录运行下面的命令；给 `decompile` 添加 `--llvm` 切换到 LLVMC，添加 `--stack-layout` 切换到完整布局。核对同名符号的 `.su`，需要区分栈组成时看机器帧，不要把整个对象的所有符号加在一起。

```sh
"$N" decompile --no-debug --func=0x12270 "$IMAGE" -o sample.c
clang --target=x86_64-w64-windows-gnu -isystem "$MINGW_INCLUDE" -O2 \
    -c -fstack-usage sample.c -o sample.obj
clang --target=x86_64-w64-windows-gnu -isystem "$MINGW_INCLUDE" -O2 \
    -S -mllvm -stop-after=prologepilog sample.c -o sample.mir
```

#### 独立待办：Linux x86-64 的未知导入实参

在 `e39f09e671`（修前）和 `f957ecd73b`（修后）均复现，与 `stat` 的已知原型不同。在空目录内用带 x86 目标的 Clang 和 LLD，确保待测 `neverd` 在 PATH 中。仅生成和反编译 ELF，不运行它。

```bash
set -eu
printf '%s\n' 'int other(const char *p, void *s) { return 1; }' |
    clang --target=x86_64-linux-gnu -fPIC -O2 -x c -c - -o other.o
ld.lld -shared -soname libprobe.so other.o -o libprobe.so
printf '%s\n' 'extern int other(const char *, void *);' \
    'int probe(const char *p) { unsigned s[38]; return !other(p, s) && s[7] == 13; }' |
    clang --target=x86_64-linux-gnu -ffreestanding -O2 -fno-stack-protector -x c -c - -o probe.o
ld.lld -e probe --dynamic-linker /lib64/ld-linux-x86-64.so.2 probe.o libprobe.so -o sample.elf
llvm-objdump -d sample.elf > original.s
neverd decompile --func=probe --no-debug --stack-layout sample.elf -o high.c
neverd decompile --func=probe --no-debug --stack-layout --llvm sample.elf -o llvm.c
```

先看 `original.s`：第二个参数由 `rsi` 指向栈对象，返回后读取该对象偏移 28 处的 4 字节。HighC 在完整布局中已经写成 `other()`，后面读了一个未初始化的局部量；LLVMC 仍传入地址。不要把少掉的空间计作裁栈收益。先检查无原型导入的实参绑定与调用后读取，不要猜实参个数、按名字补原型或在显示层补数组。

### 交接检查点：同一基线上的两次 Release

修前 `e39f09e671` 是修后 `f957ecd73b` 的第一父提交。以下数值取自这一对 Release；较早的 `ddd218c74a` → `302f77d14f` 对照在同一批 376 行机器帧分解上结果一致。后续主线变化单独核对，不记入修复收益。

- **已核对**：Windows x64 样本的 47 个入口，两路、两种布局，各自按仅 `-O2` 和下文固定选项回编。每套 188 对，184 对相等、4 对减少 16 字节、没有增栈。整文件另计，不能把内联或未独立发射的函数记成零栈。实际 F5 的 94 页也与 CLI 对照了；切换 Intel / AT&T 后，命令行 384 对、页面 376 对均没有栈或机器代码差异。78 个短调用中有 76 个能唯一对应原指令；不要给只有跳转或同时有两条候选指令的位置猜一条注释。
- **和原 PE 的比较是另一个问题**：仅用 `-O2` 时，默认布局有 7 个入口至少一路高于原栈，完整布局有 9 个。两路共有的 `0x11000`、`0x111E0`、`0x12480`、`0x12AE0` 先查寄存器保存和机器对齐；仅 LLVMC 超出的 `0x11850`、`0x119C0`、`0x11A30` 都没有局部对象。完整布局另查 `0x12360` 的溢出和 `0x12E20` 的借用对齐。所有超出项的局部对象与调用区之和均未超过 PE 固定区。不能从这个总数反推某段填充可以删。
- **跨平台**：23 个目标的 558 对普通样例、722 个命名栈结果相同。异常处理另计：960 份的语法或诊断状态未变化；对变化及既有关注项中的 255 对可比较对象，208 对同栈、42 对降低、5 对升高。14 份已知仅供分析且无法生成对象的输出不计入 255。两处增加 16 字节是为了保持传出的地址低位，分别是 AArch64 ELF 的余数 8 和 x64 PE 的余数 4。
- **未收紧**：另三处来自同一个 Windows ARM64 异常处理样例的不同编译器版本，均为仅供分析的 HighC。单独撤掉末尾 32 字节就能把 176 还原为 144；差额确在输出，不是 Clang 自行多保存了寄存器。索引经掩码后写进栈，第二次重载跨过异常分派。可见的处理器直接写入没有命中该槽，但当前分析没有排除所有间接写。下一步应同时证明各路径到达的存储、别名和处理器写入，配上会改写索引的反例。不能把保存区当成索引上界；保留 `MedFrameRegions.AnIndexCanSelectAStoredWordBelowItsUpperBound`。
- **本机复验**：11 组 CTest 共 2,364 项，2,334 项通过、28 项跳过、2 项 `HighDispatcherEntries` 超过 120 秒；用同一二进制单独运行通过。额外的短调用等测试首次有一个模拟读用例在编译时超时，未改时限，整组重跑 108 项通过、9 项跳过。另跑的 `NeverDItaniumSourceEHTests` 有 15 项跳过。各组有重叠，不要合计或把跳过记成通过。

### 当前交付与下一步

- **先分清两轮栈变化**：从 `1dc1ec0206` 到 `9770243e9d`，同一驱动的 47 个入口逐个用 Clang 22.1.6 面向 Windows x64 回编。按 `-O2` 比较，两路各有 12 个缩小、35 个不变，没有增大。`0x12270` 从 568 降到 520 字节。这是首轮移除无用前缀的收益，不是后面的 F5 改动，也不要与主线已经做过的对象分区重复计算。
- **F5 逐处选对齐**：32 字节的记录即使对象要求 16 字节对齐，偏移 8 的成员也可单独用 8。若整帧证明已把对象降至 4，则不能再给成员加 8，否则 Clang 会拒编。复验 [读取层用例](tools/neverd-mcp/tests/ReadingTests.cpp) 的 `CompactStackAlignmentKeepsTheRecordSize`、`CompactStackChoosesAlignmentPerGap` 和 `CompactStackKeepsTheProvedObjectAlignment`。对照 `70969727ea`，三项从失败变为通过。另用两种输出形态的 124 个 C17/C++20 样例，在 12 个目标上各自编译完整和精简声明，检查成员偏移、数组容量、记录大小和对象对齐；这是布局验证，不是 12 台机器的运行结果。

- **接手范围**：下面的数字分别绑定到 `f957ecd73b` 和 `ebeb23f490`。合入 `a8bcc969ac` 中的 `f5bb685c3c` 后，默认显示还可能因独立对象和嵌套清零证据而变化。比较新输出要分别记录默认与 `--stack-layout`，不要把旧版本的栈数字直接当作新主线结果。
- **合并点**：[借用分析](lib/ir/med/pass/MedFrameSuffix.cpp)逐项核实实际指令的实参位置、SSA 值和宽度。字节复制有边界，不代表每个元素都有全宽访问。即使每个字都能独立访问，只要 `BorrowAlignment` 表明地址低位可能被观察，就不能重新分配对齐或沿用上一次返回的拆分结果。复验 `SourceFrameAlignment.SeparateWordsRequireIndependentFixedBounds`、`SourceFrameObjects.UnusedPrefixDoesNotRebaseBorrowedObjects` 和 `SourceFrameObjects.RecheckEveryUseOfAnImportedBorrow`。

- **集成版本**：在 `dev` 的 `becdc94959` 上集成为 `ebeb23f490`（`codex/frame-storage-bounds`）。重新构建 Release。相对 `f957ecd73b`，188 份单函数导出中 34 份文本有变化，包括 24 份 LLVMC 的局部变量重编号。用两套选项回编这 34 份，68 对 COFF 中 56 对去掉时间戳后相同。其余 12 对的汇编差异只有两种：`0x12750` HighC 的掩码指令调度，以及 `0x12D30` 两路按实际读取宽度复制 32 位形参。复核 376 条栈记录的总数与六个分项，全部一致。再次核对 94 页实际 F5、384 对命令行和 376 对界面汇编方言，以及 960 份异常语法或诊断结果。
- **接手时先看调用信息**：[直接调用读取](lib/pipeline/PipelineCallAbi.cpp)先收集全部签名需求，再单列只为确认栈借用范围而读取的函数。既传局部地址又取浮点返回值时，不能把签名降成仅判断借用，原先的浮点结果缓存也要保留。独立样例把单精度、双精度和整数各测两路、两种布局，调用方与被调方分开回编。浮点调用两路都从 XMM0 读取返回值。按各自导出原型在 macOS x86-64 下核对了 44 个运算结果，这不验证入口与原 PE 的 ABI 一致。另跑 `Win64FloatCallTest` 3 项，CTest 的 `MedVariadic` 筛选命中 2 项。
- **先看共用规则**：[显示层](tools/common/reading/StackLayout.cpp)只有能证明字段偏移、记录大小和对象对齐都不受影响，才用对齐隐藏内部填充；否则保留必要字节，紧跟前一字段显示。[记录布局](lib/backend/c/CFrameRecord.h)同时检查成员和尾部填充。遇到 M68K 上各编译器自然对齐不同，不能用一种编译器的结果替代另一种。回归 `CFrameRecordLayout.MemberAndTailPaddingMustAgreeAcrossCompilers`。
- **样本复核**：`0x12270` 原始栈 392 字节，默认 HighC / LLVMC 为 376 / 392，完整布局都是 392。`0x126D0` 两路正文都是 `v1 = __inbyte(arg0);`。机器指令的 Intel / AT&T 格式和 C 的编译兼容层是两件事；没有接收返回值也必须保留实际读取。
- **F5 指令注释**：集成后的 HighC 会在实参里生成 `__builtin_bit_cast`。旧规则把它和嵌套调用一起拒绝，唯一匹配的指令少显示一条。现在[两路共用的显示层](lib/sdk/capi/X86/InlineAssemblyView.cpp)识别完整的转换名称，并继续检查转换里的每层实参，不接纳相似名字或嵌套的另一条指令。两套 worker 都在冷启动和函数发现后对过 47 个入口的两路输出，78 个短调用中 76 处唯一匹配，另两处不猜。94 页原文、映射及复制内容无变化。按两种布局、编译器目标和方言检查，744 份编译输入完全相同；新增注释的 8 份重新编译，去除时间戳后 COFF 完全相同。
- **跨架构差异**：更新主线后，MIPS n32 两种字节序的 8 份 HighC 从 48 增到 64。只降低对齐没有改善。[绑定的指针实参](lib/ir/high/lower/CallArgCollection.cpp)先在[完整地址寄存器](lib/ir/high/lower/MedToHigh.cpp)上确认对应局部变量，再取 32 位指针，8 份均回到 48；不把普通低位整数当指针。用 `MIPSScalarCalls.N32BoundBufferNamesTheWordReadAfterTheCall` 同时检查地址宽度和变量名。与 `e39f09e671` 相比，23 个目标的 558 对样例有 554 对同栈，4 对 LLVMC 从 64 降至 48，没有增栈。
- **集成检查**：帧用例 228 项通过；回调栈与调用契约等 581 项通过、6 项跳过。MIPS 管线和栈坐标各 362、18 项通过。短调用及页面等 120 项通过、9 项跳过。模拟读取的宿主编译步骤曾超时。保留原始记录，同一测试程序只将链接器换成 LLD 后通过。macOS 的 `NativeAndTranslatedFramesShareTheUnwind` 通过。[Windows、Linux、macOS 真引擎联测](https://github.com/NeverSight/NeverD/actions/runs/53055182157) 对应 `ebeb23f490`，不替代对后续主线提交的检查。
- **两项测试修正**：[Win64 调用测试](unittests/lift/x86_64/Win64CallContractTests.cpp)初跑时，标量解包样例在 Apple Silicon 上把 x86 头文件交给了 ARM64 编译器。改为复用现有的 x86-64 编译目标。另一项的 `checked` 有一条路径不写 RAX。把 `void` 函数当作有返回值来调用会使 Clang 删除后续断言，改测回调参数、次数和应跳过的分支。保留两路和原始指令。上面的调用测试总数以重建后的 188 项 Win64 结果替换原结果，没有重复计算。另跑变参套件 16 项全部通过。
- **未做**：驱动只做静态分析和编译到对象文件，未链接、加载或运行。下一步若继续压缩 Windows ARM64 的三个仅分析样例，先补上异常路径改写索引的反例，证明处理器和别名均不改变其取值范围。未证明时保留空间。

### Windows 交接时的文件样例

`70969727ea` 的 [Windows 交接](https://github.com/NeverSight/NeverD/actions/runs/53105787047/job/164448547655)中，`NeverDMCP` 的五个文件测试都找不到同一个 ELF 样例。MSVC 的 `/d1trimfile` 把 `__FILE__` 变成相对路径；同一测试从仓库根目录启动反而通过。用 Clang 的 `-fmacro-prefix-map=<仓库绝对路径>/=` 和独立构建目录可复现。专题版曾用 `SYMBOLIC_FIXTURE_ROOT` 指向样例目录；集成版保留 `dev` 的 `a5ff279ffd`，由 CMake 将样例的绝对路径作为 `TEST_ENTRY_FIXTURE` 传给真实引擎测试，不改发布选项。验证时从构建目录运行 `ctest -C Release -R '^NeverDMCP$' --output-on-failure`，再核对新提交的三平台交接，不能用仅含协议测试的结果替代。

### 待办：Win64 标量浮点形参（独立于栈修复）

LLVMC 在 `e343049152` 和 `ebeb23f490` 上都把本例的标量形参声明为 16 字节向量。Clang 按 Win64 向量传参规则把入口改成经指针传入。区别在**入参**，不是栈对象大小，也不是读取返回值的位置。

把以下内容保存为 `scalar.c`。在空目录里用带 x86 目标的 Clang、LLD 和待测的 Release 版 `neverd` 运行，不需要 PDB，也不用加载 DLL。

```c
int _fltused = 1;
__declspec(noinline) SCALAR read_x(const SCALAR *p) { return p[2]; }
__declspec(dllexport) __declspec(noinline) SCALAR wrap(SCALAR x) {
    SCALAR a[4];
    a[2] = x;
    return read_x(a) + x;
}
```

```bash
set -eu
for t in float double; do
    clang --target=x86_64-pc-windows-msvc -O2 -ffreestanding -funwind-tables \
        -DSCALAR="$t" -c scalar.c -o "$t.obj"
    lld-link /dll /noentry /nodefaultlib /noimplib "$t.obj" "/out:$t.dll"
    llvm-objdump -d --x86-asm-syntax=intel "$t.dll" > "$t.original.s"
    neverd decompile --no-debug --llvm --func=wrap "$t.dll" -o "$t.c"
    clang --target=x86_64-w64-windows-gnu -O2 -ffreestanding \
        -fno-strict-aliasing -std=c17 -S -masm=intel "$t.c" -o "$t.s"
done
```

- 对照 `float.original.s` 和 `float.s` 的 `wrap`，再看 `double`。只看调用 `read_x` **之前**的取参：原函数从 `xmm0` 取得标量，LLVMC 回编从 `[rcx]` 读取。不要把 `read_x` 本来就应经指针取数的 `[rcx + 8]` 或 `[rcx + 16]` 算进来。去掉 `--llvm` 可对照 HighC。
- 另外检查调用后的 `addss` 或 `addsd`：在 `ebeb23f490`，两路都从 `xmm0` 取被调方结果。按导出原型运行算术样例只能验证这一部分及被借用的内存，不能证明导出入口与原 PE 的标量 ABI 兼容。
- 下一步先检查 [LLVM 参数 ABI](lib/backend/llvm/emit/MedLLVMEmitter.cpp)。只在标量宽度和使用范围都已证明时收窄，保留真实向量和调用者使用高位的反例，不能只改显示文本。

### 异常路径上的额外存储

Linux 和 macOS 的嵌套异常样例暴露出另一类增栈：多个调用共用失败出口时，传给运行库的临时参数记录一直存活到整个调用组结束。它们既不是原函数的局部变量，也不是可删除的帧填充。

- [HighC](lib/backend/c/HighC/HighCItaniumExceptions.cpp) 保留共享失败出口，只让每个调用的记录活到成功时取完结果，或失败时跳出为止。已有单调用分支能结束生命周期时，不额外加括号。
- [LLVMC](lib/backend/c/pass/LLVMC/LLVMCItaniumExceptions.cpp) 原本为每个调用单独分配字节数组。同步桥只在调用中借用记录，正常边在下一条原始操作前先取出结果，异常边只看独立的异常对象和选择子。每次函数调用可复用一块缓冲区，大小和对齐分别取最大值。这个结论不适用于用户传出的指针或可能异步保留的上下文。
- 回归入口：`NeverDItaniumHandlerTests` 的 `StraightCallsShareOnlyTheFailureTransfer` 等，以及 `NeverDItaniumSourceEHTests` 的 `EveryInvokeAfterAnEntryInvokeCallsThroughTheRoutine`。复查间隔语句、无返回值、较大的间接调用、连续结果传递和异常跳转。

### 与主线合并时保留的三条规则

- [参数访问分析](lib/ir/med/pass/MedArgumentReach.cpp)在同一处检查使用链，分别给出访问范围和是否观察地址数值。比较指针未必读更多字节，但不能据此取消地址约束。复查 `SourceFrameAlignment.AComparisonCanObserveTheAddressWithoutReadingMore`。
- [共用地址遍历](include/neverd/ir/FrameAddressWalk.h)区分固定分支和改变位移的回边。后者还要核对访问次数、步长和最后一次的宽度。复查 `MedFrameRegions.ACountedCursorCanReachTheNextSavedWord` 和 `MedFrameRegions.ALoopHasToComeToWhatLiesBehindItsStart`。
- 有读者的实参槽可以独立，但同一次调用通过内部指针回读该槽时必须保持相对位置，包括最低栈指针处的寄存器归位区。复查 `MedFrameRegions.AWordReachedThroughAnInteriorPointerStaysWithIt` 和 `Win64CallContract.FrameStorageKeepsInteriorPointersAndObservedHomes`。异常回调可能读到的范围由主线的 `frameReadsByCallbacks` 统一提供。

### 先复查两个容易删错的地方

- **合并分区时保留每处借用的约束。** 索引可能迫使 HighC 把几个已分开的区域重新放回同一记录。应取所有区域需要的最大对齐，而不是只读首个区域，也不是只要借过地址就按合成栈对齐。LLVMC 通过帧元数据取得同一约束。分别把唯一的借用放在前后两个区域，用实际编译执行的算术用例核对地址低位；只比较 `sizeof` 发现不了这类错误。
- **折叠填充不是删除字节。** 若不能证明字段偏移和记录大小都不变，填充仍写在前一个字段后面。完整布局下，只把内部 14 字节换成字段对齐，记录就从 280 变成 288 字节。HighC 和 LLVMC 的结果相同：`0x12270` 的总栈从 392 增到 408，`0x12360` 从 408 增到 424。默认显示有独立对象证明时可以拆开，不能据此改写仍须共享的记录。

### 跨平台回归：长度未知不等于会读取地址数值

- 在中间版 `b7cc731404`，Linux PowerPC 32 位大端和小端各有两份 C 增栈。三个 `memcpy` 都已绑定到真实导入，返回值也没用；但计数来自寄存器或重载，分区时还不是常量。把这类缓冲区当成会被读取地址数值的参数，会把同一对象的对齐从 8 提到 16。
- 在 [MedFrameRegions.cpp](lib/ir/med/pass/MedFrameRegions.cpp) 分开判断“这是哪个参数”和“能证明多少字节”。只知道是缓冲区时，保留完整范围，不能据此收短末端。用作长度、填充值、返回别名或另交给未知读者时，地址低位的约束仍要保留。恢复参数表和只有原始操作数的两条路径遵守同一规则。
- 复验 `MedFrameRegions.AVariableTransferKeepsSpaceButDoesNotReadPointerBits` 和 `MedFrameRegions.ATransferBoundsBothBuffersButNotAnotherBorrow`。用三个局部字、两次整字复制和一次半字复制的合成用例，原输入 `-O0`，导出后 Clang `-O2 -c -fstack-usage`，两种字节序的 HighC 均从 96 回到 80 字节，LLVMC 从 80 回到 64。与最初对照的 C 和目标文件相同，未按架构改变对齐规则。

### 复现时不要混用两套 Clang 选项

对同一份 Windows x64 输入，以相同的 Clang 22.1.6、目标三元组和头文件，分别对照修复前后的 47 个入口、两路输出和两种布局。每种设置都是 188 对独立 C，仅编译对象，不链接或执行。只有 `0x12D30` 的四项由 120 降为 104；两种设置都没有增栈。

- 下文按 `-O2 -ffreestanding -fno-strict-aliasing -funwind-tables -std=c17 -Werror` 统计。只用 `-O2` 时，另有三个 **LLVMC** 结果与下表不同，但这些 C 在修复前后逐字节相同。
- `0x11A30` 两种布局：只用 `-O2` 时为 8，不是 0。差在保存 RSI，局部对象和调用区都是 0。切换 `-fno-strict-aliasing` 可以复现这 8 字节差异。
- `0x12480` 完整布局：只用 `-O2` 时为 312，不是 296。切换 `-ffreestanding` 会改变寄存器保存和填充，216 字节局部对象和 32 字节调用区不变。以上三项都交叉检查了四个编译选项的全部 16 种组合；不要以改变编译选项代替修复。
- 逐项记录 `-c -fstack-usage` 的结果。没有展开表不意味着零栈；还要核对对象序言，必要时对照机器帧。只用 `-O2` 的默认、完整布局分别有 7、9 个入口高于 PE；下表所用选项则为 6、8 个。

### 代码和版本关系

这是 `codex/frame-storage-bounds`（`9d6f96d34a`）与主线的集成。先在 `2a3f59afb4` 上验证引擎变更（`e3dfc265d3`），再接入 `67040ea1fc` 的 CLI / F5 共享显示。`93a87ee5ca` 修复了字节复制的对齐证明；`ddc8540fa8` 又增加了独立对象与连续清零的显示。复验用同一个集成点的第一父提交作对照，不要用旧分支的数字代替。

交接时先区分 `frame_views`、`frame_suffix` 与 `frame_alignment`。若页面带有 `frame_views`，按该页面的原始文本和字节位置验证对象与清零范围，不叠加另一种布局证明。普通 CLI 与 F5 都要带上这些信息再比较；只测旧的两种证明会漏掉描述符和宽字符数组的拆分。分别核对原始记录、实际显示、展开后的语句映射和完整复制。

分支原先用一个连续对象裁边；主线现在先在 MedIR 确定 `FrameObjects::Regions`，HighC 与 LLVMC 再按各自需要组织成员。**不要把旧版 `sourceFrameStorage` 或单记录的布局规则移植回来。** 下方各阶段的数字和函数名只对应当时的实现。

当前规则见下方“普通 F5 和 CLI 的栈布局规则（跨机器协作）”。复验要分别编译默认 CLI、`--stack-layout` 和 F5 展开头文件与常规折叠后的文本，逐项比对成员偏移、对齐和外传地址覆盖的字节。全选复制得到的是原文，不能代替显示文本。

### 已完成

- `Win64Forwarder.SelectOfAFrameAddressUsesItsIntegerValue` 现在对两路输出编译并运行合成用例。局部地址可以指向记录成员，不能靠匹配 `&var_` 判断类型。检查指针与整数混用的编译诊断，分别走本地和外部地址分支，并核对写入位置、宽度及相邻数据。
- 能否拆分、最低对齐、能否把内部填充改成字段对齐是三个不同的问题。若被调者可能观察地址低位，不能拆分，也不能降低整个对象的对齐。共享的 [StackLayout.cpp](tools/common/reading/StackLayout.cpp) 同时检查下一字段和记录末端；定宽整数数组按元素宽度和数量计算，但不因此成为可改写的字节区。末端未知或可能被补齐时，必要的填充紧跟上一字段。复验 `NeverDMCP`、`NeverDGuiLibraryView` 和下列引擎及 worker 测试。
- 栈实参转发后，若 HighC 在无形参类型的位置用较宽的 C 变量代替了窄读取，先恢复读取宽度，再由 C 提升。不能靠保留旧的临时栈槽实现截断。复验 `HighCSourceCalls.AnOpenCallKeepsEachWidthOfAForwardedWord` 和两路的 `AAPCS64CallContract.AVectorStackCopyForwardsBothScalarArguments`，后者在 Windows 和 ELF 输入上检查后续参数没有错位。
- 入口在 [PipelineMedIR.cpp](lib/pipeline/PipelineMedIR.cpp) 的 `settleObjectRegions`。并行修改函数之前先检查本批次中的被调方。传参槽可能还有第二个读者：有时是从寄存器传入的指针，有时指针本身也在栈上传入。只知道参数个数，不能排除这种读取。
- [MedFrameRegions.cpp](lib/ir/med/pass/MedFrameRegions.cpp) 在认定保存区和实参区可以省略之前检查完整访问区间。两个数组共用游标时，[MedStackRecurrence.cpp](lib/ir/med/pass/MedStackRecurrence.cpp) 要确认同一来源、宽度、步长和计数；把指针起点当作读取宽度，或把最后一个起点当成末字节，都会分错区间。
- 同一个实参可能同时出现在原始操作数和恢复的列表里。位置、值和宽度一致才共用证据。无符号的 Win64 叶函数若已有原生读写摘要，可检查它如何使用借入的指针；这不代表恢复了原型，也不沿该函数继续扩展。能观察地址数值时，两路都要保留地址相对栈对齐的余数，即便只读一个字节。
- 对固定长度的导入复制，源和目标都要保留完整的传输区间。只有所有外传的地址都能限定范围，才按最后一个真实访问收紧末端。无恢复列表时检查完整寄存器摘要；间接调用需确认加载的是绑定的槽。不能按名字、形参数量或局部读取的宽度猜测范围。
- 若两端直接读写的字段都比整次复制短，保留同一记录中的字段及其余被复制的字节。不能把字段拆成独立变量，也不能退化为只显示整个栈的字节数组。复验 `CDisplayFrameRecord.OnlyConfinedImportedTransfersCanUseScalarLocals`。
- 已验证的字节复制只证明本次使用不观察地址数值。若直接被调方又把字段交给有界的无返回值复制，按寄存器和栈形参逐一核实用途。它不能授权删除实参槽，也不能抵消同一指针的其他读者。复验 `MedFrameRegions.ATransferBoundsBothBuffersButNotAnotherBorrow` 与 `SourceFrameAlignment.ATransferThroughABorrowerCanStillBeMemoryOnly`，另查默认视图有没有退回不必要的强对齐。

### 接入独立对象显示后的对照

- `ddc8540fa8` 对 `b9bc5b80d9`：默认 CLI、普通 F5 和完整布局都重新核对 47 个入口的两路输出。默认与完整各 94 份独立 C，只有 `0x12D30` 的两路从 120 变为 104；没有增栈。这里是相邻版本比较，不代表所有函数都等于原始 PE。
- `0x12480` 的两个句柄、两个描述符和共享宽字符缓冲区是新主线已经有的拆分。共 84 个宽字符，第二段相对起点偏移 40 个元素（80 字节）。第二个地址不是新数组。默认 HighC / LLVMC 为 296 / 296，完整为 312 / 296。整文件默认仍保留共享记录，不能拿它代替单函数输出。
- `frame_views.zeros` 必须绑定当前原始字节。在这对旧版本中，上例的两句柄清零可以展开，但不能直接套用到 `0x12AE0` 的嵌套字段。自 `f5bb685c3c` 起，嵌套清零还须核实原始零写、非易失填充、所属成员和完整的连续指针布局；不能跨过填充或删除父记录。复验全选还原原文、两种方言和开关布局后的行映射。
- 交叉回编发现：若一律按合成栈的 16 字节对齐，ARMv7 的 8 份异常处理输出会多用栈。借用地址的低位约束应来自 `guaranteedEntryStackAlignment`，不是合成缓冲区或字段大小。由 MedIR 在 `FrameRegion::BorrowAlignment` 记录，LLVM 元数据传递，两路仍取实际访问和借用所需对齐的较大值。检查 `MedFrameRegions.BorrowedAddressesKeepTheEntryABIsLowBits`，再对照 `HighCFrameStorage.AnObservedByteNeedsOnlyTheBorrowedResidue` 和 `LLVMFrameRegions.TheBorrowedResidueSurvivesTheMetadata`。

### 共享显示接入后的逐函数对照

以下是 `93a87ee5ca` 的改动相对 `67040ea1fc` 的独立 Release 试编。47 个入口 × HighC / LLVMC × 普通 CLI / 完整布局共 188 份 C。每份都用 Windows x64 GNU 目标的 Clang 22.1.6、`-O2` 和两种汇编方言分别编译。各路只有 `0x12D30` 的栈发生变化：120 → 104 字节，其余 46 个入口不变。这不是相对最初驱动的差值。

| 入口 | 原始 PE | 默认 HighC / LLVMC | 完整 HighC / LLVMC | 复查重点 |
| --- | ---: | ---: | ---: | --- |
| `0x111E0` | 312 | 328 / 328 | 328 / 328 | 272 局部 + 32 调用区 + 24 压栈；没有未用前缀 |
| `0x12190` | 88 | 72 / 72 | 72 / 72 | 两路的转发宽度与原始传参位置 |
| `0x12270` | 392 | 376 / 392 | 392 / 392 | 默认局部均为 264；LLVMC 另多 8 溢出和 8 对齐 |
| `0x12360` | 392 | 392 / 392 | 408 / 408 | 完整布局多 8 溢出和 8 对齐 |
| `0x126D0` | 0 | 0 / 0 | 0 / 0 | 正文 `v1 = __inbyte(arg0);`，编译器适配在前置定义中 |
| `0x12D30` | 104 | 104 / 104 | 104 / 104 | 局部由 24 收到 16，少 8 字节对齐 |
| `0x12E20` | 152 | 152 / 152 | 152 / 168 | 验证 48 字节共享对象的最低对齐，不能去掉原始布局约束 |

- 中间版 `0c4efff925` 误将有界复制也算作观察地址数值。`0x12E20` 的 LLVMC 默认 CLI 和 F5 因此从 152 变成 168，变化只有 `_Alignas(16)`。恢复证明后默认 CLI 回到 152，完整布局不变。同时复查 `0x120D0` 和 `0x12130`：这两处的对齐证明经一层直接调用，即使栈数相同也要检查元素宽度。
- 默认高于 PE 的是 HighC 4 项、LLVMC 6 项。两路共有 `0x11000`、`0x111E0`、`0x12480`、`0x12AE0`，LLVMC 另有 `0x11850`、`0x119C0`。完整布局高于 PE 的是 5 和 8 项。先对比固定区与压栈，再细分机器帧，不要拿总差值当作可移除的空间。

### 测量口径与复验入口

逐函数命令见下方“本轮复验入口”。在有共享显示的版本，脚本不传参数测默认 CLI，另开空目录传 `--stack-layout` 测完整布局。两次均要核对所有入口。整文件单独比较，另跑 `NeverDHighControlFlowTests`、`NeverDLLVMCPhiTests`、`NeverDCSourcePresentationTests` 和 `NeverDAArch64SourceRegions`，防止循环重排改变访问路径。

以下是 `5c1f99737a` 对 `1bcd5ba7e7` 的历史测量。后续 dev 又合入了 F5 数组对齐和 C 控制流结构化，不能把旧版数字当作新版的预期栈大小。

- 在已有分区模型的 dev（从 `fa74c851e1` 起核对）和集成版，原例 47 个入口的两路独立导出均可用 Clang 22 面向 Windows x64 回编。按相同目标比 `-O2`，两路均未增栈。旧分支最大的残差 `0x12270` 从 504 变为 392 字节，**未修改的 dev 已是 392**，与原始 PE 相同。集成版两路为 280 局部 + 40 调用区 + 8 对齐 + 64 压栈。
- 在 `1bcd5ba7e7`，`0x12270`、`0x12360` 两路原始导出分别为 392、408 字节，普通 F5 完整展开文本为 376、392。缺少分离证明时必须保留共享记录。把内部填充改成字段对齐前，还要证明记录末端不会被补齐；这两处的 280 字节不能因此变成 288。
- 与上述对照相比，`0x12D30` 的局部记录从 24 收到 16 字节，另少了 8 字节对齐，两路总栈均由 120 降至 104，与 PE 相同。另外 46 个入口的独立回编栈不变。再查整文件，`0x11D70` 两路均为 152：已验证的导入跳板即使也被列为函数，也不是新的读者。
- Windows GNU 目标还有 8 个入口的 13 份输出高于 PE（HighC 5、LLVMC 8）。逐项核对后，局部与调用区之和均未超过原始固定分配。比如 `0x111E0` 的 312 与 328 之差在压栈（8 与 24），不是局部前缀。不能拿压栈、寄存器溢出和对齐的差额去削减对象。这些数字也不能证明每个局部的每个字节都必需。
- `0x126D0` 两路正文都是短调用，`-O2` 均为 0 字节。界面可显示 Intel 注释；完整 C 导出保留编译器适配。不要只截取正文作为翻译单元。
- 除下方分支测试外，增加 `NeverDMedFrameRegionsTests`、`NeverDHighCFrameStorageTests`、`NeverDLLVMFrameRegionsTests`、`NeverDFrameSizeTests`、`NeverDSysVCallContractTests`，尤其是 `FrameSize.AnUnlistedLeafCanAlsoReadTheAddress` 和 `MedFrameRegions.TheSameOperandHasOnlyOneBorrow`。大小测试需要跨目标 Clang 和 `lld-link`。前后使用相同的目标三元组、头文件和优化选项。全模块、独立函数、内联关闭三组分开看。
- 重点复验 `Win64CallContract.FrameStorageIsIndependentOfListingAnImportStub` 和 `Win64CallContract.AByteTransferCanEndBeforeTheTopOfTheFrame`。若另一端只读半个字段，仍要覆盖整次传输；即使先打印地址，也不能把已证明宽度的字段扩大为指针宽度。另查 `MedFrameRegions` 的原始操作数、导入槽、结果别名和第二读者反例。

```sh
python3 scripts/build.py build-release --parallel 4 --target \
  neverd neverd-worker neverd_shared NeverDMedFrameRegionsTests \
  NeverDHighCFrameStorageTests NeverDLLVMFrameRegionsTests \
  NeverDMedEntryFrameTests NeverDWin64CallContractTests
build-release/bin/NeverDHighCFrameStorageTests \
  --gtest_filter='HighCFrameStorage.AnIndexKeepsABorrowFromEitherRegion:HighCFrameStorage.AnObservedByteNeedsOnlyTheBorrowedResidue'
build-release/bin/NeverDLLVMFrameRegionsTests \
  --gtest_filter=LLVMFrameRegions.TheBorrowedResidueSurvivesTheMetadata
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -LE '^NeverDLiftTests$' \
  -R '^(NeverDWorker(CLI)?StackFrame$|SourceFrame(Suffix|Alignment)\.|MedFrameRegions\.|Win64Forwarder\.SelectOfAFrameAddress|Win64CallContract\.(FrameStorageIsIndependent|AByteTransfer))'
```

### 未做和下一步

- 真实输入只做离线分析和对象编译，不测试驱动链接、加载或硬件行为。用独立算术夹具验证回读、按地址取低位和写入结果，不能据此声称真实驱动行为等价。
- 起点和次数各自的上界不是两者的联合上界。若要继续收紧，先补有联合约束和无联合约束的成对测试，再做路径相关证明。未证实的借用、未绑定的实参或其他读者仍需保留其可能观察的空间。

## 分支对照：栈实参、动态边界与 x86 短调用（2026-12-28）

来源分支 `codex/frame-storage-bounds`，本轮对照点 `9770243e9d`。下方数字为分支对照结果，历史阶段的分支状态和待办以当时为准。

**集成到 dev 时的取舍：** `MedABIPass.cpp` 保留主线的 `NamedRegisters()`，它还处理 Darwin 可变参数的栈起点；这里只叠加导入跳板的实测槽位。两个方向的测试都要保留：`DarwinVariadicPointersUseTheNamedRegisterPrefix` 与 `VariadicPointersDoNotTurnAnOpenArityIntoInputs`。不要按调用者写入的寄存器数量重新推断命名参数数量。

### 现在做到了什么

- [调用恢复](lib/ir/med/abi/MedABIPass.cpp) 区分调用点实际传值与声明中的固定参数。直接导入跳板的实测槽位不变成全局原型；可写函数指针的寄存器传值个数也不改变可变参数的固定前缀。
- [Win64 外部调用声明](lib/backend/c/HighC/COFF/HighCWin64OpenCall.h) 在 C23 之前按实际属性支持选择写法。不要求 NeverC 等前端自称 Clang，不为只有名字的整数调用猜测固定参数数目。已有类型的声明不变。
- [共享源代码栈分析](lib/ir/med/pass/MedPrologueSaves.cpp) 在实际调用 SP 处核对位置、宽度、值和同块到达的唯一写。逐一检查所有路径上的重叠访问、指针借用、保存槽及调用信息，证明只有传参用途后才抑制重复写。传参和产生实参的副作用仍在。没有依据就保留原写，不能按 `gap` 名字或 ABI 常数裁剪。物理帧不动。
- HighC 和 LLVMC 在共享边界内各自复核实际访问。动态上界必须包含最后一次访问的**所有字节**；未证明借用范围或有回绕风险就保留上端。取中间地址不等于读取一个指针宽度，展开后的重叠访问也不能拆成不相干的对象。
- [x86 标量输出](lib/backend/c/render/X86/X86ScalarSystem.h) 在函数体内只写一次 `__inbyte(port)` 这样的短调用，按需生成适配定义；复制回编请用完整导出单元。界面仅在来源唯一且操作和位宽匹配时追加 Intel 或 AT&T 指令注释，保留可编辑实参。汇编方言切换不改变原始 C。REP 的 C 内联汇编也接受两种方言。只有标量调用时，两路不再额外引入 SIMD 头文件；COFF 保留微软声明，混合使用其他指令时仍按需收集头文件。

### 如何复验

接下方的 Release 构建与逐函数脚本。用同一套 Clang 22、头文件和输入，对照点与待验版本**分别导出**，比较 `-O2` 的独立函数；整模块、关闭内联、其他优化级别分别统计。可另加 `-masm=intel` 和 `-masm=att` 检查两条导出路径。

```sh
python3 scripts/build.py build-release --parallel 4 --target neverd neverd-worker neverd_shared \
  NeverDMedPrologueSavesTests NeverDWin64CallContractTests NeverDCallArgumentRecoveryTests \
  NeverDX86VirtualizationSourceTests NeverDX86PortSourceTests NeverDX86RepStateTests NeverDSessionCAPITests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure -LE '^NeverDLiftTests$' \
  -R 'SourceFrameBorrows\.(OnlyTheActual|AccountForEvery)|OnlyUnobservedMatchingSaves|FrameStorageDoesNotImplement|LastIndexedByte|OpenCallsUseAttributes|CallArgumentRecovery\.|X86ScalarSystemSource\.|BothAssemblerDialectsAccept|ConstantWritesDoNotNeedAFrame|ScalarX86Display'
```

### 结果与下一步

- 该 x64 PE 共 47 个入口，双路 94 份独立回编；相对上述对照点，`-O2` 下 HighC 8 份、LLVMC 7 份栈减小，其余不变。原有 95 对已确认的局部与实参重复写不再出现。重复写对数不是峰值字节数。
- 不要只用 `-O2` 验收短调用：普通内联可能保留额外的调用区，强制内联也可能让 `-O0` 给形参单独留栈。GNU 回退改为直接绑定操作数后，Clang 22 的 Windows GNU 和 MSVC 目标在两档优化下都没有增栈。双路共 80 处使用短调用，76 处可唯一定位并附加指令注释。另 4 处保留短调用，不猜地址。
- 最大残差项两路均从 520 降至 504 字节，原始为 392。入口上侧及保存区的 112 字节没有充分证据可删。下一步若能从控制流证明起点与计数的**联合上界**，再连同被调方完整访问范围复核；不能只看单次传输或相邻函数。其他残差先分开看 Clang 保存寄存器、溢出槽和对齐，不拿它们抵扣局部对象。
- 这里只在离线目标文件上核对驱动；运行级回归用独立合成夹具，不代表在内核运行过。复验主线时用该版本的 LLVM 子模块与构建回执，不复用分支的预编译 LLVM。长期规则见[架构说明](docs/architecture.md)；本文件仅供临时交接。

---

## 上一阶段交接：C 输出的局部栈边界（2026-12-27）

分支 `codex/frame-storage-bounds`，起点是本轮抓取的 `origin/dev`（`1dc1ec0206`）。**本轮未合并到主线**。下方旧交接里的“已合入”只指上一轮。工作台和原始输入没有改动。

### 已完成，接手时先看这里

- 两条输出路径不再把整个物理活动记录照搬成 C 局部对象。`sourceFrameStorage` 使用入口 SP 坐标检查固定分配、每个调用的 SP、目标 ABI 以及实际访问。若调用者自己使用了参数保留区，仍要保留相应字节。只有完整的展开信息和实际隐藏的保存指令都确认，才能把紧邻入口 SP 的连续保存区排除；有可见读写就不能排除。
- HighC 和 LLVMC 各自复核最终成员、原始读写、取址与传输长度。**仍是一整块连续对象**，不拆散跨成员的缓冲区，不删除槽内的局部写入。保留地址低位和相对偏移。索引只证明下界就只收下界；不能证明时沿用原布局。物理 LLVM 栈、Fast 和栈信息不靠这个结果改写。
- 指定 x64 PE：47 个入口分别导出、分别编译。修复前后各 192 次 Clang 22 对象编译（47 × 两种输出 × 两档优化，再加 4 次整文件），`.su`、COFF 展开信息和单独 `-S` 计数的函数序言逐项一致。两条路径在 `-O0`、`-O2` 下均为 12 个变小、35 个不变、0 个增大。整文件另有两个调用者因内联受益，关内联后这两个不再变化。
- 12 个对象的新首字节均有实际引用。HighC 无多余首部；LLVMC 仍有 6 个 `gap0`，第 0 字节就是原始访存的目标，不能按字段名再删。原例的字符串结构和 256 字节缓冲区完整保留：记录 328 → 272 字节，Clang 回编栈 392 → 328 字节。在 `-O2` 下，原始和回编的固定分配同为 304 字节；保存寄存器各需 8 和 24 字节，所以原机器栈为 312 字节，回编为 328 字节。不要用 `sizeof` 推算回编栈。
- 选定 28 个测试目标，CTest 合计 1,530 通过、21 跳过、0 失败，包括 8 个新增用例。23 个目标组合的 1,116 项合成检查通过；macOS 和 Linux 各 120 组 × 1,024 个输入通过（arm64 原生、x86-64 转译）。另用 14 个 ABI 布局验证对齐与读写；x86-64 ELF 和 Mach-O 的 16 字节空前缀缩到 0，20 字节仅留 4 字节。480 个异常语料入口 × 两种输出与基线逐字节一致。

### 代码从哪里接手

1. [MedIR 的边界证明](lib/ir/med/pass/MedPrologueSaves.cpp)：查 `sourceFrameStorage`。索引递推见 [MedStackRecurrence.cpp](lib/ir/med/pass/MedStackRecurrence.cpp)。
2. [共同的区间与对齐](lib/backend/c/CFrameMemory.h)：查 `frameStorageBounds`。坐标仍以入口 SP 为准；LLVM 元数据必须属于同一入口、同一分配大小和同一基准偏移。
3. [HighC](lib/backend/c/HighC/HighCExprWriter.cpp) 的 `collectFrameRecordMembers` 和 [LLVMC](lib/backend/c/LLVMC/LLVMCFuncWriter.cpp) 的 `privateFrameRecordBounds`：最后复核实际访问，再决定能否改变起点。

### 本轮复验入口

使用 [Release 测试构建](CONTRIBUTING.md#choose-a-build-profile)，在同一平台、同一编译器版本对比同一输入。macOS 测试夹具遵循编译器的符号前缀；该改动与产品改动分开提交。

```sh
python3 scripts/build.py build-release --parallel 4 --target neverd_shared neverd neverd-worker \
  NeverDMedPrologueSavesTests NeverDCDisplayFrameRecordTests \
  NeverDWin64CallContractTests NeverDSysVCallContractTests
ctest --test-dir build-release -C Release --output-on-failure --no-tests=error \
  -R '^(MedSourceStackAccesses\.OnlyUnobservedMatchingSaves|CDisplayFrameRecord\.(FrameStorage|OnlyBoundedUses)|Win64CallContract\.FrameStorage|SysVCallContract\.FrameStorage)'
```

对同一输入，在两个独立的空目录分别运行以下脚本（`sh`）。`N` 为对应版本的 CLI，`IMAGE` 为输入，`MINGW_INCLUDE` 为 x64 MinGW 头文件目录。对 `funcs` 列出的**全部**入口逐一验证，不以整文件是否保留跳板为准。按符号匹配 `.su` 与 `.unwind`：取这个函数的 `ALLOC` 字节数加上每条 `PUSH_NONVOL` 的 8 字节。不要累计整个对象文件，同一文件可能含有独立的编译辅助函数。叶函数可以是 `.su` 为 0 且没有展开记录。下列脚本只回编单个入口、保留 C 和报告，不链接或运行驱动。整文件对照则去掉 `--func`，在相同参数下各回编两次。

```sh
set -eu
"$N" funcs --no-debug "$IMAGE" > funcs.txt
awk '$1 ~ /^0x[[:xdigit:]]+$/ { print $1 }' funcs.txt > entries.txt
test -s entries.txt
while read -r ea; do
  "$N" decompile --no-debug "$@" --func="$ea" "$IMAGE" -o "$ea-high.c"
  "$N" decompile --no-debug "$@" --llvm --func="$ea" "$IMAGE" -o "$ea-llvm.c"
  for mode in high llvm; do
    for opt in 0 2; do
      base="$ea-$mode-O$opt"
      clang --target=x86_64-w64-windows-gnu -isystem "$MINGW_INCLUDE" \
        -std=c17 -ffreestanding -fno-strict-aliasing -funwind-tables -Werror \
        -O"$opt" -fstack-usage -c "$ea-$mode.c" -o "$base.obj"
      llvm-readobj --unwind "$base.obj" > "$base.unwind"
      test -s "$base.su"
      rm "$base.obj"
    done
  done
done < entries.txt
```

### 未做和下一步

1. 这是离线代码生成和回编验证，不是 Windows 内核执行证明。需要运行级验收时另用可运行的自有源码夹具；不要从反编译 C 的编译成功推断功能等价。
2. 非默认 LLVM 优化配置另有两处原有的原始数组和四个原有的显式保护输出，本轮没有把这些当成默认路径的 12 处，也没有消掉诊断。下一步先查这些数组的读取来源，再决定是否能收缩。
3. 异常语料在 Clang 23 下有 29 份原有输出未通过语法检查：24 份 ARM64 仍缺 Microsoft C++ 异常分发桥接，5 份 Thumb 为匿名 `volatile` 结构赋值。Clang 22 还不支持其中 80 份的 `__try`。不能把输出未变算成回编通过。CTest 的跳过项中，20 个受宿主系统或架构限制，另一个需要用真实 MSVC 库生成的 PE32 夹具。
4. 若要集成，先比较本分支与届时的 `dev`。保留两边新增的用例再跑上面的检查和完整回归。本文件只作临时交接，长期规则见[架构说明](docs/architecture.md)和[测试指南](docs/testing.md)。

---

## 上一轮交接记录（以下为当时状态）

分支：`codex/frame-recovery-handoff`，交接基线为指定的 `origin/dev` 快照 `874b06243f`。**2026-12-24 已按要求合入 `dev`，后面列出的未完成项直接在 `dev` 上继续。** 这份文件单独提交，全部做完后删除。长期的判定规则与回归入口见 [架构说明](docs/architecture.md) 和 [测试指南](docs/testing.md)。

## 普通 F5 和 CLI 的栈布局规则（跨机器协作）

**解码要简洁、语义正确，默认伪代码本身也要能直接编译。** 不得发明 `frame { ... }` 这类语法。原生回编走 MedIR → LLVM IR → 目标代码，不拿 F5 窗口里的文本回编；“重写函数”是另外的源码入口，初始内容也来自引擎的原始 C。不要把回编的逐字节布局要求直接搬到阅读窗口，也不要在阅读窗口把别名关系藏错。

**显示简化和存储恢复分开做。** 普通 F5 的 HighC 和 LLVM C 默认显示有类型的局部量及访问，隐藏不必要的 `stack_storage` / `frame0` 记录外壳、成员前缀和 `gap*` 填充。工具栏的 **栈布局** 开关可查看原始布局，同一工作台的窗口共享选择，重启默认关闭。它不切换 Fast，也不重新分析函数。

**CLI 与 F5 共用一套规则。** `neverd decompile` 和 `neverd decompile --llvm` 的普通 C 文本（标准输出、`-o -` 与 `-o 文件`）默认简化，`--stack-layout` 恢复完整栈布局，`--exact` 还会展开 x87。不要把 `--stack-frame`（手工策略）、`--stack-frame-info`（分析）、`--json` 原文与映射、Fast、SDK 原文或回编入口改成显示文本。只有绑定同一个完整函数的证据才有效；整份程序或连同被调者输出时，不得把一个函数的证明套用到另一个函数。

**以当前引擎为准，不把旧驱动的布局写死。** `settleFrameRegions`、HighC 的 `splitFrameStorage` 和 LLVM C 的 `SplitPrivateFramePass` 负责分离对象。`CFrameRecordMembers` 用位置命名的连续字节（例如 `uint8_t var_m30[24];`）即使没有直接引用也不是 `gap`，不能丢掉这些字节或据此扩大原变量的恢复类型。编译器可能自行填充字节；遇到未证实的对齐，停止推算偏移。

- **取过地址也可以拆，但要把所有用途查全。** 普通 F5 和 CLI 只在同一份完整 C 上消费 `frame_views.objects`。由 `sourceFrameObjects` 核实 Win64 真实导入模块、槽位、实参绑定、写入范围和所有别名；展示层再核对声明、整体大小、各段起点和每一次取址。句柄输出可用 `void *`，描述符用 `_UNICODE_STRING`，宽字符用 `wchar_t`。自然对齐够用才去掉 `_Alignas`。已证明属于同一缓冲区、没有独立观察者的命名字节尾段可并入数组，但不能丢字节。
- **写上限不等于数组长度或字符串终点。** `_snwprintf` 写满可能不补 NUL，`RtlInitUnicodeString` 会读到终止符并保留指针。只有固定格式及其实参能证明输出严格短于上限，才允许在下一个已证起点断开。否则用一个覆盖完整尾段的数组和内部指针（`wide_view`），不能靠两个独立数组碰巧相邻，也不能补零、截短、合并两次读取或套用某条调用路径的取值范围。无法保留关系就留原记录。
- **跨块要查定义，栈上传参要查真实写入。** 只接受已核实模块的导入槽或精确跳板。寄存器绑定不跨块、也不跨调用复用。描述符必须由同块更早的调用或入口块初始化；兄弟分支不算。按调用点 SP 检查传参槽、写入宽度、实参值和中间覆盖。首个对象偏移仍从原始记录起算，只有前缀恰好是未使用的生成 `gap` 时才隐藏，不能跳过命名成员。保留指针输出的实际载体；只有契约和每次读取都只用一个字节时，才能把输出缩成字节。
- **对齐、元素宽度和相互独立是三件事。** `frame_alignment` 本身不能拆。遇到“无符号首字段 + 命名字节尾段”，只有整块 `element_bytes` 证明、容量整除、仅首地址被立即擦除类型且无独立尾段用途，才能合为覆盖全部字节的数组。另有 `frame_views.objects` 的连续 `word` 起点时，才可把独立的 8 字节槽拆成局部量：每个起点独立证实一次整字访问，逐个实参查完整被调体及所有复制范围；高低半字写入仍指向同一局部量，末尾剩余存储并入最后一个数组。任何跨槽、泄露或不明使用都不拆。
- **跨字段访问先分生命周期，不按变量名拼接。** Win64 的 `sourceFrameObjects` 用真实模块、导入槽和完整实参核对同步借用；仅列出寄存器实参的调用也要逐个核对传出栈槽。低半写入支配整字使用、调用后重新读取高半，且只有该读数为零的分支能到达整字借用时，才可给出 `guarded_size`。此时晚期用真实的 `uint64_t`，每次低半写入先截到 32 位。仅可省略单个低半读取的冗余扩展，不能跨过可能回绕的 32 位运算。不能通过强转让 32 位和 64 位指针别名，也不能用调用前的旧值代替回写。当前函数、借用方或其导入槽有用户指定的原型时，不套用自动契约。当前入口还要查本地类型上下文中生效的声明（含 Set Type 预览），不能只查被调函数摘要。只要有活别名、未知消费者、易变读写、绕行路径或不明宽度，就保留共享存储。
- **拆外层不拆真实对象。** `StackLayout.cpp` 调用 `StackLifetime.cpp`，两路 F5 和 CLI 共用一次可撤销的显示计划。32 位读取结果可能暂存在更宽的临时量中。查清定义和全部旧值用途后，才可复用其名字，早期取址用 Win64 的 `unsigned long`；不能只看宽度就认定 `uint32_t *` 与 `ULONG *` 兼容。另一次调用需要的独立初值必须在第一次回写前复制。核对实际类型、隐式填充和全部成员范围；保留整条记录、描述符链接和命名字节尾段。折叠冗余赋值后，定位其原始行应能展开。此规则不改变栈恢复、原始 C、重编译和分析。
- **还原清零和拆对象各自判定。** `sourceFrameZeroRuns` 的连续普通零写入、LLVMC 的非 volatile 常量填零 intrinsic 和同一次输出的 UTF-8 语句范围必须对应。顶层只还原完整覆盖多个连续无填充无符号标量的独立语句。Win64 嵌套指针还需 `slot`、`record`、`pointers`：由记录器确定父成员，用本次输出的完整局部类型核实每个普通指针的自然布局；逐项赋零但保留父记录。不能靠显示名或 `memset` 文本推断。真实调用、非零、部分覆盖、数组、联合体、限定成员、跨填充和无括号条件体保留。新增显示行共用原始行映射；打开布局、完整复制、原始 C、分析与回编不变。
- 回归看 `SourceFrameObjects.*`、`SourceFrameZeroRuns.*`、`StackFillRequiresWholeOrdinaryFields`、`NeverDGuiLibraryView` 和 `NeverDWorkerCLIStackFrame`。两路实际默认文本和完整文本都按目标 ABI 编译，另查调用参数、保留的指针、外部访存宽度和顺序，不能只编译全选复制出来的原始 C。
- 固定宽度读写的全部字节都能由原始声明证明在同一成员内时，可以改写成成员地址加剩余字节偏移。例如 `0x12270` 的 LLVM C 字段起于 16，读 `[18, 20)` 就是该字段内偏移 2 的两字节。不能按最近的变量或 `var_mNN` 名字猜。同一函数如果还把成员地址传出去，不能因为这次读有界就把整帧拆开。
- **用字段对齐表达空洞时，记录大小也要保持不变。** 例如 `uint16_t` 后有 14 字节纯填充，对象已按 16 字节对齐。若已知记录长 288 字节，可把 `_Alignas(16)`（C++ 为 `alignas(16)`）移到下一个整数字段，字段仍在 +16。若记录长 280 字节，这样改会使它增加 8 字节尾部填充，应保留 `gap` 并紧跟上一字段显示。大小可证明的整型数组可以计入记录长度，但不能当作连续字节区拆分。使用较小的字段对齐时仍须保留对象自身所需的对齐。无法证明整个前缀、字段偏移、记录大小和对象对齐不变，或代码使用了整帧、类型、`sizeof` 或填充本身时，保留原布局。开启布局和原始导出始终保留精确布局。
- **`&frame.成员` 和数组退化也可能暴露相邻字节。** 分区前 `0x120D0` 的 LLVM C 从 8 字节字段的地址复制 32 字节，后面 24 字节不是可删的空洞。没有元素宽度证据时，若只作为无类型地址使用，且尾部是无直接引用的 `gap` 而非命名对象，可按原始声明证明的完整区间显示带正确对齐的 `uint8_t var_m38[32]`。这表示存储范围而非推断出的源程序类型。有整块一致访问宽度证据时按上面的数组规则处理，命名尾段也要计入容量。不得根据调用长度猜数组大小，也不能把它变成孤立的 `uint64_t`。
- **同一片内存可以有多个局部视图，但不能拆成碰巧相邻的独立变量。** HighC 和 LLVMC 共用 `tools/common/reading/StackLayout.cpp` 中的 `StackViews`：能证明完整范围、显式对齐和全部读写时，用首个整数的类型声明覆盖整个记录的数组，其余访问点用常量指针指向原偏移。包括前缀、内部间隔和命名尾部；没有证据时不能假定被调者只向高地址访问。数组长度表示可用存储，不是对源码数组的推断。
- **先判断能否用下标，再判断能否拆分存储。** 后段只有一个取址起点、所有访问的类型和边界都匹配时，将同一数组里的相邻值写成 `p[0]`、`p[1]`，不要多声明一个指针。只有读出后立即转为同宽无符号类型，才可把对应的有符号读合并到无符号数组；保留真正的有符号比较。若只证明了下标，`p` 仍指向覆盖整个区域的数组，不能顺手拆掉前缀。
- **分离前导标量必须同时检查调用者和被调者。** 由只读的 `sourceFrameSuffix` 在已完成的 MedIR 上检查标量的独立读写、动态地址、实参与形参的绑定及被调者的全部用法。普通 F5 只消费当前源页的可选 `frame_suffix`，再核对记录总长、标量宽度、后段起点及对齐。不凭名字、地址、填充、调用长度或“没看到取标量地址”推断。缺少函数体、可能回写前缀、保存指针、观察地址关系、边界不明或证明超出预算时，保留共享存储。
- **可拆分不等于可省对齐。** 原帧的对齐是已有保证，不是新数组的最低要求。普通 F5 核对拆分证明后才能使用 `frame_suffix.alignment`。自然对齐足够就省掉 `_Alignas` / `alignas`，否则保留必要值。未给出、格式错误、超出原保证时保留原对齐。不要改用于定位字段的对齐，也不要对全局对象、手工声明或未知外传地址做文本清除。
- **寄存器的高位不一定是结果。** 对窄返回值，只能用 `MedByteDemand` 确认窄寄存器合流没有使用，且地址切片既未被读取也未作为返回值传出。任一读取、外传或不明返回都保守保留。字节偏移作实参时，即使证明能省对齐限定，也不能以此改基址、改偏移或拆对象。
- **整个对象降对齐不等于能拆分。** `sourceFrameAlignment` 的 `frame_alignment` 只用于同一份完整 C、相同总字节数且字段布局已知的对象。逐一核对直接读写、寄存器与栈参数、被调者固定偏移和可信字节复制的上下界。复制 32 字节不等于需要 32 字节对齐，也不能据此推断元素类型。仅在整块字节数组只按无类型地址传递、全部非复制访问宽度一致、总容量恰好整除时，才可按 `element_bytes` 显示为自然对齐的无符号整数数组。保持原字节数和别名；字段定位所需的限定、被索引的字节数组、静态对象、类型不明的地址外传不能照搬。
- **从两侧实际读写判断最低要求。** 检查访问宽度、固定偏移和动态步长。不能因为 x64 容忍非对齐、数组较大、启用 `-fno-strict-aliasing` 或某次编译恰好对齐就删前缀。能独立证明的下标访问借用者，两路 C 复用等宽字节复制，不能改小读写、提前执行条件读取或依赖先打开调用者。原子、可观察和特殊地址空间的访问不能这样替换。
- 例如离线样本 `0x12270` 的显示为 `uint16_t var_m158;` 和 `uint16_t var_m148[132];`。`132 = (280 - 16) / 2` 保留的是整个后段的容量，不是被调者的写入量，更不是对原源码长度的推断。原 `var_m146` 的读对应 `var_m148[1]`；被调者仍读写完整的 32 位值。布局开关、复制、导出和原始地址映射仍使用原文。这是验收样例，不能写成特判。
- 把地址传给被调函数时传指针的**值**，不是指针变量的地址。命名字节段自己的起点若恰在元素边界上，且仅按无类型地址使用，可保留同名的字节指针。只有相邻字段取址、没有第二个可见访问点时，不能把命名尾部当作填充吞掉。固定偏移只有在宽度、符号和边界匹配时才能换算成下标。对应的有符号或无符号类型可以查看单个元素，不能拿它当成另一个数组递增。保留短路、读写顺序及动态地址计算。
- 无法证明时保留合法的 C `struct`、必要填充、对齐和 `frame.成员`。例如类型化指针外传、转换成整数前还在做指针运算、宽窄值混用、按下标读写尾部、手工命名或可能跳过指针初始化。整帧基址外传、访问落在填充中或范围不明时保留整条记录的原始字段和原始偏移。保留共享记录时，同类型的相邻普通成员可以在同一个 C 声明中列出，但严禁跨字段重排、丢掉数组维度、把指针星号套到别的名字上，或把一次跨字段写入改成只写一个局部量。必要填充可与上一字段同行，但仍是实际声明，不能只留注释或省掉字节。
- 显示替换只在 `tools/common/reading/StackLayout.cpp` 生成一份可逆编辑计划，`tools/neverd-gui/LibraryCodeView.cpp` 和 `app/CodeView.cpp` 负责界面坐标、状态和导航。保留取址、读写宽度和数组范围；同名局部量、注释、字面量、普通结构或不确定的布局不能靠字符串替换消掉。查找隐藏内容应能展开，跳转、重命名和引用仍对应原文。
- 对 HighC 和 LLVMC 分别编译默认视图的完整文本（展开头文件及常规折叠）与完整布局文本。全文复制会还原原文，不能代替前一项验证。编译通过也不代表语义正确，另用编译器的结构布局和优化后的读写核对实际偏移、宽度、对齐、总大小和取址覆盖的字节区间。用自制样例从一个视图写入、从另一个读出；不要运行驱动。
- 不要为了让 F5 少几行，在 HighC、LLVMC、IR 或栈恢复里删整帧、裁剪填充、拆开可能别名的对象。是否能缩栈要看地址逃逸、可观察字节和跨字段访问的证据。用完整导出和回编判定，不能把默认窗口看不见 `gap` 当成栈大小已修复。
- 复验时同时看两条路径：下述离线驱动的 `0x12190` 是无整帧对照，`0x111E0`、`0x12D30` 是共享存储对照，`0x12270`、`0x12360` 检查独立标量与后段数组。检查关 → 开 → 关、下标与原成员的导航、全文复制和导出。回归入口见 [GUI 测试](docs/testing.md)，长期规则见 [C 质量 skill](.agents/skills/neverd-x64-c-quality/SKILL.md#stack-layout)。不提交驱动和导出的源码。

## 当前在做什么

**HighC 和 LLVMC 的单函数、整模块导出均已修复原例：三个局部量、三次三参复制，没有额外整帧。** 指定基线上的重编和回归已完成，合入 `dev` 前又在合并后的树上复跑了一遍，见[合入主线时处理的冲突](#合入主线时处理的冲突)。

[异常处理的第二轮](#异常处理的第二轮)记录了当时的 x64 回编结果。104 份未通过语法检查的 PE 导出里，80 份 Thumb 换用 Clang 23 即可编译，另有 24 份 ARM64 需要 Microsoft C++ 异常分发桥接。后续进展见[分架构复验](#12-月-30-日分架构复验)。

工作台实际调用的 worker 已对过 CLI；没有修改驱动或 UI。工作台基于原来的界面分支，交接分支基于上面指定的较新快照，并包含 SPARC 专项改动。**请从交接分支重建，不能把本机工作台当成分支产物。** 先按下面的最小复验确认环境，再评审跨 ABI 的变更和剩余保守回退。

**建议阅读顺序**：先看[接手顺序](#没做的事和接手顺序)，再按[最小复验](#最小复验)在自己的工具链上重现。定位问题时查[代码与测试入口](#从哪里接手)，不要把每个仍需完整布局的栈都当作回归。

## 目标与边界

从同一个二进制导出 HighC 和 LLVMC，回编时只保留能被原程序观察到的存储和调用参数。不能按某个函数名、地址或固定栈大小替换。不能为了缩短伪代码而丢掉相邻字段、部分写入前的初值、异常处理器或外部调用能读到的字节。导出的 C 栈与 LLVM IR 的物理帧是两种契约，不要求数值相同。

原问题：x64 PE 驱动，SHA-256 `4a8b6b462c4271af4a32cf8705fa64913bfcdaefb6cf02d1e722c611d428cb16`，映像地址 `0x12190`。只做离线分析；二进制和导出的驱动代码不提交。原函数先保存三个 8 字节寄存器，再减去 0x40，正常路径共占 88 字节，不是 64。展开记录没有语言处理器。此前 HighC 和 LLVMC 额外生成 200 / 264 字节的共享对象，最后一次复制带了两个并不存在的栈参数。

## 已做

### 物理帧与 C 局部量

- 沿控制流传播 SP，区分入栈、恢复、合流、真正的栈上方访问；在异常入口使用能证明的栈位置。保留真实的变参读取和共享存储。
- 两条 C 路径对有界借用做内存范围判断。原例三处调用各有三个实参，三个独立局部变量，第三个先清零再写低四字节。
- 识别用未知寄存器占位、随后用输入数据完整初始化的私有局部量。只消除不可观察的旧值，不删除真实的输入读取。不把已切换栈基址后的同名偏移当成同一批实参。
- LLVM 的内存内建函数和被优化成同址窄写的情况分别验证，包括跨调用保留的独立变量。空的用户变量表不代表栈被编辑过；对地址本身的观察、动态长度、跨字段读写及分析员的实际编辑不能按无观察者处理。
- 当标准库需要栈内缓冲区时，LLVMC 不再把合成首字段的地址当作整个缓冲区的地址。此前 96 字节的 `snprintf` 目标会被检查为 8 字节并终止；现在按实际共享记录取地址，声明明确的子对象仍受自身边界检查。

### 导入、指针捕获与部分写入

- 让 Windows 的头文件、导入表和无头文件路径使用一致的可调用内存例程原型。保留有效间接调用的调用约定和栈清理量。
- 整模块优化可能把不变导入槽的读取折叠为外部符号。逐调用记录槽和原始链接名，不把 LLVM 值引用当作快照：`replaceAllUsesWith` 会把元数据里的引用也改掉。LLVMC 允许同一导入的占位符提升为正式声明，但改名、换目标或只有同名而没有槽位证据时，不能据此拆帧。
- HighC 保存函数指针时保留头文件指针参数的限定符。只改实参强转能消除部分告警，但仍会通过不兼容的函数类型调用。
- Win64 头文件中的按值结构体或联合体，若 ABI 确认单寄存器直接返回，且 LLVM 整数载体等宽，LLVMC 可以保留参数原型；不对隐藏返回、未知传递方式或用户声明套用。HighC 对同宽地址参数直接传递地址位，窄读指针先经 `uintptr_t`。
- 修正 32 位连续压栈、已绑定实参的冗余写入、动态对齐后跨字段复制和 Win32 finally 入口。区分 32 位地址的末端零扩展、实际截断和 get-PC 调整。前驱可提供唯一的 SP 定义，不能据此前推内存值。跨字段借用保留连续记录，不移除字段间真正的洞。
- 未优化的调用方可能把输入指针保存在私有栈字里。同块、完整、未改写的值才用于判断后续的字段读取；单字节覆盖、调用接触该槽、落入被调用方栈或跨块就放弃。保留溢出槽本身的写入和读取。
- 寄存器传参不等于没有栈访问。Linux 和 macOS 的 AArch64 未优化输入会把固定长度暂存到栈，第一次复制后再读，作为第二次的长度。仅当中间的写入、调用目的区和调用栈都碰不到该槽，才同时更新绑定操作数和 ABI 记录。只改后者时 HighC 会继续用旧值，LLVMC 会拒绝发射；不要放松该一致性检查。
- 未优化的 Windows ARM32/ARM64 输入还会保存从导入表读到的函数指针。证明宽度、槽位和跨调用存活后，保留首次读取的指针值，不能在后续调用时重新读导入表。对部分覆盖、别名、栈已回收及带重定位的位移做反例检查。
- 校验 x64 PE 可执行区中有边界证据的只读文本；导入宽格式的可变参数边界在常规分析和单函数重新分析中一致。抽查的 8 个函数（含原例）均能生成两套可编译 C，7 处宽字符串内容及终止符已核对。

### 传参位置、栈中混合字段与独立编译

- 实参位置：只用第 1 和第 6 个字，不代表是两个参数。HighC 保留到最后一个已定位实参的前缀，不把 Go 等私有约定当作平台 C。两路共用的栈参数识别按原生位宽解释负调整，避免将 32 位 `sp + 0xffffffd0` 当作向上移动近 4 GiB。
- 整数与浮点寄存器分开分配时，第 9、10 个 `double` 走栈不代表所有整数寄存器都传了值。HighC 按实际载体顺序保留位置，两路共用的叶函数摘要不把未读的整数占位项提升为调用方输入。Win64 仍按同一位置选整数或浮点寄存器。对齐检查只验证地址，紧随的实际载入才决定读了几个栈字。
- 直接调用的一个栈字可以来自多次写入。macOS arm64 会把结构体尾部和下一个浮点参数放到同一字的两个半区，不能因为一次来自浮点寄存器就丢掉。按调用栈参数区起点、ABI 槽宽和目标端序组合每个字节的最后一次写入。后写的完整字盖住旧字段；后写半字只盖住对应部分。
- macOS 对象文件：装载时保持各节原地址，局部绝对指针和 x86-64 局部相对位移不能再叠加目标节基址。外部 `SIGNED_1/2/4` 的字段已经扣过末尾立即数宽度。只测动态库看不到这些差异，要同时测链接前的对象文件。
- 区分参数的位置和实际读取。叶函数只读栈上的第九个字时，调用方不因此多出一排传入寄存器。被调方没有一起导出时，也必须先证明哪些位置没被读，才能把这些位置的未知值换成零；读取了未写入的槽则要保留显式未知。PE 中导出名本身不是可调用证明，不能把所有导出都变成代码边界。
- C23 中 `f()` 表示无参数。单独导出调用方时，有完整的固定整数参数证据就保留声明，不用变参凑数。ARM EHABI 内联紧凑记录虽然标注了展开例程，但没有语言处理器数据。这条判断只服务于源码声明，不改变异常提升。

### 不同架构的返回证据与异常路径

- 分开判断调用方读了哪些返回字节、被调用方确实定义了哪些字节。区分 REP 填充值和写入游标。
- 与工作台原基线 `97091ba751` 相比，交接基线在 `PipelineWideIntReturnEvidence.cpp` 已有窄返回值保护（`efe09f4047`）。保留这条保护，先排除仅返回低字节的投影，再判断其他出口和高字。去掉保护时，新增的交叉用例在 ARM、RV32 和两种字节序的 PPC32 上都会错误推宽。
- 检查 ARM/Thumb 条件返回路径和 PowerPC 入口回链。仅去掉已证实不可见的存储；推断不足的间接调用和未绑定的代码指针继续拒绝。
- 区分 n32 的 64 位寄存器与 32 位地址。只有确认了完整地址位的符号扩展或已证明的字检查才参与恢复。n32/n64 的有界传输还要核对延迟槽、实参区、实际导入槽以及保存的返回链接。运行时加载不能换成 GOT 初始字节。
- 保留 MIPS 对齐检查并让检查和访问指向同一存储。o32/n32/n64 的溢出槽按字节判断重叠。只有直接被调方已独立证明不会写到调用方栈，才对依赖这条事实的失败调用方重试一次；不递归推断，不外推到未识别的间接调用。
- 修正 MIPS 的无条件链接分支和跨唯一后继的双字结果读取；当另一条路径独立定义了双字返回时，允许精确的零比较证明早退出的高字。没有读取证据时不自动把两个寄存器当成一个返回值。
- SPARC：V9 栈顶为 `%sp + 2047`。按栈顶对齐，实参位置仍按寄存器位移描述；栈私有性不足时不去掉偏置。区分窗口搬运与真正的参数读取，保留流入返回寄存器的输入。低位 OR 只计入对齐已证明且原先没有置位的部分。
- 区分仅有异常元数据、真正的处理器与异常清理。前者不再输出没有 catch 的 try，真正的清理仍沿异常边执行再重抛。macOS 上仅由栈读写恢复的调试指针也要声明所指类型；以整数返回它的地址位时通过 `uintptr_t` 转换。

## 从哪里接手

| 观察点 | 先查这里 |
| --- | --- |
| 物理 SP 与 IR 帧 | `lib/ir/med/lower/LowToMedStack.cpp`、`lib/ir/med/abi/MedCallingConv.cpp`、`lib/backend/llvm/emit/MedLLVMFuncBody.cpp` |
| 占位写、参数区与异常观察 | `lib/ir/med/pass/MedPrologueSaves.cpp`、`lib/ir/med/pass/MedBoundCallStackArguments.cpp` |
| 调用目标、实参及栈清理 | `lib/ir/low/ImportCallee.cpp`、`lib/ir/med/lower/LowToMed.cpp`、`lib/pipeline/PipelineCallAbi.cpp` |
| 整模块、指针捕获与声明 | `setLLVMImportSlot` / `getLLVMImportSlot`、`HighCWriter::fixedCalleeFunctionType`、`LLVMCWriter::prepareSourceImportPrototypes`；先跑 `CDisplayFrameRecord.AResolvedSymbolKeepsOnlyItsOwnCallSlot` 和 `ACallUsesThePointerTypeItActuallyDeclares` |
| 混合传参及对齐读取 | `incomingRegisterArity`、`HighCWriter::emittedParamIndices`、`lib/ir/low/CallRegisterEffects.cpp` |
| 两种 C 的对象范围 | `lib/backend/c/CFrameMemory.h`、HighC/LLVMC 各自的 FuncWriter、`lib/backend/c/pass/LLVMC/LLVMCDeadStoreAnalysis.cpp` |
| 有边界检查的头文件调用 | `lib/backend/c/LLVMC/LLVMCStmtWriter.cpp` 的 `headerFrameArgument`，回归用例 `CDisplayFrameRecord.AHeaderBufferIsNotBoundedByItsFirstMember` |
| 只存在于内存里的调试局部量 | `lib/backend/c/HighC/HighCEmitter.cpp`、`HighCSourceNames.cpp`、`HighCExprWriter.cpp` |
| 入口 GP、延迟槽及栈中链接 | `lib/ir/med/lower/MIPS/PICGlobalPointer.cpp`、`lib/ir/med/pass/MIPS/MedMIPSReturnTargets.cpp` |
| 双字返回与窄投影 | `lib/pipeline/PipelineWideIntReturnEvidence.cpp`，回归用例 `ReturnContracts.AZeroExitCanSupplyTheUnwrittenSecondWord` |
| 稀疏实参与负位移 | `HighCWriter::emittedParamIndices`、`detectStackParams`，回归用例 `CDisplayFrameRecord.SparseArgumentsKeepTheirRegisterOrStackPosition` 和 `MedStackAlignment.StackParametersFollowSignedNativeFrameAdjustments` |
| 单独导出调用方 | `lib/pipeline/PipelineHighIR.cpp`、`lib/pipeline/PipelineCallAbi.cpp`；回归用例 `RecordCallContract.SparseStackInputDoesNotPromoteTheCallersRegisters` |
| 混合传参与跨节常量 | `lib/ir/med/abi/MedABIPass.cpp`、`lib/loader/MachO/MachORelocations.cpp`；回归用例 `MedABIPass.DirectStackWordsUseTheirLastWriterPerByte`、`AArch64_VariadicSaveArea.NamedScalarAndAggregateSpillsRemainParameters` 和 `X86_64_CallAbi.AStackDoubleCalleeIsDeclaredAsItIsDefined` |
| SPARC 栈偏置与窗口 | `stackPointerBias`、`privateFrameBias`、`incomingBytesReachUse`；见 [SPARC 说明](docs/sparc.md) 和 `unittests/lift/SPARCTests.cpp` |
| Windows 头文件 | 先改 `scripts/windows_types/` 与原型拥有层，再生成六个用户态/内核态目标库；不要只改生成结果。 |

## 已核对的结果

最终 Release 构建跑了 79 个 CTest 标签，按实际注册计 **18,265 通过、318 跳过、0 失败**（共 18,583 项）。其中 66 项串行，其余 18,517 项批量运行。跳过项涉及主机架构、目标运行库和外部样本要求。下面的语法、布局和运行对照另计，不能与 CTest 相加。

### 原始驱动

| 观察点 | 修复前 | 修复后 |
| --- | --- | --- |
| 单函数导出 HighC / LLVMC 的共享对象 | 200 / 264 字节 | 无；各用三个 8 字节局部量 |
| 三次复制的实参数量 | 3、3、5 | 3、3、3；调用返回 void |
| LLVM IR 栈存储 / 入口位置 | 264 / 104 | 104 / 104 字节 |
| 单函数回编 -O2，Clang 与 MinGW GCC 各自的 HighC / LLVMC | 264 / 328 字节 | 72 / 72 字节 |
| 整模块回编 -O2，Clang 的 HighC / LLVMC | 264 / 328 字节 | 72 / 72 字节 |
| 整模块回编 -O2，MinGW GCC 的 HighC / LLVMC | 编译失败 / 328 字节 | 40 / 72 字节 |

旧 HighC 的 200 字节是前缀 48 + 字段 24 + 尾部 128，LLVMC 的尾部是 192。它们是合成对象的大小，不是原程序分配量。原函数的 88 字节包括三个保存寄存器。IR 保留目标 ABI 要求的入口余数，向上对齐 88 到 16 的倍数后再加 8，得到 104。回编表格用各自的减栈加保存寄存器计数，不含调用指令压入的返回地址，不能据此要求 C 编译器复制原序言。

- 用合成函数分别改变出口数（1/2/3）和展开表（有/无），六次 IR 帧都是 104，所有返回前 SP 都回到入口。未知外部调用仍保留共享存储，不按名字或固定参数个数猜测。
- 目标函数用两套 C、两个优化级和本地替身检查 4,096 组结果；没有加载、运行或重写驱动。调用方及相关函数内的 14 处复制两路都是三参。LLVMC 的 basic 和 O0 至 O3 均检过。
- 整份输入两路 × Clang 与 MinGW GCC × `-O0/-O2` × C17、C23 共 16 组 Windows 目标文件编译通过，无警告。这里用的是 MinGW 目标头文件，不是原生 WDK。表中只量原函数，不对整份程序作运行等价声明。仅新增调用绑定元数据前后，原函数的 IR 交给 `llc -O0/-O2` 生成的两个对象分别逐字节相同。

### 合成样本与跨架构对照

- 独立合成 PE 对照：已知系统模块与来源不同的同名导入，两个输入优化级、两条路径、单独和整模块共 16 份导出。64 次严格语法检查通过；用复制替身检查捕获指针的函数类型和返回值，2,048 次比较一致。
- macOS arm64 的 `ItaniumSourceEH.CatchesMatchAsTheOriginalDoes` 同时核对匹配、析构和向外重抛的顺序。带调试信息的 `classify`、`by_value` 在 HighC、LLVMC 和两档优化下一共 8 次导出回编通过。
- 单独用 x86-64 Linux sysroot 生成 `X86_64_CallAbi` 的格式化和栈缓冲区输入，在 macOS 用原版系统头回编。两组输入、两档输入优化、两条 C 路径和两档回编优化共 16 组；每组比较 5 个输入的输出和返回值。未关闭编译器的对象大小检查。
- 合成输入覆盖 23 个 ABI/字节序组合（Windows 4、Linux 17、macOS 2）。原始输入 `-O0/-O1/-O2`，两条 C 路径分别以 `-O0/-O2` 回编，包含移动、短清零与单独的 MIPS PIC/CPIC 对照。1,116 个回编组合、267 份 IR 汇编、12 个原始 PIC/CPIC 控制均通过。使用本地替身和指令模拟，不代表已在 23 个原生系统上验证。
- 对未优化的复制和移动样本，Windows x86/x64/ARM32/ARM64、Linux x86/x64/arm64、macOS x64/arm64 两路共 36 份输出都不再保留整块栈。在 10 个目标上使用相同机器码和同一 Clang 测量回编栈：80 项中 76 项减小、4 项不变。
- 在 Apple Silicon 上直接运行 arm64、通过 Rosetta 运行 x86-64，使用系统内存函数和独立编译的源程序作对照。5 个合成样本 × 2 个目标 × 3 档输入优化 × 2 条 C 路径 × 2 档回编优化，120 组各 1,024 个输入，122,880 次比较一致。
- 混合传参另测 4 组算术用例（每个架构各 2 组），分别生成 Linux ELF 对象、macOS Mach-O 对象和链接后的动态库。两条路径以 `-O0/-O2` 回编，用独立编译的参考函数对拍，48 组共 49,152 次比较一致。这是 macOS 主机上的数值对照，不代表已在 Linux 主机原生执行。
- 稀疏参数：138 组输入的回编对拍从 288/552 增至 552/552，26,496 次比较一致。单独验证调用方时，10 个目标上同时导出两端从 94/160 增至 160/160，只导出调用方从 48/160 增至 160/160。15,360 次比较和 160 份 C23 语法检查通过。24 项未初始化槽位对照中，4 项未读输入不报错，20 项确实读取的保留显式失败。
- SPARC V8/V9 另有 47 份 IR、188 组回编。164 组运行共比较 2,464 个输入；24 组 V9 手写窗口切换仅核对签名、IR 与编译，未计算为运行通过。

### 异常入口与真实记录大小

- 异常语料每个文件只选同一入口，480 个文件 × 两条路径：960 次导出成功，目标语法检查从 848 增至 856，无新增失败。按格式归一后：ELF 120/120、Mach-O 56/56、PE 680/784。各入口异常标注、已有 trap 和拒绝计数不变。**导出成功不代表能回编，更不代表异常分发已验证。**
- 其中 493 份的显式间隙变小，464 份不变，3 份变大。变大的都是同一类 x86 SEH 入口：三个 4 字节实参槽不再作为独立字段，原布局仍须保留，间隙因此多出 12 字节。目标 Clang 核实这三份的结构体前后都是 160 字节。

**直接比较整帧对象，而不是数 `gap`。** 前后均通过目标语法检查的 848 份中，327 份没有合成记录，521 份有 529 个对应的帧对象。用相应目标的 Clang 加 `-fsyntax-only -Xclang -fdump-record-layouts` 读结构体大小，按同一输入、入口、后端和记录配对。结果是源码对象的 `sizeof`，不是回编机器码的实际减栈量。语法单侧通过或两侧都失败的不在这个比较中。

| 格式 | 变小 | 不变 | 变大 | 配对对象总字节数（前 → 后） |
| --- | ---: | ---: | ---: | ---: |
| PE | 338 | 88 | 0 | 102,096 → 80,320 |
| ELF | 77 | 2 | 0 | 10,840 → 6,632 |
| Mach-O | 24 | 0 | 0 | 3,872 → 2,720 |
| 合计 | 439 | 90 | 0 | 116,808 → 89,672 |

## 最小复验

在本仓库根目录使用 Release 测试构建。构建选项见 `CONTRIBUTING.md`，完整语料需另行配置；下面是可先运行的小集合，并非全部覆盖。

```sh
python3 scripts/build.py build-release --parallel 4 --target neverd_shared neverd \
  NeverDMedStackAlignmentTests NeverDMedPrologueSavesTests \
  NeverDCDisplayFrameRecordTests NeverDLLVMCFrameMemoryTests \
  NeverDI386CallContractTests NeverDMIPSFlowTests NeverDMIPSPipelineTests \
  NeverDMedCachedCallTargetTests NeverDReturnContractTests \
  NeverDRecordCallContractTests NeverDELFIntegerTargetTests
ctest --test-dir build-release -C Release --output-on-failure --parallel 4 \
  --no-tests=error -L '^NeverD(MedStackAlignment|MedPrologueSaves|CDisplayFrameRecord|LLVMCFrameMemory|I386CallContract|MIPSFlow|MIPSPipeline|MedCachedCallTarget|ReturnContract|RecordCallContract|ELFIntegerTarget)Tests$'
```

本机交接构建在上述 11 个标签注册了 1,226 项，1,217 通过、9 跳过、0 失败。跳过项都在 `RecordCallContract`，需要 Linux 主机或原生 glibc x86-64。另跑 `NeverDHighControlFlowTests`、`NeverDFPParameterMaskTests`、`NeverDHighCallParameterForwardingTests` 三个标签，1,418 项全部通过。不同标签可能包含同一个测试，不把各轮结果相加。

对回编问题，同时改变**原始输入的优化级**和**导出 C 的优化级**。同一输入只把回编从 `-O0` 换到 `-O2`，不能覆盖编译器是否在入口压栈、是否把导入槽或参数保存到局部等差异。

仓库中的单元测试无需原驱动或额外压缩包。复跑上述合成矩阵时，另取交接附件 `frame-handoff-checks.tar.gz`（SHA-256 `1fa82be570b36c9c2e005e91ebdb4ca3a945150f74812d95d90d4e0acc2ec4fc`）。解压后先在 `frame-checks-v6` 内核对 `SHA256SUMS`，再按 README 运行 `frame-checks`、`slots`、`pairs` 和 `sparc` 四组检查。另有 `pe-unit.py` 验证整模块与捕获调用、`mixed-replay.py` 验证混合传参。有相同语料和目标头文件时，可用 `eh/check.py` 复验语法与整帧布局。只对本次自行生成的完整结果运行 `native_mac.py`。附件不含驱动和二进制语料，不随源码提交。

若持有相同 SHA-256 的原始样本，将 `BIN` 指向样本绝对路径，`ND` 指向刚构建的 CLI，在空目录运行：

```sh
"$ND" decompile --no-debug --func=0x12190 "$BIN" -o high.c
"$ND" decompile --no-debug --func=0x12190 --llvm "$BIN" -o llvm.c
"$ND" export --format=ir --no-debug --func=0x12190 "$BIN" -o frame.ll
llvm-as frame.ll -o /dev/null
"$ND" decompile --no-debug "$BIN" -o high-all.c
"$ND" decompile --no-debug --llvm "$BIN" -o llvm-all.c
```

用目标 ABI 分别重新编译单函数与整份 C，同时检查完整帧、调用次数、各实参、部分写入前的初值和所有退出路径，不只比较行数。不需要加载驱动。

## 异常处理的第二轮

HighC 和 LLVMC 同步修改，每处规则只有一个归属层。规则写在 [架构说明](docs/architecture.md)，测试入口写在 [测试指南](docs/testing.md)，Windows SEH 的现状和未完成项写在 `.agents/skills/neverd-windows-seh/references/state.md`。

### 怎么验证

- **语料整份回编。** Windows EH 语料的 x64 样本整份导出，用 Clang 23 重编、链接，在 Wine 下和原程序对跑。每种 C 各 132 个程序，`-O0/-O1/-O2` 三档的退出码和输出都一致。运行时要用微软的 `vcruntime140.dll`：Wine 自带的 `__C_specific_handler` 连原程序都跑不对。
- **随机 SEH 程序。** 语料里的故障和怪异跳转太少，所以另外生成随机的 SEH 函数，用 Clang 和两个版本的 MSVC 共八种配置编译原程序，再从两种 C 回编对跑。每个差异都缩到最小并查明原因。
- **随机控制流。** 只针对 LLVMC 打印器：随机生成控制流图，比较 IR 和打印出的 C 走过的块。最终版本 208 万个函数无差异。
- **内核映像。** 19041 的 `ntoskrnl.exe` 整份导出：HighC 约 4.5 分钟、17.5 GB 内存，LLVMC 约 12 分钟、27 GB。LLVMC 没有一个函数丢掉 `__try`，HighC 没有填不出的 `__finally`；整个不导出的函数 HighC 有 12 个、LLVMC 有 452 个，都带原因。再用 Clang 对两份导出各做一遍语法检查，按报错种类逐类看。映像和导出的代码不提交。
- 仓库内的对应测试是 `NeverDSEHSourceRunTests`、`SEHExitRouting.*`、`SEHCallbackFrame.*`、`SEHTryBlocks.*` 和 `LLVMCValues.EveryBlockPrintsWhereItsPathsLead`。两个随机生成器没有提交。

### 修了什么

- 受保护代码里没人用的读取 `(void)*p` 和写回原值的 `*p = *p` 会被删掉；内核的探测函数因此不再探测页面。现在 COFF 映像保留这两种访问。ELF、Mach-O 和 Go 仍会丢，Go 的空指针检查也在其中。
- LLVMC 和原生 IR 里受保护的读写是普通访问，处理器可能看到原程序不会出现的内存状态。现在都是 volatile。
- 一条机器指令对应多个 LLVM 块时，后面的代码会掉到 `__try` 外面。
- Windows x86/x64 的除法异常以前报成非法指令，现在报除法异常。
- 局部展开、x87 状态交接、分块布局、跳转表、尾声内的作用域：帧证明在这些情形会放弃，函数因此丢掉 `__try`，或者留下 C 里无法执行的 `_local_unwind`。
- `setjmp` 拿到的是原程序的帧；GS 记录只带展开位时被拒绝；处理器自己展开到父函数时没有回到正确位置。
- LLVMC 打印器把 36 个 Rust 和 C++ 文件中 726 处受保护调用的正常返回送进了着陆块；从栈上重新读出的地址会被再次重定位；Win64 的 `%s` 参数是原映像地址。
- HighC 在外面有强制转换时会删掉结果没人用的调用。
- LLVMC 里处理器必然恢复父函数时，跳转前的赋值全部丢失；只有一段受保护代码的函数还会从 `__finally` 里直接 `goto` 出来，Clang 编译到这里会崩溃。

这些问题在交接基线上同样存在。

之后把 19041 的 `ntoskrnl.exe` 整份导出成两种 C，各用 Clang 做一遍语法检查，又查出几处：

- 回调（过滤器、终结处理器）拿到的帧。带帧寄存器的 x64 函数用了 `_alloca` 之后，运行库仍从帧寄存器取建立帧，帧证明却把栈指针的移动当成帧的移动。内核里 4 个函数的过滤器因此在 HighC 里不带帧调用（实参不足，交接基线同样），LLVMC 传的是宿主编译器的帧（本分支把这些函数的 `__try` 恢复出来之后才有）。
- 回调自己不读帧、只把帧留给被调用者时，LLVMC 当它不读帧。
- ARM64 上嵌套在处理器里的处理器，拿到的是外层处理器收到的那个帧（X1；带 GS 时是外层继承的 X19）。LLVMC 以前给语料里 15 个这样的处理器传宿主帧，另有 15 个带 GS 的函数没有 `__try`。
- 回调要读帧而帧证明不出来时，LLVMC 现在整个函数不恢复 `__try`（带说明），HighC 在过滤器的子句前打印 `#error`，都不再传别的帧。
- HighC 的单函数视图（`--func`、会话）不打印过滤器，以前调用它时只传异常指针，过滤器读的局部量的赋值也会被当成死代码删掉（交接基线同样）。现在视图知道过滤器的形状，和整份导出一样传帧。
- x64 带错误码的异常入口（缺页、通用保护等）进入时栈指针在 16 字节边界上，以前按普通调用排栈，`movaps` 的对齐检查必然失败：内核 18 个入口在 HighC 里有 132 处必然中止的检查，LLVMC 在第一处就截断函数（交接基线同样）。现在看函数自己的展开记录：第一条指令之前只有带错误码的机器帧时，按对齐的入口处理。
- LLVMC 把受保护范围里被优化器排到结束标记之后的块印到了 `__try` 外面。内核 4 个函数的 `ExRaiseDatatypeMisalignment()` 因此不在捕获它的 `__try` 里，其中 3 个能通过编译。这一处是本分支早先的修改引入的，交接基线没有。
- 处理器用局部展开把父函数恢复到某处时，HighC 印的是正常路径留下的寄存器值，保存寄存器在恢复点有多个定义时两种 C 都可能取错（交接基线同样）。现在恢复点有自己的入口块：结果寄存器是运行时留下的 0，保存寄存器取受保护范围里一直不变的那个值，其余的按未知处理。内核 18 个函数的结果因此从静默的错值变成 0，其中 13 个是 `KiVerifyXcpt` 系列。

### 回编导出 C 时要注意

- 必须加 `-fasync-exceptions`，否则 Clang 看不到 `__try` 里的访存故障，会直接删掉处理器。MinGW 目标还要加 `-fms-extensions`。
- 整份 HighC 可能已定义带名字的导入跳板。Win64 上先查原始跳转目标和导入表。若生成的目标文件定义了函数、只缺对应的 `__imp_` 槽，让导入库只提供该槽，保留生成的函数。链接后对照映射文件和 DLL 归属，见[测试指南](docs/testing-details.md#linking-named-win64-import-thunks)。不要对所有重复定义一律加 `-force:multiple`。
- Clang 自己有几处异常处理缺陷，导出的 C 会绕开：`optnone`、`__declspec(noinline)`、空的 `__try { } __except (0) { }`、`__finally` 末尾按编号跳转，都是为此打印的。MSVC 不受影响，但 `cl.exe` 不能编译导出的 C，因为它用了 Clang 的扩展。
- 用 `--language=source` 导出的 C++ 会带 `catch (...)` 清理，`longjmp` 展开时不会执行它们。要对跑请用 `--language=c`。

## 合入主线时处理的冲突

合并时 `dev` 已比交接基线多 299 个提交，验证期间又前进了五轮（共三十多个提交），每轮都并入后重跑。文本冲突先后 16 个文件，按两边的意图逐个合并。另外有三处两边都能编译、合在一起却改变结果的地方，`NeverDX86VirtualizationSourceTests` 里 5 条 Linux 内核测试因此失败（其中两条在交接分支上就失败，当时误记成“基线同样”，实际在 `dev` 上是通过的）：

- **绑定调用的栈实参。** 交接分支让调用点的栈实参读取可以越过 `push`、加宽的地址和保存在临时量里的栈指针，直接换成写入的值。`dev` 的 Linux 内核绑定逻辑（`va_list` 游标、`on_each_cpu_cond_mask` 的位图指针）是按调用点那条读取来认形状的，读取被换掉后就认不出来。现在 Linux 内核映像只在“写入和读取用的是同一个栈指针值”时才替换，其余映像不变。
- **开放可变参数调用旁边的局部量。** `dev` 已规定：知道调用点栈指针的绝对位置，并不能说明紧挨着最后一次 `push` 的局部量属于这次调用。但那条测试能过，靠的是栈指针证明在 32 个分支后耗尽额度；分支少于 8 个时 `dev` 自己也会多收一个实参。交接分支补的证明不再耗尽，于是这里也多收。现在按地址形式判断：从某个栈指针值往下寻址的字（帧指针下方的局部量）不算这类调用的实参，与证明走了多少个分支无关。
- **循环里不平衡的 `push`。** `dev` 的测试要求不平衡时帧不到 96 字节，但第一遍执行时第三次 `push` 就写在入口下方 96 字节处，按 72 字节排帧会写到帧对象外面。交接分支的帧范围分析给出 96。测试改为：两种情况帧都至少 96 字节，只有平衡时才把 `push` 上方读到的字认作第七个参数。
- **参数位置。** 交接分支让两种 C 都按平台约定的位置保留参数，未读的寄存器位置不再被压缩掉。`dev` 新增的 AVR 目标有一条测试按压缩后的形式断言：只读一个栈上参数的被调函数只剩这一个参数。合并后它保留前面 9 个未读的寄存器位置，调用方也不再凭空多出 9 个参数（`dev` 上会多）。测试和 AVR 指南按保留位置的形式改写。

合并后的耗时也对过（同一基线，交替六轮取中位数）。六份常用输入里五份与 `dev` 持平（HighC 0.995–1.034 倍；LLVMC 六份都在 0.98–1.02 倍）；capstone 的 HighC 导出起初多用 28% 的 CPU，全部来自一个函数：本分支多解出指令解码函数的 11 张跳转表（每张都对过机器码里 `cmp`/`ja` 的界），它从 2,247 行变成 33,460 行。这个函数的转换时间大半花在调用实参的寄存器回溯上（每走一步线性找一次块，每进一个块重建一次合流索引）。改成每次转换保留一份查找表后，该函数的转换从约 16 秒降到 10 秒以内，语料 1,098 份导出和 capstone 的文本逐字节不变。现在 capstone 整份导出多 15% 的行，多用 15% 的 CPU。

## 12 月 30 日分架构复验

按原程序、HighC 和 LLVMC 三方比较。以下是各次本地运行的记录，未执行的路径和导出中的分析标记仍须单独检查。

- **ARM 与 ARM64。** 原先缺 Microsoft C++ 异常分发的整份导出已能回编。四轮 Windows 10 ARM64 客户机的结果按映像去重后，112 个正常原件对应的 224 个回编程序都与原件一致。另有 8 个 clang-cl ARM64 原件自身异常退出，对应 16 次结果相同，单列在[测试指南](docs/testing-details.md#exception-flow-as-c-execution-qualification)。这 240 份导出都保留了分析标记。后来固定 `_CxxThrowException` 的原型，VS2019 Thumb `/GS /O2` 的 `cxx_eh_probe` 和两份改变输入的对照都在两种 C 中提前中断。`a92e909128` 修改了显式实参的识别，见 `WindowsEHCorpus.ThumbCxxOptimizedGuardedIndexStaysBelowTheLastHome`。在同一客户机环境中复验了全部 72 次运行。两种 C 都通过原版探针，改变输入后分别得到预期的 `nested=-100` 和 `nested=-200`，原先提前中断的六次均与原件一致。
- **32 位 x86。** 两种 C 各回编 72 个程序和 12 个配套 DLL。Windows 10 x64 的 WoW64 和使用微软 x86 运行库的 Wine 都跑过这批文件。72 个原件均满足预期，两组回编程序的退出码、标准输出和错误输出均与对应原件一致。跨环境逐字节核对了 216 次执行的输出。36 次 `xcpt4` 各核对 90 行，其中 29、58、61、87、89 明确跳过。Windows 10 ARM64 上的最小 x86 程序超时，该环境未计入。原生改写的除零和商溢出另有独立测试，见 `b44bbb751c`。
- **Microsoft C++ 调用记录。** 同一函数里受保护的同步调用依次使用记录，LLVMC 现在只为当前这次函数执行保留一份，分别取所有调用要求的最大尺寸和最严对齐。正常路径先取走返回值，异常路径另存续执行位置。`24fa633094` 的三次调用在 ARM64 的 `-O0` 和 `-O2` 下原来各占 24、56、24 字节，现共用 56 字节。在 Windows 10 ARM64 上，两个原件及各自的 HighC、LLVMC 回编程序依次输出 `5687`、`21`、`257`、`53`，对应正常返回和三个调用点分别抛出异常。x64 版在 Windows 10 和 Wine 上的结果相同。
- **ARM 客户机复验。** 这轮运行含上述两组，共 30 组 ARM64、32 组 Thumb。逐一核对了 76 份配套 DLL 和 186 次执行的退出码、标准输出及错误输出。46 个原件正常返回。另外 16 个 Thumb 原件改变了探针输入，均返回 1 并报告 `nested=-100` 或 `nested=-200`，其余字段仍为 `cleanups=11 rethrow=42 guarded=42`。两路回编程序在 62 组中均与各自原件一致。
- **x64 调用记录与栈帧。** 单独对照 `7b4acde61a` 前后的 132 个 EXE 和 24 个 DLL。HighC 文本均相同，LLVMC 有 47 个映像变化。84 个多调用点函数的记录数组从 346 个减至 84 个，合计从 8,002 字节降至 2,672 字节。用 Clang 23 的 `-O1 -fasync-exceptions` 回编后，按[展开记录](docs/testing-details.md#measuring-a-shared-microsoft-c-call-record)能唯一匹配的 3,183 个 LLVMC 函数里，这 84 个函数的静态栈帧各缩小 16 至 144 字节，合计从 30,896 降至 26,032 字节。其余 3,099 个不变。关闭内联后用 Clang 栈用量报告和 COFF 展开记录交叉检查，6,505 个函数中仍只有同样的 84 个缩小，合计同样少 4,864 字节。合计数只用于逐函数对照，不能推算线程的峰值栈用量。
- **x64 异常路径。** 在调用记录复用前后，Windows 10 x64 虚拟机和 Wine 每轮各运行 132 个原件、132 个 HighC 和 132 个 LLVMC 回编程序。每组映像配套 24 个 DLL。132 个原件均满足预期，每轮 396 次执行的退出码、标准输出和错误输出在两种环境中逐一吻合。72 次 `xcpt4` 各核对 90 行，每次只有第 29 项明确跳过。[测试指南](docs/testing-details.md#linking-named-win64-import-thunks)记录了具名导入跳板和私有可写对象的核对方法。
- **恢复执行时的异常码。** 用 `df2b65a9c3` 的链接方式，在 Windows 10 x64 虚拟机复测了 40 组 x64、12 组 x86 程序。两种 C 各三档优化，均与同环境的原件一致。和 Wine 内置运行库相比，只有 `seh_resume_registers` 的原件和六个回编程序有一行差异。`handled(9, 0)` 读到的异常码低字节在 Windows 为 5，在这次 Wine 运行为 0，因而分别返回 540、40。改用微软的 `vcruntime140.dll` 后，Wine 也得到 540。两种运行库的 `handled(9, 1)` 都返回 41。可用 `NEVERD_TEST_WIN64_VCRUNTIME140` 指定可信的 x64 DLL，对相同程序再跑一遍。
- **x64 间接调用。** 包装函数原样传递入口参数，调用后只恢复栈指针和对 EAX 或 RAX 加减立即数时，两种 C 都保留这些参数。`SEHSourceRuns.AdjustingTheResultKeepsTheArgumentsOfTheCallback` 的正常路径和异常路径分别返回 86 和 269，见 `947ef53bb7`。
- **x64 回调结果写回。** `dfa0322e09` 覆盖了回调返回后将 `RAX` 或 `EAX` 写回已知的可写映像地址，再返回原值或调整后的结果。`SEHSourceRuns.SavingTheResultKeepsTheArgumentsOfTheCallback` 的正常路径和异常路径都核对返回值及其副本。`edfc5c20aa` 增加了按返回值符号决定是否写回的分支。第一行应为 `64 59 59 59 349 344 84 84`，第二行应为 `105 58 2147483648 112`。末尾的 `112` 核对的是跳过写回时仍能读到上次保存的值。
- **x64 回调后复用参数寄存器。** `df52b5d399` 覆盖了把回调结果交给另一个本地函数的情况。后一个函数只收一个参数，回调仍收四个。第三行的 `168 77 158 76` 分别核对最终结果和中间副本的低、高 32 位。`65981757d9` 又覆盖了回调后从已知映像地址读取整数，用于加减返回值。第四行的 `106 56 14 8 33` 可以检出提前读取旧值或漏传入口参数。`2e7cae9052` 增加了根据返回值符号决定是否读取并累加的路径，输出 `140 57 92 2147483648 14`。
- **SEH 回调的高 32 位。** 把 `SEHCallbackMemory.SpelledCallbacksDoWhatTheCallbacksDo` 的本地试验扩大到 500 万个程序，每个用 4 组小值和 4 组高位不同的值，对照回调与展开后语句的解释执行，4,000 万次均一致。人为截去高位时，仅小值的检查未能发现，加入宽值后在种子 `1` 的第一个宽输入上发现。另生成 100 万个过滤器，其中 612,841 个能折成表达式，折叠结果均与原过滤器一致。仓库内保留小规模用例。
- **Win64 入口参数。** `4f1840e54a` 恢复了有固定声明、调用方自己不读且沿途未改写的整宽整数参数。没有声明或其他证据时不补参数。两路 C 各以 `-O0`、`-O2` 回编，核对了不同高 32 位的参数和顺序。
- **Win64 映像内变参调用。** `SEHSourceRuns.PassingWordsToALocalVariadicRoutine` 的第一行 `111 484 3306 17` 核对正常路径、异常路径和长短两种尾跳转。直接尾跳转各自按调用方提供的栈字数转发，只有实际遍历参数的函数需要保存这些字。`e049a59028`、`ec85311fd1` 和 `fed86b1d92` 增加了跨块尾跳转、多级转发和跨块实参设置。
- **变参寄存器的部分改写。** `f44f346318` 和 `3cc7d5df0d` 覆盖了先写 DL、R8B 或 R8W 再转发整个字的情况。低字节来自本次写入，其余字节必须来自相应的入口参数。`c09db894e3` 沿已证实的尾跳转逐级检查所有调用方。任何一处缺少完整的变参寄存器、使用固定声明或分析不完整，都不能用这条规则补齐。其中两行分别是块内改写后跨块跳转的 `10785572 239` 和经过两个独立函数的 `10661156 239`。
- **分支上的变参。** `389cbaafb5` 覆盖两条分支分别准备寄存器和两个不同栈字，汇合后再经两级跳转的调用。最后一行应为 `16595 81 31402 189`。遗漏两个栈字时，两个低位结果分别少 80 和 100。任一路径缺写、窄写、借用未定义寄存器，或调用方自己还要读取这个槽，都不能据此补入该槽及之后的字。
- **两种转发样例的优化级。** 上面两个回归入口都用 `-O0`、`-O1`、`-O2` 编译原件。每个原件分别与自己的六个回编版本对照，见[测试命令](docs/testing-details.md#win64-callback-and-variadic-forwarding)。连同其余 `SEHSourceRuns` 用例，本轮 30 项共 48 个 x64 和 12 个 x86 输入。在 Windows 10 里逐项核对 420 次执行，均与同环境原件及对应的 Wine 记录一致。需要 `vcruntime140.dll` 的 x64 程序在两种环境都使用同一份微软 DLL。
- **Win64 变参中的指针。** `c40932c624` 还覆盖了两个具名参数和格式串指针。`SEHSourceRuns.VariadicCallsKeepTheFormatAndUntouchedWords` 在 Windows 10 和 Wine 上对照原件和六个回编版本（两种 C 各用 `-O0`、`-O1`、`-O2`），均输出 `146 76 32 1092`。
- **PE32+ 映像相对地址。** `SEHSourceRuns.TablesAtADistanceFromTheImageBaseMoveWithTheImage` 验证只读 DWORD 加映像基址的结果仍指向正确的可写对象，也验证有条件地选择两个表项之一。单独读该 DWORD 时仍得到原数。两种 C 在 `-O0`、`-O1` 和 `-O2` 下都与原件一致，见 `9ad1d25bce`。
- **原先缺少 `__try` 的 14 个函数。** `WindowsEHModesCorpus.Arm64CrossingFiltersKeepTheirHandlersInLLVMC` 和 `ClangClX86NestedFiltersKeepTheRegisteredFrame` 核对了父函数里的过滤调用和处理器。只统计整份 C 的子句数会把别的函数也算进去。
- **保存槽的地址传给被调函数。** `Win64CallContract.ACallCanReadTheCalleeSaveItIsHanded` 覆盖了读取槽内字节、读取范围与槽分离和调用范围未知的情况。HighIR 保留 MedIR 未能排除的可见保存，见 `fb65c3a1d3`。
- **可选的表元素地址。** i386 和 x86-64 ELF 原件分别用 Clang、GCC 在 `-O0` 和 `-O2` 下编译。两种 C 再各用 Clang 在两档优化下回编。5 种地址选择各对照 2,048 个输入，32 组都一致。寄存器实参的回归入口是 `SysVCallContract.AnOptionalTableIndexNeedsItsOwnArgumentSetup`。
- **SPARC V9。** 在 QEMU 用户态对照窗口切换样例，108 次运行的 27,648 个返回值都一致。此项没有验证真机上的异常陷阱。

### 同一内核映像的离线复测

使用交接时保留的两份默认 C 和 `edfc5c20aa` 的本地构建，输入是相同的 10.0.19041.6456 x64 映像和配套 PDB。构建用预编译的 LLVM 23。两批默认 C 的 SHA-256 前缀分别为 HighC `32779250463e`、`a1d0a51c0475` 和 LLVMC `67b4989759fd`、`42bb48906a29`，可用来区分这批记录和早先未导出 452 个函数的版本。只做静态统计，未运行映像。

| 统计项 | HighC 交接 | HighC 复测 | LLVMC 交接 | LLVMC 复测 |
| --- | ---: | ---: | ---: | ---: |
| 未导出的入口 | 12 | 12 | 446 | 446 |
| 函数内含映像范围数值的行 | 1,518 | 1,517 | 2,198 | 2,139 |
| 其中落在可执行节的数值次数 | 1,580 | 1,576 | 2,056 | 2,047 |
| 落在只读数据节的次数 | 3 | 3 | 290 | 246 |
| 落在可写数据节的次数 | 1 | 1 | 72 | 66 |
| `return` 行上的映像范围数值次数 | 11 | 11 | 33 | 48 |
| 含 `__builtin_trap` 的行 | 2,016 | 2,025 | 1,002 | 1,015 |
| 栈布局结构体声明 | 10,061 | 8,646 | 8,943 | 7,200 |
| `gap` 字节数组长度合计 | 68,936 | 65,682 | 48,267 | 48,693 |
| `var_` 字节数组长度合计 | 686,341 | 684,185 | 799,474 | 797,721 |

统计数值时只看函数体里的整数字面量，排除注释、字符和字符串。一行可以出现几个数值。LLVMC 的 `return` 行上新增了 19 个数值，移去了 4 个。新增的 19 个在旧版同名函数的其他位置都出现过，其中 17 个落在只读数据节，1 个落在可写数据节，1 个落在可执行节。落在映像范围内只说明该处值得复查，认定指针还需要来源和用途。

两次 LLVMC 导出各拒绝 446 个入口，集合相差一进一出。旧版在 `LkmdTelCreateReport` 里无法恢复对 `RtlCaptureContext` 的间接调用参数。新版能导出这个调用方，同时明确拒绝了表地址不唯一的 `KiSetProcessorSignature`。按两版各自唯一同名的函数配对，HighC 的 25,646 对中显式陷阱净增 12 次，LLVMC 的 25,280 对中净增 11 次。后续要按具体诊断复核。

栈布局按 `frame`、`frame0` 和 `stack_storage` 的结构体声明计数。字节数组逐个拆开逗号并列的声明再相加。LLVMC 的整帧字节数组从 845 个变成 843 个，总长度从 70,128 变成 70,204 字节。声明数下降时仍可能需要更多字节。回编后的实际栈大小另查展开记录。

### 逐项核对返回值与显式陷阱

在上表的复测版中，LLVMC 有 6 个函数的 20 条 `return` 直接返回落在数据节内的整数。按函数入口和 COFF 链式展开记录对照，19 个只读区数值都对应函数内的 RIP 相对 `LEA`。其中 14 处在同一个函数的附加代码段内，写入 `RAX` 后经过普通尾声返回。余下 1 个可写区数值来自展开范围外的一条直接分支，目标块以 `LEA` 写入相同的地址并立即返回。仅查首段会漏掉后面这 15 处。

按同名函数统计 `__builtin_trap()` 的出现次数，一行有两次就计两次。下表仅列两批都能唯一配对、且出现次数变化的函数。

| 输出 | 次数上升的函数 | 次数下降的函数 | 从无到有 | 从有到无 | 次数净变化 |
| --- | ---: | ---: | ---: | ---: | ---: |
| HighC | 13 | 4 | 13 | 3 | +12 |
| LLVMC | 24 | 20 | 3 | 13 | +11 |

HighC 中缺少入口寄存器定义和缺少语义的诊断分别净增 4、8 次。LLVMC 有 19 个函数增加了 36 处报告机器状态未知的返回语句。18 个函数原先各有一处带标签的返回语句，复测时同一句共出现 53 次。不能用这些重复次数推算受影响的执行路径。

另一处新增返回语句对应一个确有 `ret` 的函数。有一路可以在没有写过 `RAX` 的情况下到达出口。按调用方的 7 段关联展开记录核对，调用后有一路只写了 `AL` 就返回。该调用方的地址另有引用，没有找到能限定其全部调用者读取宽度的证据。保留未知值诊断。

### 换基址运行两个编译单元

`d3cb22f5d7` 在 [Win64 回编测试](docs/testing-details.md#returning-addresses-into-a-linked-image)中给回编程序指定了不同的首选基址。此前两个只读数组的原地址恰好在 Wine 中可读，而 Windows 10 上的 9 个 LLVMC 回编程序都因访问违规退出。修复后，跨编译单元返回字符串、只读数组的内部地址和可写数组的内部地址，调用方能重读刚写过的元素以及相邻的元素。

本轮 `SEHSourceRuns` 在 Windows 10 和 Wine 中复跑了 49 个 x64 和 12 个 x86 原件。每个原件分别对照两种 C 各三档优化的回编程序。共 427 次执行，退出状态和输出都与对应的原件一致。检查 PE 头确认 294 个 x64 回编程序都使用新基址。

### 再次核对地址和记录大小

用 `d3cb22f5d7` 与上表的 `edfc5c20aa` 比较，输入映像、PDB 和导出选项相同。新一轮默认 C 的 SHA-256 前缀是 HighC `75598df47b62` 和 LLVMC `aec19c8f10cb`。这轮仍只做离线统计。

- 两路未导出的入口集合各自不变。LLVMC 含映像范围数值的行从 2,139 减至 2,137，只读数据节数值从 246 次减至 244 次，`return` 行上的映像范围数值从 48 次减至 46 次。直接返回数据节数值的 4 个函数还剩 18 处，其中 17 处只读、1 处可写。前述附加代码段内的 14 处和直接跳转到展开范围外的 1 处仍在。
- 在两次都能按唯一名称配对且能算出完整布局的函数中，HighC 有 8,632 个函数带记录或整帧数组，LLVMC 有 6,594 个。逐函数核对，两版的对象大小都相同。HighC 中 `var_` 字节数组的长度合计从 684,185 降到 684,169。差异来自一个 144 字节记录中的两个字段。两个 `uint8_t[8]` 改成了 `int64_t`，各多一次赋值，各保留一次取址。17 个字段的偏移和大小全部不变，对象仍按 16 字节对齐。
- 另用 462 种合成布局检查 `14e56597e6`。分别按 C17 和 C++20 编译，对照 Windows 和 Linux 的 32 位及 64 位 x86 目标。修复前，3,696 组检查中有 1,302 组记录大小不符。修复后均通过。

### 跟踪调用前后的字节

以下是各次修改时单独复跑的合成样例。Windows 10 x64 虚拟机和 Wine 中均以原件为对照，HighC 和 LLVMC 各按三档优化回编。

- `2f07ff4683` 覆盖了只读数组和字符串的变址返回。`0d0a004063` 将换基址检查扩展到 Win32。`aa5504328c` 还检查了 ECX 指向栈顶时，第二个栈字是否来自 EDX。把独立输入误当成已经转发的值会丢掉局部量的初始化。Win32 和 Win64 各 21 次执行与原件一致。
- `50ba116cac` 和 `6467057ce4` 覆盖了把回调结果写回传入的指针，以及根据结果决定是否读写。跳过访问的一路传空指针。`d69e1ddab4` 另查写过 AL 后仍被外层调用者读取的高位。只读一个字节的调用方也有单独对照。
- `a7d87b59fb` 和 `fe384982d8` 分别检查分支前设置的变参栈字和两条路径长度不同的变参列表。先查每个栈字的到达值。只有完整扫描确认较短一路没有提供尾部栈字时，才能采用与分开调用相同的尾部填充。

### 12 月 31 日复核

将同一份内核映像和 PDB 交给 `d3cb22f5d7` 与 `aa5504328c` 离线导出。后者默认 C 的 SHA-256 前缀为 HighC `998b0444ffee`、LLVMC `7de2ea9ef49c`。两版未导出的入口集合相同，HighC 为 12 个，LLVMC 为 446 个。在能按唯一名称配对的函数中，两路逐函数统计的映像范围数值次数都未变。

| 输出 | 可核算布局的栈对象数 | 缩短的对象数 | 减少的尾部填充（字节） | 新增的显式间隙（字节） |
| --- | ---: | ---: | ---: | ---: |
| HighC | 8,632 | 25 | 200 | 266 |
| LLVMC | 6,594 | 3 | 24 | 40 |

没有对象增大。逐个重算这 28 份记录，每份都只少了 8 字节尾部填充。去掉表示间隙的字节数组后，字段的偏移、宽度和访问次数均未变。`14e56597e6` 限制了字段对齐，不能无损表达的间隙会重新显示为字节数组。只统计显式间隙会漏掉编译器补的字节。

`aa5504328c` 的 LLVMC 有 4 个函数直接返回数据节数值，共 18 处。17 处只读数值分别经过有 2、3、20 条输入的合流点，另 1 处可写。

另用合成程序在 Windows 10 x64 和 Wine 上校对。`aa5504328c` 的 67 个原件与 402 个回编件执行结果一致。后续的 Win32 用例 `OutOfLineFiltersReadOnlyTheirInstallersFrame` 单独检查入口后的过滤器、清理和处理器是否读写同一个参数，3 个原件和 18 个回编件也都一致。该用例使用固定栈帧。`9cc3a0ebaa` 另补了栈重新对齐的 EH3 安装记录识别，下面的复验覆盖这种布局。

### 返回地址和新增的导出函数

用 `ea1b4a3ca3` 再次离线导出相同映像。下表与 `aa5504328c` 比较。计数只覆盖函数体里落在映像范围的整数，不能单凭数值认定它是指针。

| 输出 | 默认 C 的 SHA-256 前缀 | 未导出入口 | 可按唯一名称配对的函数 | 只读数据节数值次数 |
| --- | --- | ---: | ---: | ---: |
| HighC | `d3c1153ab8a3` | 12 → 12 | 25,646 | 3 → 3 |
| LLVMC | `f3cd3f3bd593` | 446 → 437 | 25,282 | 244 → 233 |

LLVMC 新增 9 个定义，原先已导出的入口没有减少。上版有 7 个函数因只读表的基址不明确而被拒绝，另外 2 个无法证明传给 `freeze` 的调用结果有定义。在按唯一名称配对的函数中，12 个函数合计少了 13 处只读数据节数值，其余函数的次数没变。新增的 9 个定义中有 2 处。

能配对并核算布局的 8,632 个 HighC 栈对象和 6,594 个 LLVMC 栈对象，大小和填充均未变。LLVMC 的具名字节数组总共增加 2,864 字节，显式间隙增加 24 字节，全部来自新增的函数。

LLVMC 直接返回数据节数值的函数还剩 2 个，共 15 处，其中 14 处只读、1 处可写。后续要逐条核对合流点的输入。这里仅比较导出结果，没有运行内核映像。

### Win32 对齐栈帧和嵌套异常

在 `ea1b4a3ca3` 的构建上分别重编本轮修改涉及的单元。两组均使用自建程序，先核对原件，再把同一批文件交给 Wine 和 Windows 10 22H2。

| 验证入口 | 输入数 | 每个输入运行的程序 | 每个环境的执行次数 |
| --- | ---: | --- | ---: |
| `SEHSourceRuns` 的 34 项测试 | 56 个 Win64，24 个 Win32 | 原件和 HighC、LLVMC 各三档优化的回编件 | 560 |
| `check_windows_registration_nested_try.py` 的十组用例 | 188 个 Win32 | 原件、重写件和两种 CLI 安装结果，各用两个基址 | 1,504 |

第一组在 `3557382f5d` 的修改下全部一致。Win32 的 `AFilterReturnsOneWordAndItsParentReturnsTwo` 通过 EBP 访问入口参数，通过 ESI 访问对齐后的局部区。内层过滤器改写八字节参数中偏移为 5 的字节，返回零并继续搜索。外层读到的高 32 位和父函数经 EDX 返回的高 32 位必须相同，EAX 的低 32 位保持原值。只有在保存槽、处理器重载和所有访问范围都能对上时，源码视图才消去对齐填充。按字节取用尚未覆盖的寄存器保存槽也会阻止这一步。

第二组用 `63e39684ce` 的修改复验。声明过的 CRT 抛出函数在 SSA 之前已有两个栈参数，检查嵌套捕获时还要核对它们与当前调用记录是否一致。原件和重写件的返回值、捕获顺序以及对象行为均符合预期，调用点分别落在各自的父函数内。752 次对照执行按设计返回 1，其余 752 次返回 0。另对 188 份 C 和 188 份 C++ 输出做了语法检查，表中第二行的执行次数只统计 PE 程序。

### 调用前后指针指向哪个对象

在 `0a66d9c500` 的构建上分别重编函数入口识别和 Win32 异常帧分析单元。下表的两组 `SEHSourceRuns` 使用不同的输入。每个原件与六个回编件一起运行，HighC 和 LLVMC 各用 `-O0`、`-O1`、`-O2`。Windows 10 22H2 虚拟机和 Wine 使用同一批文件。逐个校验了文件摘要、退出码和输出字节。

| 对照组 | Win64 原件 | Win32 原件 | 每个环境的执行次数 |
| --- | ---: | ---: | ---: |
| 回调、过滤器和按路径传入的变参，含 `3bd49e66ab` | 18 | 6 | 168 |
| 对齐帧、共享局部变量和指针替换，含 `266b4cbf93` | 0 | 12 | 84 |

两组的回编结果都与各自的原件一致。Win64 的首选基址从 `0x140000000` 改为 `0x160000000`，Win32 从 `0x400000` 改为 `0x600000`。

- **Win64 第五个参数。** `TheFifthArgumentCanBeANullCallback` 先传空指针，再传叶函数地址。前者返回 17，后者在两个对象分开时返回 3，指向同一对象时返回 7。`TwoCallbacksShareASlotAcrossAFault` 还检查第二次回调在替换指针前后出错时的结果。入口识别需要确认接收方确实通过相应的栈字或它的完整副本发起调用。
- **Win32 过滤器和处理器。** `AHandlerFollowsTheReplacedPointer` 先检查处理器单独改写一个字节，再让过滤器先改另一个字节。指针替换前出错，第一项变为 `e1a53344`，第二项仍为 `55667788`。替换后出错，第一项保留先前写入的 `000000ab`，第二项变为 `a5a57788`。两处访问都要分别检查新旧目标的边界。

这轮试验中，`AWin64FilterSeesTheSlotAtTheFaultingLoad` 的 Win32 版本在三个优化级别都保留了底层注册记录。后续用 `AnAlignedFilterSeesTheSlotAtTheFaultingLoad` 复验通过，结果见下节。

### 1 月 1 日的异常路径复验

在 `266b4cbf93` 上用预构建 LLVM 和本机构建适配重新编译 Release 引擎。按 [PE 源码复验脚本](scripts/replay_windows_pe_sources.py) 的程序清单检查两条 C 路径。每个 EXE 各跑一次原件、HighC 回编件和 LLVMC 回编件。跨模块样例随程序一起更换配套 DLL，DLL 不单独计入执行次数。

| 架构 | EXE | DLL | 链接成功的回编件 | 每个环境的执行次数 |
| --- | ---: | ---: | ---: | ---: |
| Win32 | 72 | 12 | 168 | 216 |
| Win64 | 132 | 24 | 312 | 396 |

Windows 10 22H2 与 Wine 的 612 次执行逐个核对退出码和输出字节，结果一致。默认 Wine 上 12 个 Win32 `xcpt4` 原件先以 145 退出。换用微软 UCRT 后原件通过，两种回编件也与各自的原件一致。`xcpt4` 自行跳过的编号仍是 Win32 的 29、58、61、87、89 和 Win64 的 29。

同一构建的栈保存、直接数据、浮点参数、异常终结处理器、三种调用约定和变参测试共通过 1,371 项。另有两项直接数据测试需要 AArch64 主机。在 QEMU 下补跑了它们生成的 8 个 AArch64 程序，保留独立汇编对照，两项均通过。

随后只重编 Win32 异常帧分析单元和相应测试，加入截至 `4bb55622d5` 的改动。`X86SEHDisplay` 通过 61 项。五个 `SEHSourceRuns` 用例在每个环境各跑了 15 个原件和 90 个改基址的回编件，输出与退出码均相符。此组还检查立即数与两个地址交错传参，以及调用保留原指针或替换指针后，过滤器与处理器能看到的每一个改写字节。

### Win32 回调和过滤器共用指针

在 `e1308333b9` 的 Release 构建基础上，按截至 `ae19ee4484` 的改动重编相关单元。`X86SEHDisplay` 通过 65 项。下表汇总 12 个 `SEHSourceRuns` 用例。每个原件都用 HighC 和 LLVMC 分别导出，启用格式检查，再按三个优化级别编译并更换首选基址。

| 架构 | 原件 | 回编件 | Wine 执行次数 | Windows 10 22H2 执行次数 |
| --- | ---: | ---: | ---: | ---: |
| Win32 | 30 | 180 | 210 | 210 |
| Win64 | 18 | 108 | 126 | 126 |

按一次完整对照计数。两边使用同一批文件，退出码、标准输出和标准错误逐一相符。

- `AnAlignedFilterSeesTheSlotAtTheFaultingLoad` 在 Win32 上检查间接回调和过滤器对同一指针的访问。正常返回时，两个对象分开得到 3，重合得到 15。过滤器把第一项偏移 5 处的字节记到 `Seen`，指针指向第二项时再加 100。替换指针后出错，`Seen` 分别为 124 和 24。第一次写入前出错，`Seen` 为 51。处理器将标记改为 42。
- `TheFifthArgumentCanBeANullCallback` 和 `TwoCallbacksShareASlotAcrossAFault` 现已在两个架构上覆盖 `-O0`、`-O1`、`-O2`。Win32 优化版本会用 EBX 和 EDI 保存初始目标和指针槽的地址。第二次调用可以把指针改回初始目标。验证时同时核对两次调用的结果、最终指向和两个对象的全部字节。

### 共用返回出口和变参栈字

用预构建 LLVM 和本机构建适配，在 `ae19ee4484` 上重建 Release 引擎。先复跑上一节的 48 个程序，再单独重编涉及的 11 个实现单元和相应用例，验证截至 `09134c76f4` 的这组修复。后一次对照覆盖 13 个 `SEHSourceRuns` 用例。每个原件生成 HighC 和 LLVMC 两份源码，分别按 `-O0`、`-O1`、`-O2` 回编。全部 114 份源码通过格式检查。

| 架构 | 原件 | 回编件 | Wine 单轮常规执行次数 | Windows 10 22H2 执行次数 |
| --- | ---: | ---: | ---: | ---: |
| Win32 | 36 | 216 | 252 | 252 |
| Win64 | 21 | 126 | 147 | 147 |

表中按一轮常规对照计数。Wine 跑了两轮，每轮 399 次。第一轮还为 Win64 配置了原生 `vcruntime140.dll`，用同一批 Win64 文件额外执行 147 次。离线 Windows 虚拟机复跑第一轮的全部 399 个程序，逐一核对文件摘要、退出码、标准输出和标准错误。回编件的映像基址均与原件不同。

- `AdjustingTheResultKeepsTheArgumentsOfTheCallback` 检查普通返回、读取空指针进入处理器、回调结果加一产生进位三种情形。Win32 的 `-O2` 处理器直接沿用 EDX:EAX。只在两条路径都能确认来自同一被调函数、返回位置的两个字各有来源时合并。输出为 `86 269 1234567900000000 800000000000010d`。
- `OnlyOnePrintfPathPassesAStackWord` 在 Win32 上还要排除紧挨参数区的局部变量。未优化的调用方先改写偏移 6 处的字节，随后完整读回两个字。短路径的指针为空，不能补读长路径的实参。两条路径的输出和计数均须与原件相符。

## 没做的事和接手顺序

1. **继续按实际运行核对异常路径。** 比较三方时先核对原件本身，区分原件失败、显式跳过和回编差异。重跑跨模块样例时一起更换配套 DLL。不能通过移除诊断、清理边或处理器来让测试变绿。没有类型或调用方证据时不能从偶然存活的寄存器猜出返回类型。对不唯一的代码地址继续明确报错。
2. **复查实际映像的地址和传参。** 优先复查上表中新增的返回值、显式陷阱和变长的栈布局，沿来源追到各自的使用点。
   - **数据地址。** 内核 HighC 里曾有 8 行从数据读 RVA 再加映像基址。现在只在能证明精确基址、零扩展、只读完整表项和唯一数据目标时恢复。可写表、带重定位的字和调度表保留原处理。
   - **代码节内的表。** “映像基址加变址再加常量”落在代码节里的访问（内核的 HighC 导出里有 29 处，多数是可分页代码节末尾的常量表）在交接时按原映像的 RVA 印。代码节里没有符号的地方，HighC 只能印成裸地址，LLVMC 会把整个节抄成一份数据。识别表地址后，LLVMC 拒绝导出 5 个函数。`ExAllocateHeapPool`、`XmEmulateStream` 和一个无名函数经表项间接调用，尚未确定所有代码指针槽的用途。`KiRemoveTimer2` 和 `KiSetProcessorSignature` 的指针表地址不唯一。HighC 仍能导出这 5 个函数。另有 3 个原先被拒绝的函数可以导出。
   - **参数转发。** 继续检查回调后通过指针访存的函数，以及只在部分路径上设置栈字的变参调用。不能把一条路径上设置的实参补到其他路径上。
   - **作为值传出的地址。** 交接时 LLVMC 的内核导出约有 2,200 处使用原映像的数值，例如 `return 0x140002020;` 和 `DbgPrintEx(0, 0, (PCSTR)0x140985F30, …)`。数据读写处可以换到镜像上，但传给外部函数或比较时也要使用搬迁后的地址。`975b8c8da7` 已验证返回、保存、修改并传出同一个可写字符串的内部指针。`53d76e3fd5` 又从两个可写对象中分别通过条件选择、读指针表取得内部地址。修改后比较指针，并由外部 `printf` 分别读取两条路径上的内容。仍需核对其他对象和映像。
3. **复查保守回退。** 不要将仍有完整栈对象一概视为失败。优先看有无回链、取址、重叠、真实间隙、动态长度、处理器、分析员编辑或不能证明的调用。PowerPC 的非叶样本仍保留栈回链和链接区，不能把叶函数的私有回链证明搬过调用点。SPARC V9 的手写窗口切换还缺真机异常陷阱的对照。

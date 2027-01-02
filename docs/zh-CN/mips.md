**语言**：[English](../mips.md) | [简体中文](mips.md) | [繁體中文](../zh-TW/mips.md) | [日本語](../ja/mips.md) | [한국어](../ko/mips.md) | [Français](../fr/mips.md) | [Deutsch](../de/mips.md) | [Español](../es/mips.md) | [Italiano](../it/mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← 文档索引](README.md)

# MIPS 分析

> 本页是[英文指南](../mips.md)的精简译本，保留适用范围、命令和支持边界；各版本的执行证据、运行次数与验证记录以英文指南为准。

实验性的 MIPS 分析路径面向已链接的 ELF 程序，支持两种字节序下的经典 MIPS32/o32 与 MIPS64/n32、n64 指令。各配置涵盖：

- 经典 Release 1、2、3、5 的整数指令，FR=0/FR=1 标量浮点指令，以及 FR=1 paired-single 指令；
- 经典与 microMIPS Release 6 的整数和 FR=1 浮点指令；
- R6 之前的 microMIPS 标量/paired-single 浮点与整数配置；
- MIPS16e32、MIPS16e2，以及 Release 5/o32 和 n64 的 MSA；
- 经典 MIPS IV/V n32/n64：接受已实现的整数与浮点部分，并逐版本检查指令。

所选 ELF 配置决定寄存器宽度、字节序、栈布局和 LLVM 目标三元组。MIPS64 与 AArch64 是不同的指令集。

DWARF 2/3 的位域布局在转换存储单元内的偏移时使用目标字节序。对于未链接的 n32 ELF 对象，LLVM 源码构建和 r8 SDK 从显式的重定位加数中读取调试字符串偏移；使用 r7 时，请先链接该对象。

## 原生 LLVM 输出

`neverd_lift_to_obj` 把已加载的 ELF 配置交给 NeverSight LLVM Mips 后端。`neverd_roundtrip_obj` 返回 ELF 可重定位对象，其函数列表给出已定义的函数符号及其 ELF 大小。请用目标链接器放置各节并解析重定位。

| 输入 ABI | 寄存器与指针 | 原生输出 |
| --- | --- | --- |
| o32 | 32 位指针和四个参数字，包括使用 64 位 GPR 的 MIPS III | ELF32，两种字节序 |
| n32 | 64 位 GPR 配 32 位指针 | ELF32，带 `EF_MIPS_ABI2`，两种字节序 |
| n64 | 64 位 GPR 与指针 | ELF64，两种字节序 |

对于标量经典 MIPS32 和 MIPS64，ELF 头标识 Release 1。无论经典还是 microMIPS，Release 3 和 5 都与 Release 2 共用头部标志，其 ISA 修订号取自 `.MIPS.abiflags`。标量 microMIPS 记录带有 microMIPS ASE 位；没有这条记录时，加载器只接受 Release 2 子集。MIPS32 Release 1/o32 还接受带传统 NaN 的 MIPS16e，且 ELF 头与任何 ABI 记录在 MIPS16 能力上必须一致。Release 1 在反汇编和提升中使用自己的指令编码：后来分配给 EHB 的编码在这里按 SSNOP 处理，而 ROTR 需要 Release 2 或单独标识的 SmartMIPS 扩展。

后端根据输入选择历史 ISA 或 Release、浮点 ABI 以及位置无关寻址。函数属性可以选择经典、MIPS16 或 microMIPS 编码；如果某个函数的覆盖改变了输入的 ISA 或调用约定，则产生诊断。压缩函数符号携带各自的指令模式，原生链接器据此构造可调用的指针。在经典与 microMIPS 函数之间切换时，Release 6 调用使用带标记的地址；被调用方的模式若要到链接时才确定，则由 LLD 提供模式切换 thunk。

NeverSight LLVM 分支以带编号的 SDK 修订版发布，所选修订版决定原生输出的能力范围：

| SDK | 新增的原生输出能力 |
| --- | --- |
| r7 | 仅限 ABI 已验证的经典配置 |
| r8 | MIPS III/o32、MIPS V、MIPS16 和 microMIPS o32，以及固定地址输出 |
| r9 | 两种字节序下 Release 2、3、5 的标量 microMIPS64 函数体；n32 保持 ELF32 指针，n64 保持 ELF64 指针 |
| r10 | 这些 ABI 与字节序下的标量 microMIPS64 Release 6 对象和固定地址输出 |
| r11–r13 | microMIPS R6 `ALIGN` 的寄存器顺序、编码为 `0x47e3` 的 `jrc16 $ra`，以及用于局部无条件分支的 `bc`（旧版 SDK 在 microMIPS R6 代码生成时会报告诊断）；经典 MIPS 与 MIPS16 之间的直接调用，函数指针上保留 ISA 标记；MIPS16 的 PIC 调用、硬浮点适配器、small-data 与静态 TLS 访问 |
| r14–r19 | 由 LLD 解析 `R_MIPS16_PC16_S1` 的扩展 MIPS16 分支；MIPS16 常量池加载；`-save-temps=obj` 写出的 MIPS16 文本；MIPS16 与 microMIPS R6 保存下来的位置无关 C 汇编；microMIPS R6 上被拒绝的延迟零比较别名与分支宏 |
| r20–r23 | MIPS16 与 microMIPS 的异常调用点范围和 landing pad；保留 ISA 位的 DWARF 返回地址查找；microMIPS 的窄加载和 64 位浮点寄存器字传输；ELF 读取器从 MIPS ABI 标志获取浮点寄存器宽度 |
| r24 | 锁定 x86 部分加载代码生成修复与 Windows 子进程超时修复；MIPS 目标源码与 r23 相同 |
| r25 | n32 bitcode 在 Linux 和裸机上按 ELF32 链接；GP64 o32 双字返回；跨归档成员（原生、Full LTO 和 ThinLTO）合并 ISA 与浮点 ABI 标志；o32 链接器为经典与 MIPS16 函数之间的调用提供浮点适配器 |
| r26 | 汇编器和 LLD 可为两种字节序的 MIPS16 o32 共享库生成并解析全局动态与局部动态 TLS 重定位。 |

该分支还通过 `addPassesToEmitBinaryRewrite` 输出固定地址的代码和数据：函数范围以其物理字节地址报告，指向压缩函数的指针带有标记。原生检查涵盖 4 GiB 以上的 n64 地址。直接调用会检查对齐，以及由 PC+4 选定的跳转区域（包括模式切换）。固定地址输出会报告需要 veneer 的跳转，以及需要由链接器持有 GOT、GP 或 TLS 状态的引用。对于由现成可重定位对象构建的可执行文件，`neverd patch --relink` 使用 LLD 重新解析整个程序，参见[重新链接](#relinking-a-mips-elf-executable)。

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### 重新链接 MIPS ELF 可执行文件或共享库

`neverd patch --relink` 需要：一个已链接的可执行文件或共享库、按链接顺序排列的原始 MIPS 对象与库、一个重新构建的对象，以及原始的 LLD 脚本。它先逐字节复现输入 ELF，再把重新构建的对象换到同一位置，链接完整的程序。原始对象与重新构建的对象都必须定义指定的全局函数，且 ELF 符号大小非零，因此请在已链接的 ELF 中保留符号表。输出继承所打开输入 ELF 的权限。

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **清单。** 路径相对于清单文件。请提供自包含的链接脚本。如果原始链接使用了 LLD 的 `--emit-relocs`，请设置 `"emitRelocs": true`，让两次链接都保留静态重定位记录。如果使用了 `--gc-sections`，请设置 `"gcSections": true`；两次链接随后都会丢弃未被引用的输入节，并在相应布局中遵循 `KEEP()`。两个选项默认均为 `false`，可以同时使用。针对具体文件的选择器，请使用与对象参数相同的相对路径书写，例如 `"../objects/unit.o"(.text.calc)`；`*(.text.calc)` 这样的选择器会匹配任意对象中的该节。
- **`section` 模式。** `sectionLayout` 必须把函数放进指定的可执行输出节，且范围与其原始范围不相交。函数可以变大，调用方由 LLD 解析。
- **`inplace` 模式。** 复用原始布局，`sectionLayout` 和 `section` 为可选项。函数必须在相同的虚拟地址和文件偏移处放进其原始范围。程序入口、各加载段，以及该范围之外所有已加载的字节，都必须与原始文件一致。
- **发布。** 两种模式都会检查目标 ABI，并以原子方式发布可执行文件。每个 ELF 的入口地址必须指向带 `PF_X` 的 `PT_LOAD` 段中有文件支撑的字节，第 0 位用于选择入口的 ISA 模式。
- **原始链接。** 用相同的 LLD 驱动、对象顺序和布局链接原始程序，例如 `ld.lld -static -T base.ld -o app start.o calc.o`。静态位置无关可执行文件（PIE）使用 `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`；NeverD 会识别带 `DF_1_PIE`、没有解释器、也没有共享库依赖的 `ET_DYN` 可执行文件，其清单与固定地址可执行文件相同。在 PIE 中，`inplace` 保持函数相对于镜像基址的地址不变。
- **动态程序与共享库。** 对动态链接的可执行文件，请把原始 MIPS 共享库按其链接位置列入 `objects`；解释器路径、固定地址或 PIE 模式、运行时搜索路径，以及立即绑定或 origin 标志，都取自原始 ELF。对共享库，请设置 `"shared": true`，并提供其原始链接布局、有序的链接输入和重新构建的函数对象。LLD 使用 `-shared` 和记录下来的 SONAME 复现该库，NeverD 会比较公开的动态符号及其版本、绑定和数据大小，以及版本定义及其父版本。
- **归档与 LTO。** 把每个普通静态库按原始位置列入 `objects`，例如 `["crt.o", "app.o", "calc.o", "libc.a"]`。两次 LLD 调用使用同一个归档，并按需选取其成员。Thin 归档引用外部成员，因此请在原始链接中提供常规归档。常规归档可以同时包含原生 MIPS 对象、Clang Full LTO bitcode 和 ThinLTO bitcode。如果选定函数本身使用 Full LTO 或 ThinLTO，请在原始构建时运行该分支的 `ld.lld -r -o calc.o calc.bc`，保留这个可重定位 ELF 对象，并以同样方式生成替换对象。链接器会检查每个被选中归档成员的浮点调用约定；如果硬浮点调用方与软浮点被调用方对 `double` 的传递方式不一致，两种模式都会保留先前的输出并报告 ABI 冲突。
- **升级 LLD。** 在 `--linker-path=/path/to/new/ld.lld` 之外再传入 `--original-linker-path=/path/to/old/ld.lld`。第一个驱动必须复现整个原始文件，包括记录在 `.comment` 中的链接器版本；第二个驱动必须产生全新的 ELF。如果它成功退出却没有写出文件，两种模式都会报错，并保留先前的输出。默认情况下两次链接都使用 `--linker-path`，其默认值为 `ld.lld`。相对的链接器路径以及 `PATH` 中的相对条目，都从你调用 NeverD 的目录解析。
- **Linux 页大小。** 设置 `"linuxPageSize": 65536` 可要求 64 KiB 页布局；该可选字段接受 4096、8192、16384、32768 和 65536。两种模式在发布前都会检查原始和重新构建的 ELF：整个程序头表必须放进一个目标页，有文件支撑的映射必须具有同余的文件偏移与虚拟偏移，已占用的加载页必须升序且互不相交（零填充的尾部也计入）。布局冲突时会报告目标页大小和段地址。可用 `getconf PAGESIZE` 或 `getauxval(AT_PAGESZ)` 读取部署内核的页大小。
- **`.comment` 空间。** 较短的 LLD 生成器字符串会缩小 `.comment` 并移动节表；如果第一个加载段包含 ELF 头，即使只有函数代码发生变化，`e_shoff` 也会随之改变。对 `inplace` 更新，原始链接映射给出了应为 `.comment` 预留的位置和大小。下面这个 o32 布局在 `.mdebug.abi32` 之后预留原来的 267 字节节：

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

原始链接器仍须使用此布局复现整个输入 ELF。新链接器保留它自己的生成器字符串，更长的字符串仍可能移动节表，使 `inplace` 检查失败。

验证矩阵让每一行都在两种字节序下，以原始程序和两种模式运行。其入口点用例把 `_start` 作为被选中重新链接函数的全局别名：对三种 ABI，加载器都会在经典和 microMIPS 模式下从该函数启动，对 o32 还有 MIPS16 模式。基于 Release 的 o32 行同时在 MIPS32 和 MIPS64 ISA 配置上运行；该分支用 `EF_MIPS_32BITMODE`、ELF32 和 o32 ABI 标记 MIPS64/o32 可执行文件，`neverd identify` 会报告 ELF 配置。

| 指令集 | ABI | 入口点 |
| --- | --- | --- |
| MIPS I、II | o32 | 经典 |
| MIPS III、IV、V | o32、n32、n64 | 经典 |
| MIPS32/64 R1、R2、R3、R5、R6 | o32、n32、n64 | 经典 |
| microMIPS R2、R3、R5、R6 | o32、n32、n64 | 经典和带标记的 microMIPS |
| MIPS16 R2 | o32 | 经典和带标记的 MIPS16 |

这些行验证的是静态重新链接。MIPS64/o32 的指令提升目前只支持经典的历史 MIPS III。

要从 NeverD 锁定的分支检出构建这些工具，请运行

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

使用 `build-mips-tools/bin/ld.lld` 作为链接器，并传入 `--clang build-mips-tools/bin/clang`，以包含 C 调用约定用例。运行 `python3 scripts/check_mips_elf_relink.py qualify --help` 查看所有工具路径，然后在装有 QEMU user-mode 和 pyelftools 的 Linux 上运行 `python3 scripts/check_mips_elf_relink.py execute --root products`。

## 实现边界

- ELF 识别与加载共用类别、ISA、ABI 和编码检查。无节区的动态表、MIPS 全局 GOT 后缀和标准 PLT veneer 均保留符号标识，数据指针和 DWARF 帧记录使用目标字节序。运行时重定位表从 `PT_DYNAMIC` 读取，存在节表时同样如此。未实现的重定位（包括 REL32/32/64 运行时修正）以及导入的数据/TLS GOT 绑定会明确失败。
- 对固定地址的非 PIC 可执行文件，`.reginfo` 或 `.MIPS.options` 中的全局寄存器信息记录提供普通函数入口处的 `$gp`；n32 会把 ELF32 的值符号扩展到 64 位 GPR。在已链接的 o32、n32 和 n64 PIC 与 CPIC 代码中，普通入口可以根据传入的 `$t9` 和链接器位移建立 GP，且每条传入路径（包括循环回边）都必须建立相同的值。
- 在 n32 上，通过符号扩展后的 ELF32 符号进行加载或存储时，若程序被重新链接，则使用该符号的 32 位地址；该寄存器的其他用法保留全部 64 位。
- 经典反汇编每次消耗四个字节。延迟转移及其延迟槽构成八字节的语义执行单元：分支在延迟槽之前读取条件和间接目标，在延迟槽之前写入链接值，并在延迟槽之后转移。Branch-likely 指令在条件为假的路径上取消延迟槽，直接进入延迟槽的入口则把该指令独立解码。
- 整数算术、移位/旋转、比较、条件移动、HI/LO 乘法以及对齐的整数加载/存储，都有显式的 lifter 规则。MIPS64 的字结果在 ISA 要求时做符号扩展。写入 `$zero` 会丢弃结果，但不会丢弃所需的内存效应。
- `LWL`/`LWR` 和 MIPS64 的 `LDL`/`LDR` 保留每条指令的精确字节跨度，绝不会把一对指令合并成更宽的推测读取。`SWL`/`SWR` 在经典、microMIPS 和 MIPS16e2 编码中共用部分存储契约，R6 之前的经典 MIPS64 和 microMIPS64 也会提升 `SDL`/`SDR`。
- o32 使用 `$a0`–`$a3`、16 字节的调用方参数区，以及用于 64 位整数的对齐寄存器对。n32 和 n64 使用 4–11 号寄存器和八字节参数槽。n32 选择带 ABI2 的 ELF32 和 64 位 ISA：其指针和 C `long` 占四个字节，而通用寄存器和保存的链接值占八个字节。我们不声称提供完整的带类型 ABI 重建。
- 字 `DIV`/`DIVU` 同时定义 HI/LO。除数为零时，两个 LowIR 结果都为未知，不会臆造算术异常，也不采用某款 CPU 的特定值。生成的源码有明确更窄的域：**每个保留下来并被执行的除法都要求除数非零**。它的运行时域检查不是 MIPS 异常。
- 历史 MIPS I–III 配置、已验证范围之外的浮点形式、陷阱算术，以及下文范围之外的 MSA/DSP 形式，覆盖仍不完整。不受支持的指令、缺失的延迟槽，以及延迟槽中的转移都会产生错误，而不是替换成 NOP。通用的聚合类型源码 ABI 分类、任意 PIC/gp 恢复、原始输入的目标选择和原生代码改写均不在支持范围内。Unicorn 是测试参考，不是 NeverD 的 MIPS 客户机执行后端。

## 经典 MIPS32 DSP 状态与打包算术

DSP 切片接受两种字节序下的经典 MIPS32r2/o32 ELF，前提是 `.MIPS.abiflags` 声明了 DSP ASE；当 ABI 标志包含 0x2 位（单独出现或与 DSP 位同时出现）时，也接受 DSPR2。它涵盖 `RDDSP`、`WRDSP`、打包的 `ADDU.QB`、`ADDQ.PH` 和 `SUBQ.PH` 算术及其饱和形式、打包移位、精度转换、复制、索引加载、累加器操作、`CMP.PH` 和 `BPOSGE32`，以及 46 条 revision-two 指令。对 DSPControl 的状态影响（如粘滞溢出位和条件位）在目的寄存器为 `$zero` 时依然保留。复用解码器时会采用当前镜像的特性证据：Capstone 即使识别出某个编码，在缺少该证据时也不构成提升它的授权。DSP64、压缩 DSP/MSA 以及 Release 6 的 DSP 紧凑分支 `BPOSGE32C` 有各自独立的 ISA 与 ABI 要求。

## microMIPS 指令与源码边界

加载器接受已链接的 r2 和 r6 microMIPS ELF（o32、n32、n64，两种字节序），并对照任何可用的 `.MIPS.abiflags` 证据检查 ELF 头。`st_other` 给出每个已定义函数的编码，偶数 `st_value` 也可以指向 microMIPS 函数。入口标记、符号范围和传入控制流的模式必须一致。混合镜像在发现、CFG 构建和 SDK 指令流请求中保留局部模式证据；未知的目标绝不会被悄悄当作经典代码。标量解码器把显式的 microMIPS 编码映射到现有的整数语义形式，R6 之前的 microMIPS 浮点编码则与经典 COP1 共用同一套语义实现。物理指令占两个或四个字节，链接值保留调用方的模式标记。两条源码路径都保留选择或排除 microMIPS 与 MIPS16 编码的显式函数属性，源码返回必须证明捕获到的传入 RA 及其模式位。源码测试针对有界的整数与浮点叶函数、内存效应、o32 栈参数以及分支/延迟槽捕获。完整的 microMIPS ISA 覆盖仍是另外的工作。

## MIPS16e32 整数与控制子集

已链接的 MIPS32 R1 和 R2 o32 ELF 可以在头部以及（如果存在）`.MIPS.abiflags` 中声明 MIPS16。函数符号使用 `STO_MIPS_MIPS16`，与之重叠的 microMIPS 位不会改变 ISA 系列。标志、符号、入口标记或模式范围相互冲突时都会报错，且 MIPS16 与 microMIPS 不能在同一个被接受的镜像中并存。标量集合包括 `LI`、`ADDIU`、`ADJSP`、`CMPI`、逻辑与比较形式、移位、`MULT`/`MULTU`、`MFHI`/`MFLO`、`MOVE`、普通和 SP 相对的内存访问，以及 `SAVE`/`RESTORE`。`EXTEND` 及其后缀构成一条四字节指令。`B`、`BEQZ`/`BNEZ`、`BTEQZ`/`BTNEZ`、`JRC` 和 `JALRC` 没有延迟槽，而 `JR`/`JALR` 需要一个两字节、非扩展、非控制转移的延迟槽。HighC 和 LLVMC 保留 `mips16,nomicromips` 属性。

MIPS16e2 r2/o32 要求显式的 ABI 标志记录中同时包含 MIPS16（0x400）和 MIPS16e2（0x4000）。其接受的四字节 `EXTEND` 形式包括基于 GP 的 `ADDIU`、`ANDI`/`ORI`/`XORI`/`LUI`、GP 相对的加载与存储、`LWL`/`LWR`/`SWL`/`SWR`、`EXT`/`INS` 以及条件移动。锁定的 Unicorn 早于 e2，因此它**不是**原版 e2 的参照：编码是对照字面的 GNU 字节和独立的 LowIR 预期来检查的，硬件或独立的原版 e2 执行目前仍不可用。系统切片（`LL`/`SC`、`RDHWR`、`DI`/`EI`、`MFC0`/`MTC0`、`PAUSE`、`CACHE`/`PREF`）是在 LowIR 层针对显式的机器模型验证的，通过 `NdOpEmulator::setMIPSReservationModel`、`MIPSSystemContext`、`MIPSCP0Platform` 和 `MIPSCachePlatform` 绑定。HighC、LLVM 和 LLVMC 明确拒绝对这一有状态切片做原生降级。

## 经典 MIPS32 MSA 向量与控制寄存器

o32 MSA 配置要求两种字节序的经典或 microMIPS32 Release 5 ELF，且 `.MIPS.abiflags` 显式声明 MSA、128 位 CPR1 寄存器和 FP64 ABI 标记 6。其他修订版以及 DSP/MSA 组合都会被拒绝。整数配置涵盖 `MIPSMSA.def` 描述的向量算术、比较、移位、位操作、置换以及 `LD`/`ST` 形式，另加 `MIPSMSAFloat.def` 中的浮点形式。LowIR 接受全部 32 个 W 寄存器，但源码验证的范围更窄：每个向量输入都必须在每条传入的叶函数路径上已初始化，没有镜像时，所有对 `W20`..`W31` 的写入都会被拒绝。n64 配置保留 `F24` 至 `F31`。通用的向量 ABI 和保存寄存器的恢复仍是后续工作。

## 经典 Release 6 指令

已链接的 MIPS32r6/o32 与 MIPS64r6/n64 ELF 会选用针对该修订版的整数解码器。它涵盖三寄存器乘法、乘法取高位、除法与取模、条件选择、前导计数操作、位/字节对齐、带缩放的算术和高位立即数算术、PC 相对的地址生成与加载，以及紧凑的条件、无条件和间接转移。除数为零会产生明确的不可预测结果。紧凑链接保存 PC+4，使用物理立即数缩放，且不占用延迟槽。条件紧凑分支的禁用槽中若有控制转移，则在落空时触发错误，因此提升条件紧凑分支需要后一条指令的字节。Release 6 还会提升 `LL`/`SC`、`LLD`/`SCD`、`LLWP`/`SCWP` 和 `LLDP`/`SCDP`。已被移除的 HI/LO 和 branch-likely 编码无法借由此配置使用 Release 2 的 lifter。源码生成目前不处理实时的保留状态和板级状态效应，通用特权执行和可选的 Release 6 ASE 需要额外覆盖。

## 普通内存的源码验证

LowIR 保留普通加载/存储检查及其故障顺序，包括无用的加载结果和延迟槽中的加载。只有当每次原始访问都有效、位于可访问的存储内，并满足目标要求的对齐时，普通 RAM 访问的 HighC/LLVM/LLVMC 等价性才算通过验证。这不涵盖 MMIO，也不涵盖体系结构层面的内存故障投递。普通的 C 解引用以及现有的 MedIR/编译器死代码消除可能删掉未使用的加载：对未映射地址执行 `LBU v0,0(a0); LI v0,1; JRC ra` 时，原始程序和 LowIR 会触发故障，而生成的 C 可能返回 1。经典 MIPS 同样受此限制。这是尚未解决的源码效应契约局限，而不是通过的故障等价用例；显式的 merge-load intrinsic 有各自单独测试的效应契约。

## 测试

`unittests/lift/mips` 中的 fixture 不含厂商固件。ELF 测试独立于加载器构造字节，整数语义有数学预期值和锁定的 Unicorn 差分参考，控制测试涵盖延迟槽之前的操作数捕获、可见的链接值、取消（annulment）以及独立进入的延迟槽。

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

另有 `unittests/lift/mips/roundtrip.py` 运行器，会针对原始目标编译生成的 HighC 和 LLVMC，并将返回值与内存效应同锁定的 Unicorn 中的汇编原件做比较。要在两种字节序和两个 C 后端下运行 microMIPS 汇编叶函数，请使用 `roundtrip.py --encoding micro`。环境准备参见[测试指南](testing.md)。已注册的测试并不意味着它在每台主机上都已通过。

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS` 比较 microMIPS 的物理 Capstone 与解码器性能；`mips16` 和 `mips16el` 配置对 MIPS16 做同样的比较。

## TP-Link 固件工作流

请先查看实际解出的 ELF 配置，而不要假定设备是 MIPS64。为这项工作选定的官方 Archer C7 V5 US 固件包含 387 个 ELF 子文件，全部为 ELF32 大端 MIPS。其中 385 个声明为 MIPS32r2/o32；另有两个历史 MIPS I 对象不在初始配置范围内。

固件解包先于 NeverD 的指令分析。该镜像直接暴露了 XZ 压缩的 SquashFS 文件系统，因此无需 tpbreak。对受支持的加密格式，[tpbreak](https://afflicted.sh/blog/posts/tpbreak.html) 可以帮助获取内容；它不提供 MIPS 指令语义，也不能证明修改后的固件可以被签名。

参见 [Archer C7 分析记录](../firmware/archer-c7-v5.md)，其中有官方来源、哈希、解包边界和选定的分析目标。固件容器/映射由 [#1727](https://github.com/NeverSight/NeverD/issues/1727) 单独跟踪；ISA 工作归属于 [#97](https://github.com/NeverSight/NeverD/issues/97)。

## 历史 ISA 与标量 FPU

### 历史 MIPS I–III 调度

已链接的经典 MIPS I/II o32 以及 MIPS III o32/n32/n64 ELF 配置在两种字节序下均被接受。共享的物理字目录会拒绝后续 ISA 引入的指令、仅限特定 Release 的别名以及相互冲突的 ABI 证据。MIPS I/II 的浮点配置要求成对的 32 位 FPR，MIPS III o32 的 ELF32 使用 64 位 GPR，指针和参数字为四字节。每条被接受的指令在 LowIR 和 MedIR 中都带有有序的 begin/retire 操作：分支及其已执行的延迟槽分别退役，branch-likely 被取消的延迟槽不会推进调度计时。执行要求调用方绑定一个 `MIPSSystemContext::Historical` 快照，它可以跨基本块、调用和不同的模拟器实例延续。调度会检查 MIPS I 的加载延迟、I–III 的协处理器移动与条件依赖、FR=0 寄存器对，以及两条指令的 HI/LO 读后写限制。未绑定时执行会拒绝这些有序操作。

### 历史 MIPS IV 与 V

已链接的经典 n32/n64 ELF 文件可以在两种字节序下选择 MIPS IV 或 MIPS V。`e_flags` 与 `.MIPS.abiflags` 必须在历史体系结构级别上一致，该级别独立于 MIPS32/MIPS64 的 Release 编号。历史配置会拒绝现代 ASE 声明、压缩模式和 NaN2008 证据。IV 接受已实现的整数和标量 COP1/COP1X 切片；V 另外接受 paired-single 以及 `LUXC1`/`SUXC1`。`ROTR`、`EXT` 和 `MFHC1` 等仅限 Release 的形式不能借由 Capstone 别名进入。浮点执行沿用现有的 R6 之前的计算契约，包括传统 NaN、舍入、粘滞标志和已启用的异常。物理 MIPS IV/V 硬件未经验证，两个 o32 配置的指令解码和提升需要单独验证。

### 经典 Release 2 标量 FPU

标量 FP 部分接受带显式寄存器模式证据的经典 R6 之前的 COP1/COP1X：o32 FP64（GNU FP ABI 6）或 n32/n64 硬 double（ABI 1）确立 FR=1，带 32 位 CPR1 证据的 o32 硬 double（ABI 1）确立 FR=0。相互冲突的 CPR1 宽度、`EF_MIPS_FP64` 搭配 FR=0，以及 Release 6 下的 FR=0 都会被拒绝。FPXX 与仅含整数的镜像不会确立 FPR 模式。FR=0 的 LowIR 保留 32 个独立的物理 FPR 字，并由偶数寄存器的低字与其奇数搭档的高字拼成一个 double。double 操作和内存访问会拒绝奇数寄存器操作数。

### Release 6 标量 FPU

经典与 microMIPS 的标量浮点在两种 GPR 宽度和两种字节序下共用同一套 COP1 语义实现。98 种算术、转换和比较形式包括融合的 `MADDF`/`MSUBF`，以及每种浮点宽度下全部 22 个已实现的掩码谓词。由调用方绑定的 Release 6 标量 FPU 执行器提供与具体实现相关的结果；可选的 Unicorn 适配器选择 `MIPS32R6_GENERIC` 或 `I6400`。HighC 和 LLVMC 通过 volatile 汇编保留原生 COP1 操作，包括环境 FCSR 和已启用的异常；它们的源码验证要求每条传入路径上的 FPR 字节都已初始化，且 ELF 配置明确为 FR=1。标量 float/double 参数和结果遵循 o32 FP64 或 n32/n64 硬浮点。未指定、软浮点或 FPXX 的配置不授权浮点参数、结果或 FPR 访问。

对 n32/n64 的未类型直接调用，若函数体只把物理参数转给同一个已知目标，会沿该目标及其后所有路径跟踪该参数；发布新的未读位之前，先与独立的入口证据求交。单函数选择还会纳入一批有上限的、被省略的原生函数体，但不把它们加入选择列表。无框架经典 ELF 过程中的条件回调，可以在调用点有带寄存器参数的固定签名时，用带延迟槽的 `jr $t9` 转发完整整数返回字。跳转在延迟槽之前捕获 `$t9`，被调函数看到延迟槽之后的参数。调用方需要独立的函数入口，并且每条路径上的 SP 和 RA 都保持不变。缺少签名、丢失目标快照或收窄的返回载体都会被拒绝。n32 的整数返回字仍占八字节。

MIPS64 上，字操作数的高位必须与其符号一致。先前对同一值的检查、从字显式符号扩展，或带有这些位的标量常量，都可以证明该条件。调用和不透明固有操作会结束局部证明。未版本化的寄存器每次读取都可能得到新的未知值，不能携带证明。HighIR 与 LLVM 源码共用这份字证明，机器提升仍为每次检查发出指令。对已证明为字的操作数，按位与、或、异或和非把同样的运算应用到第 31 位及其上各位；结果有自己的地址对齐。全宽加法可能从符号位进位，因此其结果需要独立检查。n32 尾声可以用 `ADDIU` 恢复 SP：字检查观察 SP 的位，不会把 `0(sp)` 处的私有寄存器保存当作已观察。对保存字节的实际读取，即使更窄，仍算作观察。

在 o32、n32 和 n64 上，保留的 R_MIPS_32 或 R_MIPS_64 重定位可以标识持有回调对象地址的只读字。该字必须精确命名已定义对象，并且只有一次重定位。标识局部函数的初始化随后为经该对象或其字段的调用提供参数证据。调用仍使用运行时加载的指针。n32 上，地址计算把字段位移加到符号扩展后的字上。没有绑定或原型时，经可变指针的间接调用可能在 High 或 LLVM 源码中丢失转发的进入整数参数。保留 DWARF 调用方和函数指针类型，可在已测 n32 Release 2、3、5 和 6 程序中保留该参数。

主动态 GOT 中可写的局部字，起初可以指向已重定位的回调变量或回调表。非零常量位移需要一个覆盖整个字段的 ELF 对象。调用至少传递初始局部例程的整数参数；为替换例程准备的额外参数会保留。两次加载都留在程序中。当所有访问都落在分别标识的对象内时，完整 C 单元可以在动态解析器旁定义局部 GOT 字。相邻回调字组成的表，在每个字重定位到已知定义、或是没有重定位、导入和运行时所有者的零字时，仍保留共享存储。之后的存储可以把回调写入起初为空的字段。

在固定地址 ELF 中，加载或存储使用的地址可以是常量加有界下标，或两个常量之间的选择。每一次可能的访问都必须落在其数据节内，且不越过已知对象边界。只有内存操作数使用重定位后的存储。单独的整数用途保留原值。宽寄存器中的 n32 地址必须带有 ELF32 地址的符号扩展。

静态或动态链接映像中的局部 GOT 单元也可以保存映射映像之外的、按 64 KiB 页取整的地址。两个保留字之后，动态 GOT 的局部范围结束于 `DT_MIPS_LOCAL_GOTNO`。若有符号 16 位位移窗口只与 GOT 自身的可写装载段重叠，前导数据节可以为该页提供存储。源码转换检查块内每次访问的完整宽度，包括掩码数组下标。两种 C 视图都相对该节初始化可写 GOT 字，并保持后续加载存活。对该节内对象的直接引用共享其字节。部分加载、竞争映射或对该页的未证明用途仍会阻止转换。作用域 GP 记录不能提供整镜像 GP 证明。

在 32 位 o32、n32 和 n64 上，叶函数可以把参数溢出到自己的帧中，再重载到 `v0`。所有内存访问必须留在活动帧内，每次返回都必须恢复栈指针。从溢出槽读出的每个字节都需要在每条路径上有到达存储。更窄的重载可以从自然对齐的整数溢出中选取字节；完整的包含存储必须在所有路径上到达该加载，且没有部分覆盖。字节偏移遵循目标字节序。同样的来源检查适用于存储值和分支条件。仅有私有槽并不能确立其内容。

证明失败时，`LowToMedConverter::tryConvert` 返回诊断。流水线可以在收集直接被调函数事实后重试，而不发布部分函数体。直接 `convert` 调用在同一失败上仍抛出 `LowToMedConversionError`。只预留空间而不访问的叶函数必须满足同样的栈界限；计算栈偏移不算内存读取，也不确立返回值来源。

条件分支或直线落入另一过程可以结束于合成的调用和返回。这对在目标处没有指令字节。对无框架经典 ELF 代码，两个过程都需要独立的入口符号。证明检查分支操作数和两个后继、目标前的直线前缀，以及精确的调用和返回操作。从调用方入口出发的路径也可以在普通指令之后落入。仅有合成对不能确立该转移。

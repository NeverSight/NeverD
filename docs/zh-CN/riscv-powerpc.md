**语言**：[English](../riscv-powerpc.md) | [简体中文](riscv-powerpc.md) | [繁體中文](../zh-TW/riscv-powerpc.md) | [日本語](../ja/riscv-powerpc.md) | [한국어](../ko/riscv-powerpc.md) | [Français](../fr/riscv-powerpc.md) | [Deutsch](../de/riscv-powerpc.md) | [Español](../es/riscv-powerpc.md) | [Italiano](../it/riscv-powerpc.md) | [Русский](../ru/riscv-powerpc.md) | [العربية](../ar/riscv-powerpc.md)

[← 文档索引](README.md)

# RISC-V 与 PowerPC ELF 分析

> 本页是[英文指南](../riscv-powerpc.md)的精简译本，保留所支持的配置、ABI 规则、覆盖范围和验证命令；逐条指令的语义细节以英文指南为准。

## 实验性 ELF 配置

| ELF 机器 | 类别与字节序 | 整数参数与返回值所用的 ABI | 编码 |
| --- | --- | --- | --- |
| RISC-V | ELF32，小端 | ILP32，a0–a7，字结果在 a0，双字结果在 a0/a1 | RV32I、M、A、整数 C、Zcb、Zba、Zbb、Zbs、Zbkb、Zicond、Zicntr 基础计数器与 Zihpm 硬件性能计数器读取、机器计数器和信息读取以及 misa 访问 |
| RISC-V | ELF64，小端 | LP64，a0–a7，结果在 a0 | RV64I、M、A、整数 C、Zcb、Zba、Zbb、Zbs、Zbkb、Zicond、Zicntr 基础计数器与 Zihpm 硬件性能计数器读取、机器计数器和信息读取以及 misa 访问 |
| RISC-V | ELF32 或 ELF64，小端 | ILP32D 或 LP64D，八个浮点参数寄存器和两个浮点结果寄存器 | 整数配置加标量 F/D 算术、转换、比较、符号注入、寄存器与内存传输、压缩浮点内存形式，以及浮点控制/状态寄存器 |
| PowerPC | ELF32，大端或小端 | 经典 System V，r3–r10，字结果在 r3，双字结果在 r3/r4 | 定长标量子集，以及 VMX 的模算术、字进位输出、按位逻辑、有符号与无符号的通道最小/最大值、舍入平均，以及无符号字节、半字和字的饱和加减法 |
| PowerPC64 | ELF64，大端或小端 | ELFv1 或显式的 ELFv2，r3–r10，结果在 r3 | 经典标量、POWER10 前缀定点形式，以及 VMX 的模算术、字进位输出、按位逻辑、有符号与无符号的通道最小/最大值、舍入平均，以及无符号字节、半字和字的饱和加减法 |

### RISC-V

- **类别、ABI 与扩展证据。** ELF 类别决定 XLEN，浮点 ABI 标志决定使用整数还是双精度浮点调用约定。带有显式 ISA 属性的双精度浮点镜像必须声明 D。加载器读取经规范化的 `Tag_RISCV_arch` 属性，以确定 M、A 及其整数子扩展：Zmmul 允许乘法，Zaamo 允许原子读-改-写操作，Zalrsc 允许 load-reserved/store-conditional。LLVM 函数保留有证据支持的特性，包括仅含 Zca 的镜像上的 Zca。显式的栈对齐必须符合 16 字节的 ILP32/LP64 约定（含其 D 变体）。RVC ELF 标志或 C/Zca 属性任一存在，即允许半字指令边界；没有扩展证据时，解码器使用基础整数配置。在半字地址上，32 位指令可以紧跟 16 位指令，lifter 使用物理指令长度计算链接地址。
- **浮点。** 双精度浮点 ABI 用 `fa0`–`fa7` 传递具名浮点值，整数参数则独立占用 `a0`–`a7`。符合条件的单成员或双成员记录可以同时使用两个寄存器堆，未命名的可变参数遵循整数调用约定。单精度寄存器值在 64 位浮点寄存器堆中以 NaN-boxing 方式存放；加载、存储和原始寄存器移动保留载荷位，符号注入会检查窄操作数的 boxing。标量 F/D 算术支持五种标准舍入模式，使用动态舍入的指令读取 `frm`。算术、平方根、融合乘加、转换和比较会把适用的异常累积到 `fflags`。CSR 的读取、交换、置位和清零访问 `fflags`、`frm` 及其在 `fcsr` 中的共享表示。具体模拟器接受显式的初始 FCSR，原生 RISC-V 输出则在客户机的浮点环境中执行这些操作。
- **位操作与压缩形式。** 每个扩展由 ELF 的 ISA 属性选择。
  - Zba 1.0 启用三种 XLEN 宽度的移位加法形式。在 RV64 上，`add.uw`、`sh1add.uw`、`sh2add.uw`、`sh3add.uw` 和 `slli.uw` 在运算前先对第一个源字做零扩展。
  - Zbs 1.0 启用单比特的清除、提取、翻转和置位，含寄存器与立即数形式。
  - Zbb 1.0 增加带取反操作数的逻辑运算、有符号与无符号的最小/最大值、旋转、前导/尾随零计数和置位计数、符号与零扩展，以及 `orc.b` 和 `rev8`。
  - Zbkb 1.0 在 ELF 仅声明 Zbkb 时接受 `andn`、`orn`、`xnor`、`rev8`、`rol`、`ror` 和 `rori`，并增加寄存器打包（`pack`、`packh`，RV64 上还有 `packw`）、`brev8`，以及 RV32 上的 `zip` 和 `unzip`。
  - Zcb 1.0 增加压缩的字节与半字传输 `c.lbu`、`c.lhu`、`c.lh`、`c.sb` 和 `c.sh`，以及 `c.zext.b` 和 `c.not`。配合 Zbb 时还提供 `c.sext.b`、`c.zext.h` 和 `c.sext.h`；配合 Zba 的 RV64 可使用 `c.zext.w`，M 或 Zmmul 任一存在即启用 `c.mul`。ELF 的 ISA 属性必须标明 Zcb 及其压缩基础（Zca 或 C）。
  - Zicond 1.0 增加 `czero.eqz` 和 `czero.nez`。链接的 ELF 输入需要 `zicond1p0` ISA 属性，重新构建的 LLVM 函数保留 `+zicond`。
- **计数器与机器寄存器。** 带有 Zicntr 2.0 ELF 属性时，`rdcycle`、`rdtime` 和 `rdinstret` 分别从周期、实时和已退役指令计数器读取 XLEN 位；RV32 读取低 32 位，并用 `rdcycleh`、`rdtimeh` 和 `rdinstreth` 读取高 32 位。四种只读形式是 rs1=x0 的 `csrrs` 和 `csrrc`，以及立即数为零的 `csrrsi` 和 `csrrci`；源字段非零就表示要写这些只读 CSR，`csrrw` 和 `csrrwi` 同样如此。原生 C 与 LLVM 读取客户机的 CSR，而 LowIR 模拟每条指令调用一次由 `setRISCVCounterReader` 安装的来源，所选计数器不可用时即停止。带有 Zihpm 2.0 属性时，同样的四种形式读取 `hpmcounter3` 至 `hpmcounter31`（RV32 上还有 `hpmcounter3h` 至 `hpmcounter31h`）；LowIR 通过 `setRISCVHPMReader` 请求一次观测，来源缺失或观测不可用都会使模拟在这次读取处停止。带有 Zicsr 2.0，或某个蕴含它的已接受扩展时，只读形式还可通过 `setRISCVMachineCSRReader` 安装的回调读取 `misa`、`mvendorid`、`marchid`、`mimpid`、`mhartid`、`mconfigptr`，以及机器计数器 `mcycle` 和 `minstret`（RV64 上为全部 64 位，RV32 上为低字，高字由 `mcycleh` 和 `minstreth` 读取）；仅含 ID 的回调 `setRISCVMachineIDReader` 继续为五个标识寄存器服务，无法访问的 CSR 会在写入目的寄存器之前停止模拟。`setRISCVMISA` 设置 hart 的初始值，以及一个为写入 `misa` 提议合法 WARL 值和指令对齐的函数，被拒绝的访问会让两个寄存器都保持不变。 写入 `mcycle` 和 `minstret` 时，LowIR 通过 `setRISCVMachineCounterUpdater` 原子更新计数器。RV32 只修改所选的 32 位半部。
- **PLT。** 已链接的 RV32 和 RV64 可执行文件与共享库支持默认的 psABI PLT。加载器从程序的动态表中读取 `R_RISCV_JUMP_SLOT`。为了命名外部调用，它会检查 PLT 条目是否加载该槽位，以及 PLT0 是否为惰性绑定计算出相同的重定位索引。该机制在去除节头以及启用或禁用链接器松弛时都可使用。变体调用约定和带 landing pad 的 PLT 不在此配置范围内。

### PowerPC

| PowerPC ABI | 准入与链接 |
| --- | --- |
| PPC32 System V | ELF32 且处理器标志为零。第九个整数参数在入口时位于调用方栈指针之上八字节处。跨模块调用使用 secure PLT 或经典的 BSS-PLT。 |
| PPC32 EABI | 不支持。嵌入式标志和 VLE 可执行区域无法通过准入。 |
| PPC64 ELFv2 | 要求任一字节序下 ABI 标志为 2。第九个整数参数从偏移 96 开始。函数符号指明局部入口和 r2 的保留方式。对有两个入口的函数发起全局调用时，其地址放在 r12 中；局部调用则在 r2 中提供被调用方的 TOC。 |
| PPC64 ELFv1 | 已链接镜像用已分配的 `.opd` 节，或成对的 `DT_PPC64_OPD` 和 `DT_PPC64_OPDSZ` 标签标识其描述符表。任一字节序下，标志 0 和 1 都接受这种布局。第九个整数参数从偏移 112 开始。 |

- **PPC32 PLT。** 加载器从运行时重定位表读取 `R_PPC_JMP_SLOT`。有 `DT_PPC_GOT` 时，secure PLT 槽位存放四字节函数指针，加载器会匹配桩代码对 r11 的加载以及经 CTR 的最终转移。在经典 BSS-PLT 中，运行时链接器会把指令写入条目，其重定位序号决定条目的地址和大小。两种布局都能在去除节头的已链接镜像中恢复导入。
- **ELFv2。** 函数指针指向全局入口。加载器从 `st_other` 读取局部入口偏移，并沿全局序言确定该函数的 TOC，发现阶段让两个入口共用同一个函数标识。MedIR 在局部调用处检查传入的 r2，在调用不同的全局入口时检查 r12。PLT 槽位存放八字节函数指针：加载器会把桩代码对 r12 的加载及经 CTR 到其运行时 `R_PPC64_JMP_SLOT` 的转移匹配起来，MedIR 则建模 24(r1) 处的 r2 保存以及调用后到达的重新加载。两个源码后端都会输出被调用方的名称，使原生链接器能选择入口，并在重新构建的二进制中建立提供者的 TOC。
- **ELFv1。** 函数指针是描述符的地址。加载器保留该地址，并按目标字节序读取描述符中的代码地址、TOC 和可选的静态链。去除符号的表可能同时包含 24 字节条目和省略环境字的 16 字节条目；加载器要求布局唯一，且每个条目的目标都可执行。经 CTR 的描述符调用使用从同一描述符加载的代码、TOC 和静态链。已链接的可执行文件可以用 `--emit-relocs` 保留重定位证据，通过未重定位的描述符值初始化项发起的调用会报告缺失的重定位。对于 PLT 调用，加载器把可执行桩代码与运行时 `R_PPC64_JMP_SLOT` 重定位所指向的内联描述符配对。GNU ld 还可以借助 `R_PPC64_TOCSAVE` 把 r2 的保存移到调用方的序言中，GNU 的多 TOC 桩代码则把调用方的 r2 保存在 40(r1)；无法解析的描述符目标、含糊的 TOC 和无法识别的保存/恢复序列需要额外证据。 两种字节序下，`fast-decompile` 都采用描述符的 r2 和 r11，并在 r2 匹配时识别依赖 TOC 的 PLT 导入。
- **分支。** PPC32 和 PPC64 会提升条件直接调用（相对与绝对）、经 LR 或 CTR 的调用，以及经 CTR 的条件跳转。经 CTR 的分支会清除其低两位，并要求 BO 编码使 CTR 保持不变。对于条件 CTR 跳转，LowIR 保留寄存器目标和落空路径，源码与 LLVM 投影则要求已证明的局部跳转目标集合。`isel` 可以在 `mtctr` 之前于局部标签地址之间做选择；两个地址都会在对齐后检查，未知的可选地址会使目标集合保持未解析。
- **标志位。** PPC64 算术建模常见的 CA、OV 和 SO 位。完整读取 XER 需要处理器提供 ISA 3.0 的 CA32 和 OV32 字段的证据，目前会被拒绝。标量编码与标志位定义遵循 ISA 2.07b 和 3.1c 版本的第 I 册和第 II 册。
- **VMX。** 支持的操作有：字节、半字和字通道的无符号与有符号最小/最大值（例如 `vminub` 和 `vmaxsw`；POWER8 增加 `vminud`、`vmaxud`、`vminsd` 和 `vmaxsd`）、模加减（`vaddubm`、`vadduhm`、`vadduwm`、`vsububm`、`vsubuhm`、`vsubuwm`；POWER8 增加 `vaddudm` 和 `vsubudm`）、字进位输出（`vaddcuw` 和 `vsubcuw`）、128 位逻辑运算 `vand`、`vandc`、`vor`、`vxor` 和 `vnor`、舍入平均（`vavgub`、`vavguh`、`vavguw`、`vavgsb`、`vavgsh` 和 `vavgsw`，向正无穷舍入），以及无符号饱和加法 `vaddubs`、`vadduhs` 和 `vadduws`，与无符号饱和减法 `vsububs`、`vsubuhs` 和 `vsubuws`。当总和超过通道最大值，或差值小于零时，结果会被钳位，并置位粘滞的 VSCR[SAT] 位，LowIR 通过 `getPowerPCVSCRSat` 公开它。两个 C 投影都使用 AltiVec 进位内建函数，LLVM IR 使用对应的 PowerPC intrinsic，因此重新编译进位操作只需要 VMX。原生 LLVM 输出选择 AltiVec 并关闭 VSX。AltiVec ABI 在 v2 至 v13 中传递向量，并在 v2 中返回向量。

## 分析覆盖范围

| 阶段 | RISC-V | PowerPC |
| --- | --- | --- |
| 识别与加载 | ELF 类别、机器、标志和属性 | ELF 类别、机器、ABI 标志和字节序 |
| 解码与提升 | 整数 ALU 和字操作、加载/存储、分支、跳转、乘/除、Zca 和 Zcb 整数压缩形式、栅栏、原子操作、寄存器打包与位置换、基础与硬件性能计数器读取、机器计数器和信息读取与 misa 访问、标量 F/D 操作与浮点控制/状态寄存器 | 整数 ALU、有符号与无符号字/双字除法、VMX 无符号字节/半字/字饱和加减法、字节/半字/字/双字模加减、有符号与无符号的通道最小/最大值、字进位输出、逐通道置位计数、CR 比较与位操作、LR/CTR 传输、进位与溢出形式、旋转/掩码、普通、更新形式与字节反转的加载/存储、保留与屏障 |
| CFG 与调用约定 | 直接与间接跳转/调用，经 ra 返回，整数与双精度浮点 ABI 参数寄存器 | 直接与条件分支、CTR 循环、条件直接与间接调用、CTR 跳转与受保护的 LR 返回、整数寄存器参数 |
| 源码与 LLVM | 针对已验证整数子集和标量 F/D 操作的 HighC、LLVM IR 与源自 LLVM 的 C，包括 RISC-V 舍入与 FCSR | 针对已验证 PowerPC 子集、按目标字节序执行的相同阶段 |
| 原生改写 | 不支持 | 不支持 |

- **32 位目标上的宽值。** 单独选中时，直线型 RV32 或 PPC32 叶函数可以根据前两对参数建立 64 位和；两个结果寄存器都必须持有相应的和，且低位加法的进位必须传到高位加法。在 RV32 和 PPC32 上，编译器运行时辅助函数 `__ashldi3`、`__ashrdi3` 和 `__lshrdi3` 接受一个双字，后跟移位计数。恢复过程会检查实际的计数寄存器、分支方向以及到达各个返回点的值；字不匹配、存储不匹配或路径未被证明时，独立结果保持为普通字宽。PowerPC 的 `slw` 和 `srw` 使用计数的六位。
- **PowerPC 除法与乘法。** 除法保留商、记录的 CR0 比较以及对 XER 的 OE 更新。重新编译的 C 和 LLVM 使用原生除法，由目标决定未定义位（包括除以零和有符号溢出），即使操作数相同，每条除法也各自独立执行；LowIR 模拟器把这些位跟踪为未知。在 PPC64 上，`mullw` 写入两个操作数低 32 位的完整有符号乘积，`mullwo` 在该乘积放不进有符号字时置位 OV，`mulldo` 测试双字乘积能否放进有符号双字；两者都会更新粘滞的 SO。`mulhw` 和 `mulhwu` 把乘积的高字放进 GPR 的低字。64 位模式下，GPR 的高字以及记录的 LT、GT 和 EQ 位未作规定，因此 LowIR 保持它们为未知，重新构建的 C 和 LLVM 对每次出现都执行原生指令。`mfocrf` 和 `mtocrf` 只指定条件寄存器的一个字段；LowIR 像 QEMU 一样为 `mfocrf` 的未定义位选择零，指定其他数量的字段则不予提升。
- **原子操作与字节反转传输。** RISC-V 原子操作保留宽度和 acquire/release 位，HighC 与源自 LLVM 的 C 使用面向目标的 GNU 内联汇编来实现排序与保留指令。LowIR 模拟器在单 hart 模型下计算对齐的普通内存；条件存储需要已知的保留状态，多 hart 干扰、设备内存和客户机异常投递都不在该模型之内。在 PPC32 和 PPC64 上，`lhbrx`、`lwbrx`、`sthbrx` 和 `stwbrx` 以相反字节序传输半字或字，PPC64 还支持 `ldbrx` 和 `stdbrx`，Power ISA 3.0 的 `cnttzw` 和 `cnttzd` 则统计尾随零。
- **POWER10 前缀形式。** 在普通 PPC64 代码中，`paddi`、`plbz`、`plhz`、`plha`、`plwz`、`plwa`、`pld`、`pstb`、`psth`、`pstw` 和 `pstd` 使用有符号 34 位位移。两个指令字各自遵循 ELF 字节序。PC 相对形式使用其前缀的地址并要求 RA 字段为零，且这条八字节指令必须落在同一个 64 字节取指块内。
- **跳转表。** 已链接的 RV32 或 RV64 函数可以用同一个 `lui` 与 `addi` 序列构造整数常量和表地址。在索引加载处，只要全部可能读取的范围落在有文件支撑的只读存储内，并保持在已知数据对象边界之内，MedIR 就能恢复该表。无界索引、跨相邻对象的读取或可写映射仍需要其他地址证据。
- **配置之外。** 严格的 lifter 会在原始 VA 处报告不受支持的指令。其他 RISC-V 系统与 CSR 指令、V 扩展和厂商扩展仍需要提升支持。更多的 PowerPC VMX 操作、VLE、SPE、VSX、其他前缀形式和系统指令同样不在此配置范围内。相对重定位按目标字节序写入链接时的指针，全宽绝对重定位则保留符号和加数。PowerPC 的浮点参数、可变参数及聚合类型调用需要单独的 ABI 覆盖。分析前，请先链接带有针对已分配节的重定位的对象。原始固件映射和原生客户机执行有各自独立的入口与覆盖。

## 验证

CTest 套件覆盖去除符号的已链接 ELF、指令宽度、ABI 拒绝、直接调用目标和可重定位的返回地址。它们把标量结果与锁定的 Unicorn 2.1.4 对照，并涵盖原子旧值、保留和排序。

```sh
python3 scripts/build.py build-release --target NeverDELFIntegerTargetTests NeverDELFIntegerSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDELFInteger(Target|Semantic)Tests$' --output-on-failure --parallel 4
```

`unittests/lift/elf-integer` 中的 Python fixture 会把每个已验证程序重新构建为 HighC、源自 LLVM 的 C，以及 `-O0` 和 `-O2` 下的 LLVM IR，再将结果与原始机器码比较。它们需要带 RISC-V 和 PowerPC 后端、并支持构建所生成 LLVM IR 方言的 Clang，以及 ELF LLD、pyelftools 和 Unicorn 的 Python 绑定。重新构建与目标相关的源码时，请使用匹配的编译器目标和 ABI；对大端 PowerPC64，编译所生成的 C 或 LLVM IR 时都要传入 `-mabi=elfv2`。

```sh
python3 unittests/lift/elf-integer/roundtrip.py \
  --neverd build-release/bin/neverd --clang /path/to/clang --ld /path/to/ld.lld
```

每个 fixture 都以相同方式接受 `--neverd`、`--clang` 和 `--ld`；下列脚本各自另有要求。

| fixture | 覆盖内容 | 额外要求 |
| --- | --- | --- |
| `ppc_products.py` | 两种字节序下，PowerPC 乘积和 CR0 字段在原始程序与全部三种投影中的表现 | — |
| `wide_shifts.py` | 全部六种配置上，移位计数 0 到 63 的三个 compiler-rt 移位辅助函数 | `--builtins` 选择另一个 compiler-rt 源码目录 |
| `bit_operations.py` | Zbb、Zbkb 和 Zcb、带索引的字节反转传输以及尾随零计数 | `--qemu-dir /usr/bin`；对 PPC64 ELFv1，传入 `--profiles powerpc64 powerpc64le --ppc64-abi elfv1` 和 GNU PowerPC64 链接器 |
| `conditional_branches.py` | `isel` 的选择、CTR 传输，以及参数提供目标时的诊断 | 对 ELFv1 描述符，使用 GNU PowerPC64 ld 并传入 `--ppc64-abi elfv1 --profiles powerpc64 powerpc64le` |
| `counter_vmx.py` | RISC-V ILP32、ILP32D、LP64、LP64D 以及两种 PowerPC 字节序上的 Zicntr 计数器和 VMX 操作 | `--qemu-dir /usr/bin`；`--elfv1-ld /path/to/powerpc64-linux-gnu-ld` 可加入 ELFv1 描述符 |
| `hpm_counters.py` | QEMU 系统模拟下的 Zihpm 计数器 | `--qemu-dir /usr/bin`；`--machine-csrs` 加入机器信息、`misa` 以及已冻结的周期计数器和已退役指令计数器的读取；`--misa-writes` 与 `--spike /path/to/spike` 加入 `misa` 写入 |
| `extended_scalar.py` | Zicond 和 POWER10 前缀形式，包括 PC 相对的 PLT 调用 | `--qemu-dir /usr/bin`；PLT 需要 `--profiles powerpc64 powerpc64le --ppc64-loaders /path/to/powerpc64/libc.so /path/to/powerpc64le/libc.so` |
| `riscv_plt.py` | 不同模块基址下，采用立即绑定和惰性绑定的 RISC-V PLT 调用与尾调用 | 带 `elf32lriscv` 与 `elf64lriscv` 仿真模式的 ELF LLD 或 GNU ld |
| `ppc64_elfv1.py`, `ppc64_elfv1_plt.py` | ELFv1 描述符、TOC 数据、函数指针、静态链和 PLT | 带 `-mabi=elfv1` 的 Clang，以及通过 `--ld` 指定的 GNU PowerPC64 链接器 |
| `ppc32_plt.py` | 两种字节序下的 PPC32 secure PLT 与经典 BSS-PLT | ELF LLD 以及同时支持两种字节序的 GNU 链接器 |
| `ppc64_elfv2.py` | ELFv2 入口、TOC 分组和 PLT，包括 POWER10 PC 相对的情形 | 分别用 ELF LLD 和 GNU PowerPC64 链接器各运行一次 |

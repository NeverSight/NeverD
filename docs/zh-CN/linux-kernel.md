[English](../linux-kernel.md) · [文档索引](README.md)

# Linux 和 Android 内核镜像与模块

| 目标 | 入口 | 来宾架构 |
|---|---|---|
| 查看内核、启动镜像和模块，恢复符号并反编译 | `headers --json`、`decompile`、`fast-decompile` | i386、x86-64、arm64 |
| 在来宾内存中链接模块、调用一个内核函数 | `execution` 的 `linux-kernel` 环境 | i386（标量调用）、x86-64、arm64 |
| 运行调用 Linux 系统服务的用户程序 | `emulate` 的 `linux-elf64-v1` 配置 | x86-64、arm64 |
| 调用 Android 原生库 | `emulate` 的 `android-x86_64-api28-v1` 或 `android-aarch64-api28-v1` 配置 | 分别对应 x86-64 和 arm64 |

内核态执行以单次函数调用为单位。它没有整机启动流程、中断控制器、调度器、实时的每 CPU 状态或隐式硬件设备。加载成功只说明镜像和依赖符合检查条件。执行时遇到缺少的服务、指令或设备仍会停止。模块只进入来宾内存，不会安装到宿主内核。

## 直接读取发行镜像

```sh
neverd headers --json /images/boot-lz4.img
neverd headers --json /images/vmlinuz
neverd headers --json /modules/cordic.ko.zst
neverd headers --kernel-config /images/boot-lz4.img > kernel.config
neverd headers --kernel-config --json /images/vmlinuz
neverd exports --json /images/Image
neverd disasm --func int_sqrt /images/Image
neverd cfg --json --func int_sqrt /images/Image
neverd decompile --func int_sqrt /images/Image
neverd fast-decompile --func int_sqrt /images/Image
```

请把路径和函数名换成镜像实际包含的内容。装载器按文件签名、头字段和各段范围识别输入，无需相邻的 `vmlinux`、`System.map` 或外部解压程序。也可直接指定链接好的 ELF。

i386 和 x86-64 的普通、快速反编译都会检查跳转目标。直接跳转到已链接的 [`__x86_return_thunk`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/retpoline.S)，且目标首条指令是未修改的普通 `RET` 时，保留结果寄存器的值。x86-64 也支持 GKI 中带有 `2E` 前缀的 6 字节跳转。`CALL`、`RET imm` 和其他跳转目标不适用。

快速反编译会保留 [`__fentry__`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/ftrace_64.S) 调用。若内核跟踪表列出了该调用点，且探针的指令只执行空操作和返回，即使只选择调用者也能保留寄存器参数。已链接的 i386 镜像可能同时缺少跟踪表的起止符号。此时，只有函数首条指令直接调用唯一的 [`__fentry__`](https://github.com/torvalds/linux/blob/v6.1/arch/x86/kernel/ftrace_32.S)，且目标以未经修改的 `RET` 开头，Fast 才会保留 `eax` 中的首个入参。这些检查针对镜像中实际存储的代码，不预测启动后的动态补丁。

例如，部分 x86-64 内核的 `int_sqrt` 只在输入大于等于 2 时执行 `BSR`。能证明源操作数非零时，目标寄存器的旧值不会成为这条指令需要的入参。把输入暂存到栈上再扫描同一个字也适用。如果写入的是另一个值、寄存器被部分改写或当前分支允许零值，分析仍会保留可能用到的旧值。

对能识别出 Linux 内核补丁位置的 x86-64 镜像，快速模式还会检查叶函数如何保存寄存器。例如 [`__sw_hweight32` 和 `__sw_hweight64`](https://github.com/torvalds/linux/blob/v6.12/lib/hweight.c) 会保存再恢复 `rdx`，但计算结果只需要一个参数。只有在函数把整个整数寄存器保存在入口栈指针以下的私有空间、没有读取该槽且没有暴露栈帧地址时，快速模式才会忽略这次保存。恢复后使用原值或把它写回调用方栈空间时，仍会保留该输入。

i386 的内核导出表可能没有函数长度。对[软件位计数函数](https://github.com/torvalds/linux/blob/v6.12/arch/x86/lib/hweight.S)，NeverD 逐条确认保存 `edx`、用 `eax` 覆盖它、中间仅做寄存器运算、恢复 `edx` 并返回。反编译 `__sw_hweight64` 时，两次调用之间分别保留 `edx` 中的高半输入和 `ecx` 中的第一次计数，输出按低半和高半显示两个 32 位输入。

带有 [IKCONFIG](https://github.com/torvalds/linux/blob/v6.12/kernel/configs.c) 的内核可以用 `headers --kernel-config` 导出 UTF-8 配置原文。加上 `--json` 可同时获取 `text`、完整的 `options` 索引、原文 SHA-256 和字节数，以及解包后镜像中 gzip 成员的位置与长度。索引保留完整的 `CONFIG_` 名称和字符串的引号，明确关闭的选项记为 `"n"`，未列出的选项保持未知。C 接口 `neverd_linux_config_json` 与 Python 属性 `Session.linux_config` 返回同样的结果。

对没有外层封装的 arm64 镜像，仅有 Image 头和配置标记还不够。若未恢复内核元数据，还需在镜像中找到 `Linux version ` 标记，才能查询配置。

普通 `headers --json` 在 `linux_config.features` 中摘要列出架构、内存页、模块和调试相关选项。没有记录时省略 `linux_config`，损坏时返回 `linux_config.error`，不影响其他头信息。提取器验证标记、gzip 完整性、架构和存储方式，支持平坦的 arm64 镜像、ELF 的只读 `.rodata` 节，以及自报名称为 `configs` 且 `CONFIG_IKCONFIG=m` 的模块。压缩前后各限 2 MiB，选项上限为 65,536。该查询独立于装载和解码，也不会自动切换进程模型。

- Android 启动镜像需包含 `ANDROID!` 标记、版本 0 到 4 的头和完整的非空内核。装载器忽略 ramdisk，不验证 AVB，不拆分 `vendor_boot`，也不把缺少内核的 `init_boot` 作为内核。
- 旧版 Android v0、v1 还可装载 [arm64 Image.gz 后紧跟 DTB](https://source.android.com/docs/core/architecture/bootloader/dtb-images) 的内核，也支持 [`Image.lz4-dtb`](https://android.googlesource.com/kernel/msm/+/android-msm-marlin-3.18-oreo/build.config)。两种文件均可独立装载。`linux_boot.payload_size` 计算到内核的最后一个校验字段或长度尾标，输入摘要仍覆盖整个文件。
- x86 的 bzImage 需有 Linux setup 头、加载到高地址的标志，以及 2.08 或更新的启动协议。装载器按协议提取内部 ELF，并根据装载段和可执行节把物理入口换算为虚拟地址。一个可执行段可能同时映射只读数据。i386 和 x86-64 的填充边界与数据指针扫描会核对代码节，跳过已有函数符号、导入桩或展开记录覆盖的范围。
- [统一内核镜像 UKI](https://uapi-group.org/specifications/specs/unified_kernel_image/) 需要唯一的、由文件提供的 `.linux` 节。装载器检查节范围和内核架构，支持独立或嵌套的 [arm64 EFI zboot](https://github.com/torvalds/linux/blob/v7.0/drivers/firmware/efi/libstub/zboot-header.S)。`linux_boot` 按实际层次给出 `unified_kernel_image` 和 `efi_zboot`。载荷偏移从原文件开头计算。装载器不运行固件、不验证签名、不挂载 initrd。
- arm64 支持平坦的 Image 和带 EFI 入口的 Image。原始镜像地址、从 kallsyms 恢复的链接地址与设备启动后的实际地址需分开看。`headers --json` 在验证 Image 头后给出 `linux_arm64_image`，包括整数形式的 `text_offset`、`image_size`、`flags` 和解读后的 `endianness`、`near_dram_base`。仅在明确声明页大小时返回 `page_size`，值为 4096、16384 或 65536 字节。Android 启动头里的对齐值只描述外层容器。
- 支持 gzip、bzip2、Linux 旧式 LZ4、[标准 LZ4 帧](https://github.com/lz4/lz4/blob/dev/doc/lz4_Frame_format.md)、Zstandard、XZ 和旧式 LZMA。标准帧（`lz4-frame`）支持独立块和关联块。装载器检查帧描述符、声明的内容长度，以及随帧提供的块校验和内容校验，不支持外部字典。[arm64 的 Image.bz2](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/boot/Makefile) 直接使用压缩流。[x86 的 bzImage](https://github.com/torvalds/linux/blob/v6.12/arch/x86/boot/compressed/Makefile) 采用 bzip2 时，还会核对 Kbuild 追加的解压长度。bzip2 要求可链接进共享库的静态库，配置时加 `-DCMAKE_DISABLE_FIND_PACKAGE_BZip2=ON` 可禁用。Zstandard、XZ 和旧式 LZMA 依赖构建时可用的库。仅使用 LLVM 的 Zstandard 解码路径需要已知解压长度。独立的压缩文件必须能识别为 arm64 Image 或带 Linux 模块元数据的可重定位 ELF。解压结果最多 512 MiB，解码器工作内存上限为 128 MiB。

JSON 的 `linux_boot` 或 `linux_module` 给出压缩类型、存储载荷在原文件中的偏移和长度、解压后字节数及 SHA-256。原文件的 SHA-256 继续标识输入。分析和按虚拟地址读取使用内部镜像，不能按解压后的偏移直接修改外层文件。

去掉符号表的 i386 和 x86-64 内核还可以通过 kallsyms 和只读 `.BTF` 节识别函数。名称在 kallsyms 中只能出现一次，类型须为 `T` 或 `t`，地址须位于文件提供的可执行 `.text` 节，BTF 中也须有唯一的同名函数定义。这能识别某些 GKI 版本中缺少跟踪标记的局部函数，例如 `put_dec_full8`。弱符号、重名标签、仅有声明的记录或损坏的表都不能提供这项证据。装载器保留原地址，不推断函数长度，也不增加模块导出。

对于内含 ELF 的 x86 启动镜像和压缩内核模块，调试信息查找使用内层 ELF 的 DWARF、构建标识和 `.gnu_debuglink`。采用内嵌 DWARF 前，NeverD 会分别核对外层文件和解码后字节与加载时记录的摘要。分离调试文件可提供名称与行号，不能单独证明镜像内对象的范围。加上 `--no-debug` 可以跳过调试信息查找。

压缩的 ELF 模块要有可写的模块描述符，以及 `.modinfo` 中非空且以零结尾的 `vermagic`。单条记录含结束符最多 64 KiB。所有记录共用 4 MiB 预算，允许一个驱动声明大量设备别名。

用 `headers --modinfo` 列出模块的设备别名、固件、许可证、参数类型与说明、导入的命名空间和软依赖等声明。输出保留重复键、空值及原始顺序。加入 `--json` 可读出 `records` 中每一项的 `key`、`value` 和解压后 ELF 内的 `file_offset`。非 UTF-8 记录或缺少有效键值分隔的记录以 `raw_hex` 保存，不含末尾的零字节。C 接口为 `neverd_linux_modinfo_json`，Python 接口为 `Session.linux_modinfo`。详细查询最多返回 65,536 条记录。查询不会加载固件或修改运行参数。

原始和压缩模块的 `linux_module` 都会列出 `vermagic`、`alias_count` 和 `firmware_count`。若模块声明了 `name`、`description`、`srcversion` 和 `depends`，也会显示对应字段。`depends: []` 表示明确声明没有依赖，字段缺失表示没有声明。可以据此选择依赖模块，运行时只打开显式提供的镜像。

对于没有 EFI 导出目录的 arm64 Image，`exports`、`modules lookup` 和 `--func` 会核对内核导出表和 kallsyms 中的代码标签。名称和地址都要一致，首条指令需位于文件提供的可执行字节中，且不能越过下一个符号。查询排除只读数据和备用指令存储区，不更改自动发现的函数列表。单独反编译一个只有自动名称的函数时，普通和 Fast 输出会采用唯一可核实的代码导出名。若同一地址有多个导出名，则仍按地址命名。函数列表中已有的名称优先。例如，装载器可以根据代码标签和完整的指令范围识别两个紧邻的叶函数。即使仅第一个有导出，`Session.function_at` 和 `Session.function_by_name` 也能查到两个入口。仅凭一次显式查询不会向函数列表中新增入口。

即使 `funcs` 没有列出入口，`cfg --func` 也能按已核实的导出名或准确起始地址生成控制流图。仅凭函数内部的地址无法创建新图。`disasm`（包括单条指令 IR 和寄存器流）、`hex --addr`、`xrefs --addr` 也接受该导出名。

有些 GKI 构建保留了函数代码，却裁剪了模块导出。若普通符号、导出和调试信息中都没有指定名称，`modules lookup` 和内核执行还会核对 Image 内的两份证据。kallsyms 必须有唯一的全局代码标签（`T`），内嵌 BTF 必须有唯一的同名函数定义。部分构建工具把所有 BTF 函数标为静态，此时仍按 kallsyms 判断可见性。指令和映射检查与导出相同。局部、弱、重名或只有声明的符号不符合条件。查询不需要外部符号文件，也不会增加导出、模块导入绑定或自动分析入口。

核实的函数名也可用于 `cfg --func`、`disasm --func`、`hex --addr`、`xrefs --addr`、普通反编译与快速反编译。对显式指定且尚无名称的入口，优先采用唯一的已核实导出名。没有对应导出时，才会采用唯一的已核实定义名。若多个导出指向同一地址，仍保留按地址生成的名称。

旧版 arm64 内核（如 Android 3.18）的导出记录可使用[两个绝对指针](https://github.com/torvalds/linux/blob/v3.18/include/linux/export.h)。装载器按已验证的 `_text` 链接地址将两个指针换算到当前镜像。导出值可以指向启动内存范围内的零填充区，名称必须位于文件中有实际字节的字符串池。这种记录没有命名空间。3.18 内核若带 CRC，每个值占一个高 32 位为零的 64 位槽。如果指针和相对偏移两种解释都成立，则拒绝该表。

部分 Android 4.4、4.9 内核的导出槽位在文件中为零。NeverD 会核对 `__relocate_kernel` 或 `__primary_switch` 中的 [arm64 早期重定位循环](https://github.com/torvalds/linux/blob/v4.9/arch/arm64/kernel/head.S)、表偏移和长度，并通过 kallsyms 验证链接地址。对于相邻的普通表和 GPL 表，查询只在临时副本中填充各槽位。每个指针和每个 64 位版本槽都必须恰好对应一条 `R_AARCH64_RELATIVE`，CRC 为零时也一样。缺失、重叠、重复或与原有值冲突都会让两张表一起失效。查询不会改写镜像，内核执行还会单独验证其余启动重定位。

较新的内核可以把需要重定位的 64 位指针对与 [32 位 CRC 槽](https://github.com/torvalds/linux/blob/v4.14/include/linux/export.h) 配合使用。查询这种布局会读取内嵌配置。两张表都必须每个导出对应一个 32 位值，`CONFIG_MODVERSIONS=y` 且未启用 `CONFIG_MODULE_REL_CRCS`。直接读取槽内的 CRC。若槽位有 `R_AARCH64_ABS32`，只接受一条符号索引、加数和原值全为零的记录。配置缺失、损坏或使用相对 CRC 引用时，不解析这种布局。

部分 Linux 6.1 及更新的内核只保留文本符号。确认内核版本和只读区间后，装载器会查找两段按名称排序的 PREL32 导出表、逐项对应的 CRC 以及连续的字符串池。两段都要有独立文本标签印证。如果证据不足、有多组候选，或镜像明确给出的边界损坏，就不据此绑定符号。

### 读取内核导出表中的代码和数据

```sh
neverd headers --kernel-exports --no-debug --json "$KERNEL"
```

结果包含 `arch` 和 `exports` 数组。每条记录给出 `name`、十六进制 `addr`，镜像有版本表时还会给出无符号的 `crc`。SDK 可用 `Session.linux_kernel_exports` 或 `neverd_linux_kernel_exports_json` 读取同一张表。

[Linux 导出表](https://github.com/torvalds/linux/blob/v6.12/include/linux/export.h)同时包含代码、`tty_std_termios` 等普通数据和每 CPU 数据。请按当前镜像解释地址。每 CPU 偏移还需要对应的 CPU 基址。对 arm64 的裸内核，普通 `exports` 视图仍保留原有的代码检查。

如果符号属于[内核符号命名空间](https://docs.kernel.org/core-api/symbol-namespaces.html)，本查询和 `headers --module-imports` 的 `exports` 项都会给出 `namespace`。字节序列无法按 UTF-8 解码时，`namespace_hex` 以小写十六进制保留原始字节。空命名空间省略这两个字段。只要有一个导出使用命名空间，文本表格就会增加 `Namespace` 列。核对使用该符号的模块时，还要对照 `headers --modinfo` 中的 `import_ns` 记录，单凭 CRC 相同无法确认该声明。

镜像缺少足够的表边界信息时，查询会报错。对声明了[符号版本](https://github.com/torvalds/linux/blob/v6.12/Documentation/kbuild/modules.rst)的模块，使用导出数据前先与 `headers --module-imports` 的名称和 CRC 逐项核对。

当 `_find_next_bit` 只有一个导出，且内核 BTF 含有唯一、受支持的同名定义时，
导出 JSON 还会给出 `bitmap_abi.next_bit_args`。详见[选择位图查找 ABI](#选择位图查找-abi)。

### 使用配套内核的每 CPU 数据

当 NeverD 能定位初始模板时，`headers --kernel-exports`、`neverd_linux_kernel_exports_json` 和 `Session.linux_kernel_exports` 还会返回 `per_cpu`。[BTF 数据节](https://github.com/torvalds/linux/blob/v6.18/Documentation/bpf/btf.rst#L404-L425)给出字节偏移和大小。已链接的 ELF 提供 `.data..percpu` 的地址。对于 arm64 裸镜像，至少要有两个无歧义的名称位于不同偏移且指向相同基址，其他匹配项也必须一致。模板对象包含十六进制 `addr`、字节数 `size` 和 `variables`。每个变量给出导出名 `name`、`offset` 和 `size`。别名还会给出原名 `btf_name`。若模板校验失败，可查看 `per_cpu_error`。没有可用 BTF 的内核仍可提供普通导出表。

```sh
fixtures=build/unittests/emulation/kernel-fixtures
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$fixtures/X64-percpu.elf" --per-cpu --import-addresses \
  "$fixtures/X64-percpu.ko" > per-cpu.json
```

此样例的模板从[地址零](https://github.com/torvalds/linux/blob/v6.18/arch/x86/kernel/vmlinux.lds.S#L309)开始，长 72 字节。`--per-cpu` 把它复制到 `environment.per_cpu.bytes_hex`，并将来宾分配大小向上取整到 4096 字节。对导入的 `kernel_ticks`，脚本在 `import_data` 中写入 `{"per_cpu_offset":64,"size":8}`。这块可写区域的初始值为 35。报告给出实际来宾地址 `address`、取值为 `per_cpu` 的 `kind` 以及相对 `per_cpu_base` 的偏移。直接按 CPU 偏移访问和按符号访问会读写同一份数据。

在 i386 上，把同一条命令的文件名换成 `I386-percpu.elf` 和 `I386-percpu.ko`。这个模板从 `0xc1001000` 开始，长度 68 字节。`kernel_ticks` 位于偏移 64 处，占 4 字节。在 Unicorn 中用参数 7 调用 `add_ticks` 会返回 42。每次新建执行会话时都从原始模板开始。

使用自己的模块时，请提供同次构建的内核。脚本会核对架构、可用的版本信息、导出地址、变量大小和模块要求的 CRC。若模板范围内的导入没有确切的类型大小，或声明互相冲突，脚本会报错。单个变量上不能再指定 `bytes_hex` 和 `writable`。初值不包含调度器或设备探测在运行时产生的变化。

### 运行前检查模块引用

```sh
neverd headers --module-imports /images/drivers/example.ko.xz
neverd headers --module-imports --json /images/drivers/example.ko.xz
```

也可以调用 `neverd_linux_module_imports_json` 或 `Session.linux_module_imports`。结果包含架构 `arch`、重定位总数 `relocations` 和按名称排序的 `imports`。查询只统计带 `SHF_ALLOC` 标记的目标节中引用到的未定义全局符号和弱符号。仅在调试节出现的引用和没有被引用的声明会被排除。`binding`、`kind` 和数值 `elf_type` 来自 ELF 符号表。若 `kind` 为 `unspecified`，需要结合提供方或源代码确认用途。

`branches` 统计分支重定位，`addresses` 统计指向符号本身的地址重定位，`other` 包括带偏移和内存访问等形式。x86-64 和 arm64 与执行时使用相同的分类规则。arm64 的页地址和页内偏移分开计数。x86-64 的 `.static_call_sites` 记录中，第二个 32 位字段可能引用 `__SCT__` 跳板并在最低位携带[尾调用标志](https://github.com/torvalds/linux/blob/v6.1/tools/objtool/check.c#L642-L658)。此时按地址计数，链接保留标志，不改写调用点。

[i386 REL](https://github.com/torvalds/linux/blob/v6.1/arch/x86/kernel/module.c#L97-L113) 的查询和链接都从文件中读取重定位位置原有的 32 位加数。可执行节中的 `PC32` 和 `PLT32` 只有加数为 `-4` 且匹配近调用或近跳转操作码时才计入分支。数据中的 `R_386_32` 和 `R_386_PC32` 在加数为零时计入地址。代码中加数为零的 `R_386_32`，从有明确长度且范围无歧义的函数符号起点解码。当指令将 32 位立即数传入寄存器、写入内存、压栈或用于比较时，计入地址。无索引的绝对 `lea` 取址也计入地址。对 `movl $callback, slot` 和 `cmpl $callback, slot`，只有立即数计入地址，目标位置的位移仍归入 `other`。内存读取和无法确认指令边界的字段仍计入 `other`。

这些计数无法确定实际执行了哪些指令，也不能证明指针是否会被解引用。配置 `import_kinds` 或 `import_data` 前请核实符号定义和数据布局。查询不会自动选择提供方或分配内存。

另一个数组 `versions` 按名称给出模块要求的[符号版本](https://docs.kernel.org/6.14/kbuild/modules.html#module-versioning)。它也可能包含没有对应重定位的 `module_layout`。其中 `crc` 在 JSON 中是 32 位无符号整数，文本模式用十六进制显示。读取 `__versions` 时按 ELF 字长确定名称起点，也支持成对的 `__version_ext_names` 和 `__version_ext_crcs`。同名记录的值必须一致。空数组表示没有版本依据。执行时只核对模块和提供方都声明了版本的符号。

可选的 `exports` 数组列出模块自身经验证的导出项。每项含 `name`、链接时地址 `addr` 和可选的 `crc`。可重定位目标中的首个函数地址可以为零，加载器会同时检查值和名称的重定位。版本值可以直接存储，也可以像 [arm64 Linux 5.15](https://github.com/torvalds/linux/blob/v5.15/arch/arm64/kernel/module.c#L280-L291) 那样来自绝对符号。缺少导出表时无法据此确认导出。最终的来宾地址需从运行时清单中查询。

### 读取模块的 BTF

模块自带完整 `.BTF` 表时，直接使用 `neverd types --no-debug --layout --json --type=queue_tag "$MODULE"`，把 `queue_tag` 换成实际类型名。局部类型接口也可以直接查询，支持未映射到内存的节和压缩模块。拆分 BTF 需要按下文配对。

如果 virtio 编译为模块，`struct virtio_driver` 可能只出现在模块类型表中。把 `KERNEL` 指向编译模块时[提供基表](https://github.com/torvalds/linux/blob/v6.1/scripts/Makefile.modfinal#L40-L46)的同一份内核。可以使用带 BTF 的 arm64 Image 或已链接的 vmlinux。`MODULE` 指向配套模块。第一条命令查询类型，第二条根据 `driver.json` 中的注册记录准备来宾布局。

```sh
neverd types --no-debug --btf-base="$KERNEL" --layout --json \
  --type=virtio_driver "$MODULE"
python3 scripts/prepare_linux_kernel.py --kernel "$KERNEL" --module-btf \
  --driver-layouts --options driver.json "$MODULE"
```

`--module-btf` 需要指定一个模块、配套内核和至少一项布局查询。压缩模块也可以读取。用 `neverd headers --json` 查看 `linux_module.btf_kind`。没有 `.BTF` 的模块省略此字段。`standalone` 表示模块自带完整表，布局直接取自模块，内核仍用于读取构建配置。`split` 表示查询时会合并两张表的类型编号和字符串偏移。含 `.BTF.base` 的模块标记为 `distilled`。其他模块若无法读取节或表头格式错误，则标记为 `invalid`。精简基表的匹配和具体类型记录的验证均在导入时进行。

[GCC 15](https://github.com/gcc-mirror/gcc/blob/releases/gcc-15/gcc/btfout.cc#L373-L383) 可能为带名称的枚举前置声明生成大小为零且没有枚举值的记录。读取模块自带的完整 BTF 时，NeverD 会在指针和函数声明中保留枚举名称，例如 `device_get_dma_attr` 的返回类型。即使后面出现同名定义，两者也使用各自的类型编号。前置声明的大小未知，字段或数组直接用它存放枚举值时，导入仍会失败。内核与拆分表沿用原来的检查。

拆分 BTF 仅使用基础内核字符串时可以有[长度为零的字符串区](https://github.com/torvalds/linux/blob/v6.18/kernel/bpf/btf.c#L5089-L5096)。NeverD 会核对架构、`vermagic` 与内核 UTS 发行号，以及双方都有的导出符号版本。发行号相同的两次构建仍可能有不同的基表，请保留原始配对。

含 `.BTF.base` 的 `distilled` 模块沿用同一配对方式。NeverD 读取[精简基表](https://docs.kernel.org/bpf/btf.html#btf-base-section)，在副本中[重定位类型编号和字符串偏移](https://github.com/torvalds/linux/blob/v6.12/tools/lib/bpf/btf_relocate.c)。模块结构按值嵌入的记录必须与内核中的大小一致，包括经数组和类型别名嵌入的情况。若仅通过指针引用，且同名记录唯一，可以接受大小变化。缺少所需类型或仍有多个匹配项时，导入失败，当前会话保留此前的类型。原模块和内核文件保持不变。

模块载入后可依次调用 `session.load_split_btf(kernel)` 和 `session.local_type("virtio_driver")`。C 接口是 `neverd_local_types_load_split_btf` 和 `neverd_local_type_json`。替换配对失败会保留原类型库，换载镜像会清除配对。关闭仿真的构建也支持这些查询。

### 按设备树节点查找驱动模块

可以使用同一次构建生成的 `modules.alias` 文本，也可以直接检查指定模块的 `.modinfo`。下例使用 Tegra132 Norrin 的键盘节点。请替换为实际的设备树、索引和模块文件路径。使用 `vendor_boot` 时，镜像中须有选中的设备树。

```sh
python3 scripts/match_linux_drivers.py /images/vendor_boot.img --dtb-index 0 \
  --node /spi@7000d400/cros-ec@0/keyboard-controller \
  --modules-alias /images/modules.alias
python3 scripts/match_linux_drivers.py /images/board.dtb \
  --node /spi@7000d400/cros-ec@0/keyboard-controller \
  --module /images/drivers/cros_ec_keyb.ko
python3 scripts/prepare_linux_modules.py --dtb /images/board.dtb \
  --node /spi@7000d400/cros-ec@0/keyboard-controller \
  --modules-alias /images/modules.alias --module-dir /images/drivers > modules.json
```

前两条命令列出所有候选模块、[Linux OF 别名](https://github.com/torvalds/linux/blob/v6.12/drivers/of/module.c)、原始顺序的兼容字符串和节点自身的可用状态。别名去掉节点的单元地址，将兼容值里的空格替换为下划线。没有设备类型时使用 `(null)`。节点状态为 `ok`、`okay` 或缺失时可用。禁用节点仍可能匹配别名。实际设备枚举和探测结果取决于总线及运行时环境。

一次可指定最多 256 个不同的 `--node` 路径。可选择不超过 32 MiB 的文本索引，或最多 64 个 `--module` 文件。直接读模块时还会列出各文件声明的固件。匹配时将连字符视为下划线，支持 `*` 和 `?` 通配符，拒绝方括号表达式及转义。不会查询其他总线别名或宿主配置。内建驱动可另用 `--builtin-modinfo` 查询。

第三条命令要求选中的节点可用且模块名唯一，并在解析依赖前用文件实际的 `.modinfo` 复核。也可以把 `--module-dir` 换成 `--package` 和新的 `--stage-dir`，从包内选择主模块。索引过期、候选缺失或重复时停止。

### 用设备别名查找驱动

已有 PCI、USB、ACPI、I²C 或 SPI 等设备标识时，配合相同构建的文本 `modules.alias` 使用 `--modalias`，无需设备树。下面的 PCI 标识可在把 `virtio_pci` 编译为模块的 GKI 发行包中选中这个驱动。

```sh
ALIAS='pci:v00001AF4d00001000sv00001AF4sd00000001bc02sc00i00'
python3 scripts/match_linux_drivers.py --modules-alias /gki/modules.alias \
  --modalias "$ALIAS" --modalias 'acpi:BCM2E00:'
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12 --check-symbols --module-dir /gki \
  --modules-alias /gki/modules.alias --modalias "$ALIAS" > modules.json
```

第一条命令不需要 NeverD 可执行文件。输出的 `aliases` 按输入顺序保留全部候选。最多可指定 256 个不同的设备标识，必须包含总线前缀。也可以把 `--modules-alias` 换成最多 64 个 `--module` 文件，直接读取模块并列出固件声明。

如果模块包自带 `modules.alias` 文本，使用 `--package-alias` 可以直接读取。下面的 USB 标识可以在匹配的 GKI 系统模块分区中选出 `ftdi_sio`。

```sh
python3 scripts/match_linux_drivers.py --package /images/system_dlkm.img \
  --modalias 'usb:v0403p6001d0100dc00dsc00dp00icFFiscFFipFFin00'
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package /images/system_dlkm.img --package-alias \
  --modalias 'usb:v0403p6001d0100dc00dsc00dp00icFFiscFFipFFin00' \
  --stage-dir selected > modules.json
```

第一条命令只预览索引，不提取模块。`package_alias` 是索引的相对路径，每个候选的 `package_matches` 是该版本目录中的同名模块文件数。零表示缺失，大于一表示文件有歧义。查询时可选一个 `--image` 和一个 `--partition`。如设备树也在同一归档中，可以同时传入 `--dtb-image` 和 `--node`。

省略路径时，主包中必须只有一份 `modules.alias`。有多个发行版本时，可指定相对 `--package-root` 的完整路径，例如 `--package-alias 6.12.0-gki/modules.alias`。主包内仅从该索引所在目录及其子目录选择目标模块和依赖。显式指定的提供包仍可补充依赖。索引仅读入内存，最大 32 MiB。选中的模块还要通过 `.modinfo` 别名复核。这个选项也适用于带 `--node` 的设备树查询。

匹配区分大小写，按 [kmod 的规则](https://github.com/kmod-project/kmod/blob/v34/shared/util.c#L65-L106)把字符组外的连字符转为下划线。除设备树别名外，[模块声明](https://github.com/torvalds/linux/blob/v6.12/scripts/mod/file2alias.c)可含 `*`、`?` 和 `[0-9A-E]` 一类的字母数字范围。不支持转义、POSIX 字符类和查询中的通配符。

第二条命令要求唯一的模块名。它会先复核模块自身的 `.modinfo` 别名，再跟踪依赖。可以用 `--package` 和 `--stage-dir` 代替 `--module-dir`。需要检查节点是否启用时，单独用设备树和 `--node`。这两种方式均不探测设备、不应用宿主的 modprobe 规则，也不选择内建驱动。

### 检查已记录的模块请求

从[来宾的模块请求记录](#回放模块请求)中取出不带总线前缀的名称，可以在 GKI 系统模块分区中查询。

```sh
python3 scripts/match_linux_drivers.py --package /images/system_dlkm.img \
  --request-name rtnl-link-can --request-name char-major-108-0
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package /images/system_dlkm.img --package-alias --request-name rtnl-link-can \
  --stage-dir selected > modules.json
```

`requests` 按输入顺序输出。每个 `name` 最多 59 个可打印 ASCII 字节，不能是路径或包含冒号、通配符。来宾 ABI 的限制可能更短。优先匹配同名模块，命中时 `by_name` 为真。`package_matches` 是包内匹配的文件数。第二条命令要求唯一的文件，会核对真实模块名，按别名命中时还会核对模块自身的 `.modinfo`。

查询时只给 `--modules-alias` 只能看到声明的别名。加上 `--module-dir` 可以查询同名文件并查看 `directory_matches`。也可改用 `--module` 直接检查指定文件。查询不会应用宿主配置、加载模块或改变回放结果。带 `pci:` 等总线前缀的设备请求使用 `--modalias`。

### 查询编入内核的驱动

使用同一内核构建的 [`modules.builtin.modinfo`](https://docs.kernel.org/kbuild/kbuild.html#modules-builtin-modinfo)。Kbuild 在每个字段前写入内建模块名。即使没有独立的 `.ko`，也可以按 `--node`、`--modalias` 或 `--request-name` 查询。

```sh
python3 scripts/match_linux_drivers.py --builtin-modinfo /gki/modules.builtin.modinfo \
  --modalias platform:xhci-hcd
python3 scripts/match_linux_drivers.py --package /images/modules.tar \
  --package-builtin 6.12.0-gki/modules.builtin.modinfo --request-name xhci-hcd
```

例如 Android 16 的 GKI 6.12 构建中，`xhci_plat_hcd` 声明了 `platform:xhci-hcd`。第一条命令返回原始别名、规范化名称、`builtin: true` 和声明的 `module_files`、`firmware` 字符串。两个数组都可以为空，重复值按声明顺序只保留一次。请求名称直接命中时优先于请求别名。查询不会打开元数据里声明的路径。

单独指定 `--package-builtin` 时，`--package-root` 下应当只有一份相应索引。包内有多个版本时给出精确的相对路径。查询只读选中的内建索引，不合并 `modules.alias`，也不暂存模块。输入上限为 32 MiB，字段以 NUL 结束。结果说明构建中包含哪些驱动，不能据此确定设备已经绑定。

### 从 Android super 镜像读取 DLKM 分区

先列出[逻辑分区](https://android.googlesource.com/platform/system/core/+/refs/heads/main/fs_mgr/liblp/include/liblp/metadata_format.h)，再按列表中的准确名称选择。列出分区只需 Python 标准库。

```sh
python3 scripts/prepare_linux_modules.py --package super.img --list-partitions
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package super.img --metadata-slot 0 --partition system_dlkm_a \
  --stage-dir gki-modules hci_uart.ko > modules.json
```

第一个 `--partition` 提供目标模块。若厂商模块依赖系统模块，可以在厂商分区之后再加 `--partition system_dlkm_a`。只有首个分区使用 `--package-root`，其余分区从 `lib/modules` 查找依赖。所选分区和其他依赖包合计最多四个来源。脚本通过 `debugfs` 或 `dump.erofs` 只读查询 ext4 或 EROFS，不挂载文件系统。

`--metadata-slot` 选择元数据槽位，默认为 0。仅当元数据标记名称需要槽位后缀时，读取器才会添加后缀。`--backup-metadata` 明确选择备份几何信息及对应的备份表。脚本核验所选几何信息、表头和数据表的 SHA-256，失败时不会自动更换副本或槽位。清单仅描述磁盘内容，不能判定当前启动槽位、合并 OTA 快照或验证 AVB。

支持单设备的原始镜像和 Android sparse v1 稀疏镜像，元数据版本为 10.0 至 10.2。输入与逻辑镜像分别以 64 GiB 为限，每个槽位的元数据上限为 4 MiB，每张表最多 65,536 行，稀疏镜像最多 65,536 个块记录。脚本按逻辑顺序读取线性区段和零填充区段，仅将合计不超过 512 MiB 的所选分区写入私有临时文件。稀疏镜像中声明的 CRC32 仍核验完整的对应范围。多设备、分区缺失、空分区、禁用分区或区段重叠都会在暂存模块前报错。

### 把镜像里的版本信息用于进程仿真

`headers --json` 和 Python 的 `Session.headers` 都能读取 `linux_identity`。查询会交叉检查启动横幅、[初始 UTS 命名空间](https://github.com/torvalds/linux/blob/v6.12/init/version-timestamp.c)和文件架构。内容相同的记录合并，证据缺失或存在冲突时省略结果。主机名和域名在真实系统启动后可能改变。

选择相同架构的来宾后，可以把 `linux_identity.uname` 直接传给 `linux_kernel.uname`。例如，当前会话加载了 arm64 内核，待测库导出了 `check_platform`，可以这样调用。

```python
import json

build = session.headers["linux_identity"]
assert build["machine"] == "aarch64"
options = {"linux_kernel": {"uname": build["uname"]},
           "android": {"entry_symbol": "check_platform", "initialize": False}}
report = session.emulate_process("libcheck.so", "android-aarch64-api28-v1",
                                 json.dumps(options))
```

当版本字符串包含 [Android KMI 代次](https://source.android.com/docs/core/architecture/kernel/gki-versioning)时，查询还会给出分支名和 KMI 版本。例如 `6.6.42-android15-3-example` 对应 `android15-6.6` 和 `6.6-android15-3`。这两个值只描述构建标记，不能证明模块兼容性。GKI 系统调用规则仍由调用者显式选择。

也可以通过脚本把内核镜像中的初始身份和 `CONFIG_HZ` 转成进程参数。先检查内核和用户 ELF 的架构是否一致，再合并已有的观测。x86-64 的 `linux_kernel.page_size` 取 4096，arm64 使用 Image 页大小标志或内嵌的 `CONFIG_ARM64_*K_PAGES`。这两处都未声明页大小时保留原设置。镜像没有内嵌配置时保留原来的频率设置。大端 arm64、配置损坏或观测冲突会报错。用户 ELF 的装载段仍需适应[来宾页大小](process-emulation.md)。

镜像不能给出运行时的 CPU 分配和内存用量。要重放 `getcpu`、`sched_getaffinity`、`sched_setaffinity`、`sysinfo` 和 Bionic 查询，可在基础选项中加入 [`linux_kernel.cpu` 和 `linux_kernel.sysinfo`](process-emulation.md)。Android 的 `sysconf(_SC_CLK_TCK)` 从 `android.auxiliary_vector` 读取用户 ABI 的 `AT_CLKTCK`，与内核的 `CONFIG_HZ` 分开。

```sh
python3 scripts/prepare_linux_process.py --kernel /images/vmlinuz \
  --uts-files guest.elf > options.json
neverd emulate guest.elf --profile=linux-elf64-v1 --options=- < options.json

echo '{"android":{"entry_symbol":"check_platform","initialize":false}}' > base.json
python3 scripts/prepare_linux_process.py --kernel /images/boot.img \
  --options base.json --gki-from-image libcheck.so > options.json
neverd emulate libcheck.so --profile=android-aarch64-api28-v1 \
  --options=- < options.json
```

使用 `--cpu-topology topology.json` 可以同时生成 `linux_kernel.cpu` 和[内核 CPU 文件](https://github.com/torvalds/linux/blob/v6.12/drivers/base/cpu.c)。下例中，内核最多支持 64 个 CPU，可能出现的有 7 个，实际存在 6 个，在线 4 个，任务初始掩码包含 2 个。

```json
{"current":6,"node":1,"nr_cpu_ids":8,"mask_bytes":8,
 "configured":7,"affinity":[2,6],"possible":"0-4,6-7",
 "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0},{"cpu":6,"node":1}],
 "present":"0-3,6-7","online":"0,2-3,6","kernel_max":63}
```

脚本会在 `/sys/devices/system/cpu/` 下生成 `possible`、`present`、`online`、`offline` 和 `kernel_max` 五个带换行符的文件。前三项按编号递增，支持闭区间。`offline` 为可能集合减去在线集合，本例为 `1,4,7`。架构额外报告离线 CPU 时可提供 `total_cpus`。当它大于 `nr_cpu_ids` 时，即使第一段为空，内核也会追加逗号和额外编号范围。

`kernel_max` 为 `CONFIG_NR_CPUS` 减一。镜像缺少该配置且没有明确禁用 SMP 时，必须提供观察值。`configured` 是观测到的配置数量。进程选项中的 `online` 根据在线编号计数。任务亲和性只能包含在线 CPU，并且必须包含 `current`。可选字段 `allowed_cpus` 列出允许改绑的在线 CPU 及其 NUMA 节点。例如用 `sched_setaffinity` 提交单字节掩码 `0x08` 后，目标线程迁移到节点 0 的 CPU 3。`getcpu` 随之更新，系统的 CPU 文件保持不变。脚本会检查基础选项冲突及 sysfs 禁用状态。快照不读取宿主 CPU，也不模拟逐核目录枚举和热插拔。

若内核明确给出 `CONFIG_RSEQ=n`，脚本会自动将 `rseq` 加入 `linux_kernel.unavailable_syscalls`，即使传入无效指针，来宾也先收到 `ENOSYS`。缺少配置时保留未知状态。对已启用的内核，在基础选项中提供[注册区 ABI 与 CPU 观测](process-emulation.md)。工具会检查缺失声明、调试、并发编号和时间片设置是否冲突。GKI 标签和 CPU 快照本身都不能证明调用可用。

`--uts-files` 会在封闭的文件目录中加入 `/proc/sys/kernel/` 下的 `ostype`、`osrelease`、`version`、`hostname`、`domainname`。内容为初始 UTS 值和换行符，只提供静态字节，路径冲突时报错。没有配置证据时，使用此选项表示调用者确认这些路径存在。`--gki-from-image` 显式采用版本串中的 Android 分支标签，进程入口负责检查支持的版本范围。

还可以分别指定两个选项，或与 `--uts-files` 一起使用。若缺少对应证据或明确关闭了 procfs，工具会报错。

- `--proc-version` 使用内核的 [`linux_proc_banner` 格式](https://github.com/torvalds/linux/blob/v6.12/init/version.c)和初始 UTS 记录生成 [`/proc/version`](https://github.com/torvalds/linux/blob/v6.12/fs/proc/version.c)。在 `linux_identity.proc_version` 中也能查看这一行。若包版本后缀仅出现在启动横幅中，则不会加到这一行里。
- `--proc-config` 需要 `CONFIG_IKCONFIG_PROC=y`，将镜像内原始 gzip 数据写入来宾的 [`/proc/config.gz`](https://github.com/torvalds/linux/blob/v6.12/kernel/configs.c)。`headers --kernel-config --json` 包含 `gzip_hex` 和 `gzip_sha256`。工具会比对两次查询的长度和摘要。

```sh
python3 scripts/prepare_linux_process.py --kernel /images/boot.img \
  --options base.json --gki-from-image --uts-files --proc-version \
  --proc-config libcheck.so > options.json
neverd emulate libcheck.so --profile=android-aarch64-api28-v1 --options=- < options.json
```

`--options=-` 从标准输入读取一份完整的 JSON 对象，读到文件结束。这样可以避免超出宿主命令行长度上限。SDK 的输入和元数据大小限制仍然有效。

### 读取指定的设备树属性

Linux ELF 和 Android 原生库可直接读取所选板级文件中的属性。下面从 `vendor_boot` 的第二份设备树中选取两个文件。

```sh
python3 scripts/prepare_linux_process.py --kernel /images/boot.img \
  --options base.json --dtb /images/vendor_boot.img --dtb-index 1 \
  --dt-property /proc/device-tree/model \
  --dt-property /sys/firmware/devicetree/base/compatible libcheck.so > options.json
```

输入可用版本 17、兼容版本 16 的[扁平设备树](https://devicetree-specification.readthedocs.io/en/stable/flattened-format.html)、[拼接的 DTB 或 Android DT 表](https://source.android.com/docs/core/architecture/bootloader/dtb-images)，也可使用 [boot v2](https://source.android.com/docs/core/architecture/bootloader/boot-image-header) 或 [vendor_boot v3/v4](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions) 的 DTB 区域。DT 表 v0/v1 允许多个条目共享完全相同的范围。v1 还支持 zlib 和 gzip。单棵树在解压前后均限 16 MiB，每个容器最多 256 棵。独立 DTB 镜像可在最后一棵树之后补零到下一个块边界，块大小为 512 字节至 64 KiB 之间的 2 的幂。列表中的大小不计这段补零。树之间仍须紧密相连，启动镜像中声明的 DTB 区域仍须精确匹配。多棵树需要显式选择从零开始的 `--dtb-index`。这个索引与内存盘分片无关。

对于独立的 arm64 `Image.gz-dtb`、`Image.lz4-dtb` 或 Android boot v0、v1 的内核字段，第一棵树必须紧跟单个 gzip 成员、单个 LZ4 帧或最后一个旧式 LZ4 块。旧式流允许以一个 32 位零值或精确的小端解压长度结尾。Python 设备树读取器处理两种 LZ4 格式时都需要 `lz4` 包。整个列表必须恰好占满文件或内核字段的剩余部分。工具不跳过填充、第二段压缩流或其他尾随字节，也不会到内存盘中搜索设备树。输入字段和解压后的内核各限 512 MiB。`--list-dtbs` 返回原始文件中的偏移，可将同一路径传给 `--dtb` 并用 `--dtb-index` 选择。

不应用覆盖层时，可以先查看可选索引。

```sh
python3 scripts/linux_device_tree.py /images/Image.gz-dtb --list-dtbs
python3 scripts/linux_device_tree.py /images/vendor_boot.img --list-dtbs
python3 scripts/linux_device_tree.py /images/dtbo.img --list-dtbs
```

`entries` 中的每一行给出从零开始的 `index`、类型 `kind`（`base` 或 `overlay`）、文件绝对偏移 `offset`、存储大小 `size`、压缩方式 `compression` 和解压大小 `decoded_size`。偏移和大小均以字节为单位。覆盖层还列出片段数。[Android DT 表条目](https://source.android.com/docs/core/architecture/dto/partitions)保留 `table_version`、`id`、`rev` 和 `custom`。版本 1 另有 `flags`。共用数据时，`shares_payload_with` 指向最先使用这段数据的条目索引，板型元数据仍按条目记录。

根节点有 `model` 和 `compatible` 时列出字符串。不能表示为相应字符串的原始值使用 `_hex` 后缀，超过 4096 字节的值改用 `_size` 后缀报告大小。列出清单时会检查每个条目，不需要合并工具，也不解析符号或选择板型。

使用[设备树覆盖层](https://source.android.com/docs/core/architecture/dto/multiple)时，将设备树编译器提供的 `fdtoverlay` 放在 `PATH` 中。只有合并覆盖层时需要这个工具。先选基础设备树，再按应用顺序列出覆盖层文件和从零开始的条目索引。下面把 `dtbo.img` 中的第 2 号、第 0 号条目依次应用到 `vendor_boot.img` 中的第 1 号树。

```sh
python3 scripts/linux_device_tree.py /images/vendor_boot.img --dtb-index 1 \
  --dtbo /images/dtbo.img --dtbo-index 2 --dtbo-index 0 \
  --node /soc/sensor@48 --device 0x5a00
```

每个 `--dtbo-index` 属于前一个 `--dtbo` 或 `--dtbo-image`，重复相应选项可切换文件。只有单条目文件可以省略索引。`match_linux_drivers.py`、`prepare_linux_modules.py`、`prepare_linux_kernel.py` 和 `prepare_linux_process.py` 都支持相同的覆盖层参数。三个准备脚本通过 `--dtb` 指定基础镜像。驱动匹配、节点绑定和属性提取都使用合并后的树。工具不会根据硬件编号推断板型或自动选择覆盖层。

从本地 Android ZIP 或全量 OTA 读取时，用 `--dtb-image` 指定镜像的完整名称。`--dtbo-image` 从同一个包中选择覆盖层，可以和本地 `--dtbo` 文件按命令行顺序混用。名称以 `--list-images` 的输出为准。`--list-dtbs` 中的偏移量相对于所选镜像。

```sh
python3 scripts/linux_device_tree.py /images/ota.zip \
  --dtb-image payload.bin/dtbo.img --list-dtbs
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package /images/ota.zip --image payload.bin/vendor_boot.img --ramdisk-index 0 \
  --kernel-image payload.bin/boot.img --dtb-image payload.bin/vendor_boot.img \
  --dtb-index 1 --dtbo-image payload.bin/dtbo.img --dtbo-index 2 \
  --node /soc/sensor@48 --modules-alias modules.alias --stage-dir selected
```

选择模块时，通过 `--package` 指定归档，配合 `--image` 和 `--dtb-image` 使用，省略 `--dtb`。同时作为模块和设备树来源的 `vendor_boot.img` 只提取一次，大小也只计一次。可提供匹配的本地 `modules.alias`，或通过 `--package-alias` 使用模块树中的索引。其他命令如果只从包里取设备树，在基础设备树文件的位置传入归档路径。

为模块或进程准备环境时，可以把归档路径传给 `--kernel`，用 `--kernel-image` 指定内核镜像。给出 `--dtb-image` 并省略 `--dtb` 时，从同一份归档读取内核、设备树和包内覆盖层，合计上限 1 GiB。模块或用户程序仍从本地文件读取。

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel /images/ota.zip --kernel-image payload.bin/boot.img \
  --dtb-image payload.bin/vendor_boot.img --dtb-index 1 \
  --dtbo-image payload.bin/dtbo.img --dtbo-index 2 \
  --node /soc/sensor@48 --device 0x5a00 /modules/sensor.ko
python3 scripts/prepare_linux_process.py --neverd build/bin/neverd \
  --kernel /images/ota.zip --kernel-image payload.bin/boot.img \
  --dtb-image payload.bin/vendor_boot.img --dtb-index 1 \
  --dt-property /proc/device-tree/model /bin/guest
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --edge-cases --kernel-image payload.bin/boot.img /images/ota.zip
```

`verify_linux_kernel.py` 对每个输入归档使用相同的镜像名称。输出的 `image` 是归档路径，`kernel_image` 是选中的名称，`sha256` 按所选镜像的完整字节计算。准备和验证结束后会清理临时文件。如果需要在模块目录中保留内核，使用 `prepare_linux_modules.py` 和 `--stage-dir`。

每份输入都要通过 FDT 检查。覆盖层至少包含一个指定目标的片段。最多选择 256 个覆盖层，解压后合计不超过 64 MiB。合并结果必须是 16 MiB 以内的完整设备树。目标缺失、输出格式有误或合并工具失败时停止准备。传给 [`fdtoverlay`](https://github.com/dgibson/dtc/blob/v1.7.2/fdtoverlay.c) 的文件均为临时副本。

`--dt-property` 每次只加入一个明确的文件路径。按程序打开的 [Linux 设备树路径](https://github.com/torvalds/linux/blob/v6.12/Documentation/ABI/testing/sysfs-firmware-ofw) 指定。仅读取属性原始字节，保留大端数值、字符串列表中的 NUL 和空属性。未重建 procfs 符号链接或完整的 sysfs 目录。`security-` 前缀、缺失的属性、路径冲突和已明确禁用的接口都会报错。若启动加载器会修改属性，请提供修改后的树。文件内容不用于推断 CPU 数量或授予设备访问权。

## 调用真实内核函数

构建时开启 `NEVERD_ENABLE_CPU_EMULATION=ON`。下面用临时目录演示带有 `int_sqrt` 的镜像。先把 `image` 改为目标的绝对路径。示例只向来宾传入一个无符号整数，预期 `inspect` 返回的 `result.environment_report.return_value` 为 `0x2A`，即 1764 的整数平方根 42。

```sh
work=$(mktemp -d)
cat >"$work/modules.json" <<'JSON'
{"modules":[{"id":"core","image":"/images/Image"}]}
JSON
cat >"$work/execution.json" <<'JSON'
{
  "environment":{
    "kind":"linux-kernel","module_id":"core","cpu":{"backend":"unicorn"},
    "symbol":"int_sqrt","arguments":[1764]
  },
  "run":{"limits":{"instructions":100000,"events":10000}}
}
JSON
python3 - "$work" <<'PY'
import json, pathlib, subprocess, sys

root = pathlib.Path(sys.argv[1])
cmd = ["neverd", "execution", str(root / "execution.json"),
       "--modules=" + str(root / "modules.json")]
with subprocess.Popen(cmd, text=True, stdin=subprocess.PIPE,
                      stdout=subprocess.PIPE) as cli:
    print(cli.stdout.readline().strip())
    for op in ("run", "inspect", "quit"):
        print(json.dumps({"id": op, "op": op}), file=cli.stdin, flush=True)
        reply = json.loads(cli.stdout.readline())
        if reply.get("id") != op or not reply.get("ok"):
            raise RuntimeError(reply)
        print(json.dumps(reply["result"], indent=2))
PY
```

启动后先读取 `created`，再逐条发送命令并等待对应回复。`run` 在独立线程中执行，提前关闭输入或发送 `quit` 会请求暂停。

内核函数可以通过名称 `symbol` 或链接镜像中的绝对地址 `entry` 选择。地址建议写成十六进制字符串。省略两者只准备映射，不调用启动入口。也可以在 `run` 中加入 `"pause_stages":["loaded"]`，先用 `lookup` 取得地址，再按[运行时模块接口](runtime-modules.md)发送 `invoke`。i386、x86-64 和 arm64 分别使用 `linux_kernel_i386`、`sysv_amd64` 和 `aapcs64`，可传入缓冲区并读取返回后的内容。i386 需要全部参数走栈时使用 `linux_kernel_i386_cdecl`。

对 arm64 原始 Image，静态分析保留输入坐标。执行时优先采用镜像内能确认的链接基址。缺少这项证据且基址为零时，来宾映射从 `0x40000000` 开始，避开 CPU 的异常向量和入口页。发生平移时，报告同时给出 `analysis_base` 和 `base`。将静态地址换算为来宾地址的公式是 `base + (静态地址 - analysis_base)`。初始 `entry` 若未指向来宾可执行代码，也可使用静态地址。嵌套调用请使用 `lookup` 返回的来宾地址。

能从镜像验证 RELA 范围和链接基址时，执行会话会在独立的来宾副本中应用 `R_AARCH64_RELATIVE`。只保留文本符号的镜像可通过 `__relocate_kernel` 的地址对和 kallsyms 基址字段交叉验证。当 kallsyms 保存相对当前位置的偏移且没有基址指针时，重定位目标和非零加数必须能确定唯一对齐基址，且至少两个不同的指针值要与已恢复的代码标签相符。按原始链接基址执行时，零加数对应空指针，RELR 的原位加数不需要调整。报告中的 `relocations` 计入显式相对重定位。记录重叠、目标越界或已有数据冲突时，映射失败。同页的指针槽不可作为函数入口。设备和任务等启动状态仍需单独建模。

对于使用字面量的旧版启动循环，`kimage_vaddr` 槽的值必须等于[扣除代码偏移后的链接起点](https://github.com/torvalds/linux/blob/v4.9/arch/arm64/kernel/head.S)。每个 64 位 CRC 槽必须与单独核实的导出版本一致。非对齐的 8 字节写入必须完整落在同一个有文件内容的数据对象及同一个可写映射内。旧版裸 Image 可能在页目录之前结束。执行器按已验证的[启动内存范围](https://github.com/torvalds/linux/blob/v4.9/Documentation/arm64/booting.txt)补齐尾部零页。这些页计入访客内存上限，不可执行。

### 调用 i386 内核函数

选择小端 i386 内核、支持的启动镜像或 ELF32 模块。CPU 使用 `x86` 架构、`software-cpu-v1`、4 KiB 页和 Unicorn。如需在调用函数前检查已映射的镜像，可在 `run` 中加入 `"pause_stages":["loaded"]`。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "int_sqrt", "arguments": [1764]
  },
  "run": {"limits": {"instructions": 100000}}
}
```

把 `core` 指向 `NeverDLinuxKernelFixtures` 生成的 `I386-linked-O2.elf`，预期返回 42。下面的命令可在仓库根目录运行，另检查 19 个整数平方根边界值。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --decompile --edge-cases --ticks \
  build/unittests/emulation/kernel-fixtures/I386-linked-O2.elf
```

嵌套调用普通 i386 函数时指定 `linux_kernel_i386`。普通参数和默认返回值各占一个无符号 32 位字。负数使用相应的位模式。[Linux i386 的编译选项](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Makefile#L108-L126)使用 [regparm(3)](https://gcc.gnu.org/onlinedocs/gcc-14.3.0/gcc/x86-Function-Attributes.html)。前三个字依次放在 EAX、EDX、ECX。栈上参数紧跟在返回地址之后，按 4 字节对齐。

在环境或 `invoke` 的参数列表中用 `{"u64":"0x8000000000000005"}` 声明 64 位整数。即使数值较小，也要按函数签名声明宽度。低字在前，高字在后。如果只剩 ECX 可用，[整个双字都会放在栈上](https://github.com/llvm/llvm-project/blob/release/21.x/clang/lib/CodeGen/Targets/X86.cpp#L581-L610)，后续参数也都在栈上。空出的 ECX 槽计入 64 个字的上限。默认只读取 EAX，设置 `"return_u64":true` 可合并 EDX 和 EAX。`init_module` 固定返回有符号 32 位状态。x86-64 和 arm64 上的 `u64` 只占一个字，返回值本身就是 64 位。

调用 i386 的 [asmlinkage](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/linkage.h#L18) 函数或[可变参数函数](https://gcc.gnu.org/onlinedocs/gcc-14.3.0/gcc/x86-Function-Attributes.html)时，选择 `linux_kernel_i386_cdecl`。第一个字位于 ESP + 4。每个 `u64` 连续占两个栈槽，低字在前。可变参数需按整数提升后的宽度传入，不支持聚合类型和浮点参数。此设置只作用于指定的入口，函数内调用的内核助手仍按各自的约定传参。

将 `I386-services-O2.ko` 绑定为 `core`。下例中的 `stack_sum` 调用 `strlen` 后返回 `0x123456798765432C`。`entry_abi` 仅用于明确指定符号或镜像地址的 i386 调用，不用于模块初始化。嵌套调用需在 `invoke` 自己的参数中填写 `"abi":"linux_kernel_i386_cdecl"`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "stack_sum",
    "entry_abi": "linux_kernel_i386_cdecl",
    "arguments": [1, 2, {"u64": "0x1234567887654321"}, 4],
    "return_u64": true
  }
}
```

以下示例使用默认的 regparm(3) 约定，把 `I386-linked-O2.elf` 绑定为 `core`。前两个单字参数占用 EAX 和 EDX，第三个双字参数及最后一个单字参数放在栈上，预期 `return_value` 为 `"0x9234567900000002"`。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "spill_pair", "return_u64": true,
    "arguments": ["0x12345678", "0xffffffff", {"u64": "0x8000000000000005"}, 2]
  }
}
```

模块链接支持 `R_386_32`、`R_386_PC32` 和 `R_386_PLT32`。按 [Linux 模块加载器](https://github.com/torvalds/linux/blob/v6.12/arch/x86/kernel/module.c#L52-L67)的方式，把符号地址加到字段原值上，PC 相对字段再减去重定位位置，写回低 32 位。独立模块支持函数入口与返回、寄存器跳板、`memcpy`、`memcmp` 等内存和字符串操作，以及固定签名的堆分配函数。请为 `__kmalloc`、`kfree`、`kmemdup`、`kmemdup_nul`、`kstrdup` 等配置私有 `heap`。i386 的 `kmalloc_caches` 每个槽位保存 4 字节来宾指针。来宾调用 `printk`、`_printk`、`sprintf`、`snprintf`、`scnprintf`、`alloc_workqueue`、`alloc_workqueue_noprof` 或 [`__request_module`](#回放模块请求) 时，变参助手从[栈上读取全部参数](https://gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/x86-Function-Attributes.html)，包括固定前缀。`long`、`size_t`、`ptrdiff_t` 各占一个 32 位字，`long long` 占连续两个字，低字在前。驱动注册支持[下表列出的总线接口](#重放驱动注册和卸载)、[文本搜索算法](#注册文本搜索算法)和[网络设备通知器](#注册网络设备通知器)。偏移须取自对应的 32 位模块。

i386 按来宾字长支持总线和 ACPI 注册、总线通知器、同步固件请求、DMI、私有 slab 缓存、[工作队列和块设备主设备号](#跟踪工作队列和块设备主设备号)、qspinlock 和排队读写锁（含 IRQ 变体）、等待队列、完成量、内联 IDA，以及清理空的 IDR 和 XArray。启动策略可声明 USB 和固件驱动开关、空的 PCI、ACPI 和网络设备清单、32 位 DRM 掩码、禁用 debugfs、无需重新调度，以及空闲的外部队列。64 位结构布局和用户进程适配器不适用于 i386。

### 用 Python 调用内核函数

在仓库中运行时设置 `PYTHONPATH=pluginsdk/python`。示例使用已启用 CPU 仿真的库和导出 `int_sqrt` 的内核镜像。把库和镜像路径换成本机文件。

```python
import ctypes
from pathlib import Path
from neverd_plugin import Execution
from neverd_plugin.ffi import HostAPI

host = HostAPI(ctypes.CDLL(str(Path("build/bin/libneverd.so").resolve())))
modules = {"modules": [{"id": "core", "image": str(Path("Image").resolve())}]}
config = {"environment": {"kind": "linux-kernel", "module_id": "core",
                          "cpu": {"backend": "unicorn"},
                          "symbol": "int_sqrt", "arguments": [1764]}}
with Execution(config, modules=modules, host=host) as guest:
    event = guest.command("run")
    assert event["state"] == "completed", event
    result = guest.command("inspect")["environment_report"]
    assert int(result["return_value"], 16) == 42
```

`modules` 也可以传清单文件的路径。`command` 返回执行协议中的 `result` 对象，命令被拒绝时抛出 `NeverDError`。离开 `with` 时会释放执行句柄。

### 初始化来宾结构体中的指针

Linux 的空链表要求 `list_head` 的 `next` 和 `prev` 都指向表头自身。要调用第一个参数为空链表指针的 x86-64 或 arm64 函数，在 `invoke` 的入口和 ABI 之外加入以下字段。

```json
{
  "arguments": [{"buffer": 0}],
  "buffers": [
    {"size": 16, "pointers": [
      {"at": 0, "buffer": 0},
      {"at": 8, "buffer": 0}
    ]}
  ]
}
```

i386 的表头占 8 字节，两个 `at` 分别为 0 和 4。若表头位于 64 位结构的偏移 24 处，缓冲区至少需要 40 字节。把两个 `at` 改为 24 和 32，两个目标 `offset` 都设为 24，参数仍可指向结构起点。

`at` 是当前缓冲区内写入指针的位置。`buffer` 指定目标缓冲区的编号，`offset` 是目标缓冲区内的字节偏移，默认为 0。可以指向自己、其他缓冲区或末尾后一字节。运行时先复制输入并补零，再写入来宾指针。写入字段必须完整落在缓冲区内，彼此不能重叠。一次调用最多写入 4,096 个指针。每次调用都应重新指定这些字段，不能沿用上次返回的来宾地址。

在 `invoke` 之后、`run` 之前发送 `inspect`，可从 `invocation.buffer_addresses` 按请求顺序取得每个缓冲区的来宾地址，包括 `capture` 为 `false` 的缓冲区。例如，对上例的第一个地址执行 `read`，可在来宾运行前核对两条已初始化的链表指针。这些地址只在本次调用中有效。使用 `ExecutionRunSnapshot` 的 C++ 调用方需要重新编译。

## 组合内核和模块

[英文指南](../linux-kernel.md)给出了随仓库一起构建的双架构三文件示例。运行真实模块前，先把主模块、内核和依赖都列入 `modules.json`。只执行链接检查时，可以把上例中的 `environment` 换成下面的对象，并在清单里配置三个对应的 ID。

```json
{
  "kind":"linux-kernel","cpu":{"backend":"unicorn"},
  "module_id":"demo","kernel_id":"core","dependency_ids":["transport"]
}
```

- `module_id` 是唯一主目标。主目标为模块时，`kernel_id` 可选，`dependency_ids` 最多可列出 64 个同架构的前置模块，顺序从最底层依赖开始。NeverD 不搜索宿主的模块目录，默认只映射依赖。可[显式运行选定依赖](#运行选定的依赖模块)。
- 也可以把 `dependency_ids` 换成 `"resolve_dependencies":true`，按 [.modinfo 依赖声明](https://github.com/torvalds/linux/blob/v6.12/scripts/mod/modpost.c)自动排序。把依赖名中的连字符换成下划线作为清单 ID。例如，主模块的 `depends=guest-consumer` 对应 ID `guest_consumer`，文件自己声明的名称也要吻合。主目标 ID 可以保持不变。
- 自动模式要求每个模块都有唯一的 `name` 和 `depends` 声明。`depends=` 表示没有前置模块。共享依赖只映射一次，未引用的延迟加载文件保持关闭。遇到缺失、冲突、循环或超过 64 个依赖时，加载在映射前失败。报告内的 `dependency_source` 为 `modinfo`，`dependencies` 列出最终顺序。若模块记录不全或 ID 不同，请用手工顺序。
- 在 GCC 构建的模块中，`__patchable_function_entries` 的 `sh_addr` 可能落入 `.text`。静态分析和来宾执行都会为模块中需要装载的节分别分配地址。符号映射到来宾内存时保留其在所属节内的偏移。
- 只有已声明且排在前面的提供方可解析导入。装载器校验重定位字段、指令形式、范围、重叠和导出表。它按可用 CRC 对照 `__versions` 或扩展版本表，`checked_versions` 只统计实际比对次数。模块签名、许可证、命名空间及 vermagic 的兼容性仍需另行确认。
- 要运行主模块的初始化函数，加入 `"symbol":"init_module"`。可选的 `"cleanup":true` 仅适用于无参数的初始化调用，且只在其有符号 32 位返回值为零时调用 `cleanup_module`。
- 未提供来源或声明的数据引用会阻止链接。未解析的直接调用保留带名字的入口，实际到达时按支持范围处理。已解析的导入执行提供方的来宾代码。单独运行模块时可用的服务包括内存、字符串、显式单调时钟、堆分配和有限格式的日志输出。具体名称及边界见[服务清单](../linux-kernel.md#standalone-module-helpers)。
- 旧版 arm64 EFI 内核可将代码和数据放进同一个可写可执行的 PE `.text` 节。启动分支通常指向节起点。旧版可重定位 EFI 和裸 Image 若有已核实的早期重定位循环，也可以直接跳到 `_sinittext`，此时 `_stext` 必须与首个常驻代码页相符。两种布局都要核对只读区、`_sinittext`、`_einittext` 和[可写数据起始处的初始线程联合体](https://github.com/torvalds/linux/blob/v3.18/include/asm-generic/vmlinux.lds.h)。常驻及初始化代码页可读可执行，可写数据与 BSS 页可读写，其余页只读。若初始化代码只占末页的一部分，只能在实际代码范围内选择调用入口。缺少边界依据或边界互相冲突时拒绝该混合节。
- CPU 按 4 KiB 映射内存。可以调用以更大页编译的小端 arm64 Image 中的函数。直接调用或以 Image 为模块提供内核符号时，执行报告会用十六进制字段 `kernel_page_size` 给出镜像明确声明的内核页大小。此模型不模拟内核 MMU 和页表遍历，也不执行大端 Image。
- 来宾内存默认 128 MiB，最多 512 MiB，含栈、辅助入口和可选的私有堆。单个模块最多允许 4,096 个导入和 1,048,576 处重定位。执行报告列出镜像标识、映射范围、已绑定符号数、版本比对数、服务调用和返回值。

部分 x86-64 内核把 `.data..percpu` 放在虚拟地址从零开始的独立装载段中。如果其余装载段的虚拟地址与物理地址之差一致，NeverD 会把初始数据复制到内核映射中对应的空闲页，并让 GS 指向来宾副本。模块重定位保留节内偏移，执行会话按数据符号查询时返回来宾地址。例如，GS 加偏移 64 和读取 `per_cpu_base + 64` 访问同一份数据。报告中的 `per_cpu_base` 和 `per_cpu_size` 描述这块区域。每个会话从镜像初值开始，不模拟任务调度和 CPU 迁移。

若单独调用 i386、x86-64 或 arm64 模块且没有 `kernel_id`，可在 `environment` 中传入 `"per_cpu":{"size":4096,"bytes_hex":"000000000000000029"}`。[i386 的 FS 和 x86-64 的 GS](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/percpu.h#L4-L9) 或 arm64 的 `TPIDR_EL1` 指向来宾私有内存的起点，偏移 8 处的字节初始值为 41。大小按 4 KiB 整页指定，最大 1 MiB，前缀之后清零。嵌套调用能看到已有写入。报告给出 `per_cpu_base`、`per_cpu_size`，`per_cpu_source` 为 `declared`。按名称导入变量时，在 `import_data` 中声明其范围。关联内核时沿用内核模板。

[arm64 的 `memset`](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/lib/memset.S#L126-L196) 在大块清零时可能采用 `DC ZVA`。受检内核态通过 `DCZID_EL0` 报告 64 字节的块。该指令清零可写来宾内存中包含目标地址的整个对齐块。权限故障保留原始地址，观察器取消写入时整块保持原值。受检用户态报告禁止使用此指令。

### arm64 当前任务和影子调用栈

部分内核函数通过 `MRS Xt, SP_EL0` 取得当前任务，再读取栈保护值等字段。按实际需要将以下字段加入 `environment`。

```json
{
  "current_task": {"size": 16384, "bytes_hex": "000000000000000029"},
  "shadow_call_stack": true
}
```

`current_task` 提供可读写、不可执行的来宾内存，按 4 KiB 整页分配，最大 64 KiB。可选的 `bytes_hex` 从首字节开始初始化，余下字节清零。上例在偏移 8 存放整数 41。请按目标内核的实际结构选择数据，NeverD 不会推断任务字段。嵌套调用共享同一份数据。报告给出 `current_task_base` 和 `current_task_size`。未提供该区域时，读取 `SP_EL0` 会停止执行。写入这个系统寄存器仍不受支持。

有内核 BTF 时，可以直接为 arm64 镜像准备当前任务。

```bash
python3 scripts/prepare_linux_kernel.py --kernel Image --image-only \
  --current-task --module-id core > kernel-execution.json
```

`--image-only` 表示 `core` 指向内核本身。准备独立模块时，将 `--image-only` 换为模块路径，填写模块的目录 ID。脚本将 `sizeof(struct task_struct)` 向上取整到 4 KiB 的倍数，在实际的 `thread_info.preempt_count` 联合体偏移写入 [`PREEMPT_ENABLED`](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/preempt.h)。全零的任务块可能在释放自旋锁时请求重新调度。`--options` 已提供的前缀若覆盖此字段，重合的字节必须相符。其他任务字段仍需自行提供。缺少 BTF 或布局不符时脚本会报错。

arm64 还可以用 `environment.per_cpu_offset` 指定来宾 `TPIDR_EL1` 的初始值。该字段和 `per_cpu` 互斥。初始值默认零，表示直接使用已链接的每 CPU 符号地址。`"0xfffffffffffffff8"` 表示向前偏移 8 字节。这个设置不分配内存。来宾可以读写该寄存器，嵌套调用返回时恢复调用者的值。报告中的 `initial_per_cpu_offset` 记录初始值。使用 `TPIDR_EL2` 的路径不在此 EL1 模型内。可参照 [Linux 每 CPU 变量访问实现](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/percpu.h)。

`shadow_call_stack` 可独立启用。主调函数和嵌套调用分别使用一页带有两侧保护页的影子栈，X18 在返回时必须恢复到各自的起点。报告给出 `shadow_stack_base`、`invocation_shadow_stack_base` 和 `shadow_stack_size`。这些内存均计入 `memory_limit`。若目标代码把 X18 当作临时寄存器，请保持此项关闭。

### 保存与恢复中断掩码

将 `NeverDLinuxKernelFixtures` 生成的 `I386-irq-O2.ko`、`X64-irq-O2.ko` 或 `AArch64-irq-O2.ko` 绑定为 `demo`。来宾先保存中断掩码，再依次屏蔽、开启中断并恢复原值。每一步都符合预期时，函数返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_irq_masks"
  },
  "run": {
    "limits": {"instructions": 10000}
  }
}
```

i386 和 x86-64 的受检 CPU 用无前缀的 `CLI` 和 `STI` 更新[来宾 IF 位](https://github.com/torvalds/linux/blob/v6.12/arch/x86/include/asm/irqflags.h#L53-L70)。受检 arm64 EL1 支持 [Linux 用于操作 DAIF 的指令](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/include/asm/irqflags.h)，包括 `MRS`、`MSR`、`DAIFSet` 和 `DAIFClr`。四个 DAIF 掩码初始均置位。[受检 CPU](cpu-execution.md) 按来宾上下文保存掩码，不投递异步中断，也不模拟中断控制器。用户态配置拒绝这些特权形式。

### 解析挂载选项

把 `I386-tokens-O2.ko`、`X64-tokens-O2.ko` 或 `AArch64-tokens-O2.ko` 加载为 `demo`。
模块解析 `file:0x2a:077`，检查名称截断、字符串复制和数值边界，再检查部分匹配失败时的默认分支。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_tokens",
    "arguments": [1],
    "heap": {"size": 8192, "fill": 165},
    "match_number": "stack"
  }
}
```

预期 `return_value` 为 `0x2A`，`kernel_calls.match_token` 为 `0x3`，`heap.live` 为 `0x0`。
参数表示测试模块预期的临时存储方式。要验证旧版本，将参数改为 `0`，把 `match_number` 改为 `"heap"`。
在这份配置上把 `symbol` 改成 `guest_token_no_memory` 并去掉 `arguments`，可验证耗尽来宾堆时
`match_int` 返回 `-ENOMEM` 且不改写输出。

[词法单元表](https://github.com/torvalds/linux/blob/v6.12/include/linux/parser.h)的每条记录含一个 `int`
和一个自然对齐的来宾指针。空指针表示默认项。最多检查 4,096 项，每个模式最多 4,096 字节。
支持字面量、`%%`、可指定十进制宽度的 `%s`，以及 `%d`、`%u`、`%o`、`%x`。
最多三个 `substring_t` 分别记录子串起点和末尾后一字节的来宾地址。
匹配失败前写入的字段会保留，直到后续候选项再次写到相同字段。

数值转换在 `match_number` 和 `gki` 中选一个。GKI 5.10、5.15 和 6.1 的配置使用
[临时堆分配](https://github.com/torvalds/linux/blob/v5.15/lib/parser.c)，6.6、6.12 和 6.18 使用
[24 字节缓冲区](https://github.com/torvalds/linux/blob/v6.12/lib/parser.c)，子串达到 24 字节即返回 `-ERANGE`。
厂商内核应按实际实现选择。`match_int`、`match_octal` 和 `match_hex` 先按来宾 `long` 读取带符号前缀，
再检查 `int` 范围。`match_uint` 按十进制、`match_u64` 按自动进制做严格转换。`match_strdup` 始终需要来宾堆。

### 读取驱动数值参数

把 `I386-numbers-O2.ko`、`X64-numbers-O2.ko` 或 `AArch64-numbers-O2.ko` 加载为 `demo`。
模块从用户缓冲区读取十六进制数、有符号数和布尔值，还会尝试一次跨越缓冲区末尾的读取。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_user_numbers",
    "arguments": ["0x68000000", 4096],
    "user_buffer": {"size": 4096, "bytes_hex": "307831660a006f6e002d3132380a00456e"},
    "kstrtobool": "enable-disable"
  }
}
```

执行后 `return_value` 为 `0x2A`。`kernel_calls.kstrtobool_from_user` 为 `0x2`。
`user_buffer` 累计从用户区读取 `0x18` 字节，补零 1 字节，出现 1 次复制故障。
[内核用户区转换函数](https://github.com/torvalds/linux/blob/v6.18/lib/kstrtox.c)解析布尔值最多复制 3 字节，
解析整数最多复制目标位数加 2 字节。如果复制不完整，即使已读到 NUL，也会先返回 `-EFAULT`。
格式错误或溢出时保留原输出。用户区版本的 `kstrtoul_from_user` 和 `kstrtol_from_user` 没有前导下划线。
`long` 在 i386 上占 4 字节，在 x86-64 和 arm64 上占 8 字节。i386 通过 `kstrtobool` 字段选择扩展布尔前缀。

若要测试内核字符串，把 `symbol` 改成 `guest_prefix`，去掉 `arguments`、`user_buffer` 和 `kstrtobool`。
返回值仍为 `0x2A`，`memparse` 调用 3 次。`simple_strtol`、`simple_strtoul`、`simple_strtoll` 和
`simple_strtoull` 读取数值前缀，可回写剩余内容的起始来宾地址。
[`memparse`](https://github.com/torvalds/linux/blob/v6.18/lib/cmdline.c) 自动判断进制，
可再读取一个不区分大小写的 `K`、`M`、`G`、`T`、`P` 或 `E`，每升一级多乘 1024。
运算按 64 位回绕，返回宽度遵循来宾 ABI，可用于核对带单位或换行符的 zram 容量输入。

### 按格式读取驱动输入

将 `I386-scan-O2.ko`、`X64-scan-O2.ko` 或 `AArch64-scan-O2.ko` 作为模块 `demo`。执行 `run` 后，`return_value` 为 `0x2A`、`kernel_calls.sscanf` 为 `0x4`。第一次调用在两种 64 位架构上同时用寄存器和栈传递参数。i386 上连前两个固定参数也从栈传入。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_scan"
  }
}
```

[内核 `sscanf`](https://github.com/torvalds/linux/blob/v6.18/lib/vsprintf.c#L3250-L3527) 从来宾内存读取以零字节结尾的字符串，格式最多 4096 字节，最多 62 个输出指针。支持十进制、八进制、十六进制、自动进制整数，`hh`、`h`、`l`、`ll`、`L` 和 `z` 长度修饰符，以及字符、字符串、百分号、抑制赋值和 `%n`。方括号字符集必须写宽度，连字符按字面处理，`%3[a-z]` 只接受 `a`、`-` 和 `z`。有符号整数允许以 `-` 开头，起始的 `+` 不匹配。`%n` 把已读取的字节数写入 `int`，不增加返回值。

输入不匹配时保留之前已解析的字段。例如调用 `guest_scan_bad` 并设置 `"arguments":[2]`，返回值为 1，`scan_first` 中为 31。目标不可写或多个输出相互重叠时，执行在本次调用写入任何结果前停止。

### 解析驱动字符串

独立模块按 [Linux 字节串规则](https://github.com/torvalds/linux/blob/v6.12/lib/string.c)和[内核字符表](https://github.com/torvalds/linux/blob/v6.12/lib/ctype.c)处理来宾内存。`strcasecmp` 和 `strncasecmp` 不依赖宿主语言环境。查找在页末命中时无需读取下一页。仍需读取而下一页不可访问时，本次调用会停止。

- [`bcmp`](https://github.com/torvalds/linux/blob/v6.12/lib/string.c#L646-L660) 在指定长度内逐字节比较，遇到首个差异即停止，零字节也参与比较。返回零表示相等，需要根据符号判断顺序时请用 `memcmp`。两者都按每对两个字节计入传输量，包含首个不相等的字节对。
- `strchr`、`strrchr`、`strnchr` 返回来宾中的字符地址，`strchrnul` 未命中时返回终止符地址。`memchr_inv` 找第一个不同的字节。`memscan` 未命中时返回区间末尾之后的地址。调用 `strrchr(s, 0)` 时，[arm64](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/lib/strrchr.S) 返回空指针，x86-64 返回终止符地址。
- GKI 5.10 的 `memscan` 将每个字节与整个 32 位 `int` 比较。5.15 起只比较低 8 位。如果两者结果不同，需要显式指定 `environment.gki`。长度为零时都返回起始地址。
- `strstr` 在第一个零字节处停止。`strnstr` 搜索给定长度内的字节，可以匹配中间零字节之后的内容。
- `strpbrk`、`strspn`、`strcspn` 用字符集合查找。`strsep` 接收来宾指针的地址，在分隔符处写零，更新游标，并保留空字段。最后一个字段取出后游标为空。`skip_spaces` 跳过前导空白，[`strim`](https://github.com/torvalds/linux/blob/v6.12/lib/string_helpers.c) 原地截去尾部空白，返回正文起点。
- [位图计数](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L305-L335)支持 `__bitmap_weight`、`__bitmap_weight_and` 和 `__bitmap_weight_andnot`，分别统计原位图、交集和差集的置位数。位数参数为 32 位无符号数，为零时不读内存。每份输入须覆盖完整的来宾字，i386 每字 4 字节，x86-64 和 arm64 每字 8 字节。最后一个字中未使用的高位不计入结果。
- [位图查找](https://github.com/torvalds/linux/blob/v6.12/lib/find_bit.c#L93-L200)使用来宾 `unsigned long` 位数。首位和下一位查找未命中时返回位数。起点参与搜索，起点达到或超过上限时跳过读取。每个输入按完整来宾字计费，读到命中字或末字为止。命中后不要求下一页已映射。`_find_next_bit` 和部分按序号查找的未命中结果需要[选择位图查找 ABI](#选择位图查找-abi)。
- [位图运算](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L215-L275)使用 32 位无符号位数。`__bitmap_and` 和 `__bitmap_andnot` 清除末字中的填充位，并返回结果是否非空。`__bitmap_or`、`__bitmap_xor`、`__bitmap_complement` 和 `__bitmap_replace` 写入完整机器字，包含填充位。`__bitmap_replace` 的掩码位为 1 时选用新值。目标可以与任一输入同址，不支持起址不同的部分重叠。写入前检查完整区间和字节预算。
- [位图比较](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L33-L65)包括 `__bitmap_equal`、`__bitmap_or_equal`、`__bitmap_subset` 和 `__bitmap_intersects`。比较忽略填充位，每个输入只计到足以判定结果的机器字为止。零位时不读写内存，两图相等，子集判断成立，交集为空。
- [`__bitmap_set` 和 `__bitmap_clear`](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L340-L399)接收 32 位无符号起点和有符号长度，保留区间外的位，长度为零时跳过读写。长度为负、位下标超过 `UINT32_MAX`、地址溢出、涉及的字不可读写或预算不足时，均在修改前停止。读取和写回分别计费。
- [`strlcpy`](https://github.com/torvalds/linux/blob/v6.1/lib/string.c#L127-L137) 返回完整源串长度，容量为零时仍读源串。[`strlcat`](https://github.com/torvalds/linux/blob/v6.1/lib/string.c#L302-L318) 返回原目标串和源串的长度之和，目标串在容量内没有终止符时停止执行。容量非零时会为终止符保留一个字节，不填充剩余空间。源和目标重叠时在写入前停止执行。
- `strcpy` 复制到终止符。`strncpy` 在源串较短时补零，达到长度时不额外写终止符。[`kstrndup` 和 `kmemdup_nul`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c) 使用来宾堆，末尾都补一个零字节。前者复制限定长度的字符串，后者保留指定范围内的所有字节。
- `__memcpy`、`__memmove` 和 `__memset` 与同名无前缀接口使用相同规则，调用计数按实际导入名记录。仅移动操作允许源和目标重叠。

### 驱动属性缓冲区

独立 arm64 模块调用 `sysfs_emit` 或 `sysfs_emit_at` 时，在 `environment` 里按模块的实际编译配置指定 `kernel_page_size`，可选 4096、16384、65536。x86-64 固定为 4096。内核镜像已有的页大小声明会用于相应报告。此值不改变 CPU 后端的映射单位。

缓冲区需按内核页对齐，`sysfs_emit_at` 的偏移必须位于该页内。空指针、未对齐地址或越界偏移返回零。成功时写入带结束符的字符串，返回实际写入的正文长度。格式化预算仍为 4096 字节。`sysfs_streq` 允许任意一侧在末尾多一个换行。调用不会注册真实的 sysfs 目录。

### 写入 seq_file 记录

驱动可向来宾内存中的 `struct seq_file` 追加输出。将 `I386-seq-O2.ko`、`X64-seq-O2.ko` 或 `AArch64-seq-O2.ko` 绑定为 `demo`。下例校验记录、溢出标记和两个字符串入口，成功时返回零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_seq"
  }
}
```

[结构的前四个字段](https://github.com/torvalds/linux/blob/v6.1/include/linux/seq_file.h#L17-L24)依次为 `buf`、`size`、`from`、`count`，各占一个小端来宾机器字。i386 的 `count` 位于字节偏移 12，x86-64 和 arm64 位于 24。i386 固定参数写入接口使用 `regparm(3)`，`seq_printf` 从栈读取所有参数，每个 `long long` 占两个字。

调用者提供结构和缓冲区。嵌套调用时可以在结构偏移 0 处设置指向缓冲区的指针，按回调实际读取的字段（例如 `private`）预留足够空间。[Linux 写入接口](https://github.com/torvalds/linux/blob/v6.1/fs/seq_file.c) 从 `buf + count` 开始写，保留 `from`。当 `count` 等于 `size` 时，调用者可检测到溢出。

- `seq_write` 成功返回零。剩余空间不足时不写入数据，标记溢出并返回 −1。
- `seq_puts` 和 `__seq_puts` 成功时复制正文，不含结束符。空间不足时不写入任何字节并标记溢出。
- `seq_putc` 可以写入最后一个字节。缓冲区满时忽略新字符。
- `seq_printf` 空间不足时尽量保留带终止符的前缀并标记溢出。缓冲区已满时跳过格式串读取。

后三类接口没有返回值。仅 `seq_putc` 可以写入刚好占满剩余空间的记录。格式化规则和预算与 `snprintf` 相同。调用方负责打开文件、迭代回调及扩容。

### 驱动内存与设备日志

将 `I386-device-O2.ko`、`X64-device-O2.ko` 或 `AArch64-device-O2.ko` 绑定为 `demo`。这个示例复制传感器数据并格式化标签，成功分配五次，其中四次归设备 `0x1230` 所有。驱动释放全部五个缓冲区并返回零。`printk` 包含四条日志，级别依次为 6、3、4 和 0，最后一条的设备指针为空。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "module_id": "demo",
    "symbol": "guest_device",
    "arguments": ["0x1230"],
    "heap": {"size": 4096, "fill": 165}
  }
}
```

i386 的 `devm_kmemdup` 从栈上读取第四个固定参数。使用可变参数的格式化和日志函数从栈上读取所有参数。设备指针和动态调试描述符地址按来宾指针宽度检查。

在 `environment` 里用 `"heap":{"size":65536,"fill":165}` 启用来宾分配区。`devm_kmalloc`、`devm_kmemdup`、`devm_kstrdup` 和 `devm_kasprintf` 用第一个参数标识设备。设备地址不能为零或错误指针。调用 `devm_kfree` 时必须提供原设备。错误设备或混用普通 `kfree` 会在释放前停止。普通 `kasprintf` 返回的缓冲区用 `kfree` 释放。报告里的 `managed_allocations` 和 `managed_live` 分别表示累计分配数和当前存活数。模型不执行真实设备的解绑回调，未释放的内存保留到会话结束。

[蓝牙日志函数](https://github.com/torvalds/linux/blob/v6.1/net/bluetooth/lib.c#L201-L245) `bt_info`、`bt_warn` 与 `bt_err` 分别记录级别 6、4、3，并为消息添加 `Bluetooth: ` 前缀。

`_dev_emerg` 到 `_dev_info` 的日志在 `printk` 记录中增加 `device`，级别由函数决定。`_dev_printk` 从第一个参数读取内核优先级前缀。正文中形似前缀的字节会保留。记录不会补造主机上的设备名或总线信息。格式化缓冲区还支持 `sprintf`、`snprintf` 和 `scnprintf`。

[`dev_printk_emit`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L4654-L4667) 接收 0 到 7 的整数优先级、非零来宾设备指针和变参格式串，返回记录正文的字节数。[内核日志路径](https://github.com/torvalds/linux/blob/v6.12/kernel/printk/printk.c#L2131-L2193) 会去掉开头的内核控制前缀和末尾的一个换行符。显式级别 0 也会保留。记录会保存 `continuation` 标志，即使原文没有换行符也会设置 `newline`。每次调用单独记录一条消息，不合并历史记录，也不写主机控制台。可用参数 `["0x1230",0]` 调用 `device-O2.ko` 的 `guest_emit`，返回 42 表示三次长度检查分别得到 32、0 和 5。

三种架构的 [`%pe` 错误指针](https://docs.kernel.org/core-api/printk-formats.html#error-pointers)接受按有符号数解释后介于 −4095 到 −1 的参数。输出使用 [Linux 6.12 的符号名称](https://github.com/torvalds/linux/blob/v6.12/lib/errname.c)，例如 `ERR_PTR(-16)` 显示为 `-EBUSY`。未知错误码以十进制输出。

- `%pV` 按来宾布局读取 [`va_format`](https://github.com/torvalds/linux/blob/v6.12/lib/vsprintf.c#L1584-L1596)，用临时游标读取整数和指针参数，保留调用者的参数位置。支持 i386 cdecl、x86-64 SysV 和 arm64 AAPCS64 对应的寄存器保存区与栈，最多嵌套四层，共用 64 个参数字的额度。
- 使用无修饰的 `%p` 须将 `driver_policy.pointer_ids` 设为 `"pending"`，模拟[启动早期的占位符](https://github.com/torvalds/linux/blob/v6.12/lib/vsprintf.c#L763-L786)。i386 输出 `(ptrval)`，LP64 输出 `(____ptrval____)`，空指针与错误指针以完整宽度的十六进制输出。此过程不使用宿主指针，未支持的指针扩展仍会停止执行。

[动态调试接口](https://github.com/torvalds/linux/blob/v6.1/lib/dynamic_debug.c) `__dynamic_pr_debug` 和 `__dynamic_dev_dbg` 会把正文记为 7 级，并保留调用方的非零 `debug_descriptor` 地址。设备接口还会记录 `device`，包括空设备。仅在来宾代码实际进入日志分支时记录，不修改静态键、不读取描述符标志，也不合成源文件、驱动或任务前缀。

### 核对限流日志

在 i386、x86-64 或 arm64 上把 `time-O2.ko` 绑定为 `demo`。测试函数跨越时钟回绕点调用两次 `___ratelimit`，成功时返回 42，`printk` 中出现一条级别 4 的 `rate_sample: 1 callbacks suppressed`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_rate_printed",
    "cpu": {"backend": "unicorn"},
    "arguments": ["0x60000000"],
    "heap": {"size": 4096, "fill": 0},
    "jiffies": 3,
    "ratelimit_layout": {"lock_size": 4, "flags_first": false, "counter": "printed"}
  }
}
```

模块直接调用该函数时，可填 `"ratelimit_layout": "btf"`，用 `prepare_linux_kernel.py --driver-layouts` 从匹配的 BTF 提取布局。报告会回显实际采用的布局。手填时，`lock_size` 是原始自旋锁的字节数。分别核对 `flags` 是否排在 `begin` 前，以及内核使用[已打印次数](https://github.com/torvalds/linux/blob/v6.12/lib/ratelimit.c)还是[剩余额度](https://github.com/torvalds/linux/blob/v6.18/lib/ratelimit.c)。后者用 `"counter": "remaining"`，要求 `"flags_first": true` 和原子计数器。

每个来宾状态独立计数。恰好到期时仍沿用原窗口，超过期限才重置。启用释放时汇报的标志后，抑制次数留给调用者处理。锁忙时无法刷新窗口，只有原子计数布局能继续消耗可用额度或增加抑制次数。需配置 `jiffies`，计数器限非负有符号整数，锁需内嵌 qspinlock。模型只处理单个调用者，保留锁的调试字段，日志留在本次执行的报告中，不执行锁依赖检查或后台控制台写入。

### 检查网络设备日志

在 i386、x86-64 和 arm64 上将 `device-O2.ko` 绑定为 `core`，用 `arguments` 为 `["0x1230", 0]` 的配置执行 `guest_net_log`。该样例返回 42，记录 9 条消息。[网络设备日志接口](https://github.com/torvalds/linux/blob/v6.12/net/core/dev.c#L11087-L11143)在 `printk` 行中写入 `net_device`，保留原始 `struct net_device *`，包括空指针。`device` 字段仍用于 `struct device *`。消息只记录驱动提供的正文，省去未知的接口名称和注册状态。

`netdev_emerg` 到 `netdev_info` 分别对应级别 0 到 6。`netdev_printk` 读取显式内核优先级字符串，首字节为 1，后跟字符 0 到 7。[`__dynamic_netdev_dbg`](https://github.com/torvalds/linux/blob/v6.12/lib/dynamic_debug.c#L860-L894) 记录级别 7 和来宾已选择的非零 `debug_descriptor`。无效级别、错误指针或缺失的调试描述符都会在写入日志前停止该次调用。

### 核对设备探测错误与延迟原因

i386、x86-64 和 arm64 可用 `device-O2.ko` 的 `guest_probe`。下面的配置记录两条普通消息和两次延迟探测原因，所有调用都返回原错误码时，测试函数返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_probe",
    "arguments": ["0x1230", 0],
    "driver_policy": {
      "probe_enomem_log": false,
      "probe_deferred_debug": false
    }
  }
}
```

`dev_err_probe` 和 [`dev_warn_probe`](https://github.com/torvalds/linux/blob/v6.18/drivers/base/core.c#L4764-L4821) 接收设备、负错误码（−4095 至 −1）、格式串及其参数，返回调用者给出的错误码。普通消息使用 `%pe` 对应的名称，未知错误码用十进制。错误级别为 3，警告为 4。i386 的可变参数调用从栈上读取全部参数。

- 遇到 `-ENOMEM` 须声明 `probe_enomem_log`。按 [Linux 6.1 的行为](https://github.com/torvalds/linux/blob/v6.1/drivers/base/core.c#L4558-L4575)填 true，按 [Linux 6.12 的行为](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L4751-L4778)填 false。抑制日志时不读取格式串。厂商可能已回移更改，应以目标内核为准。
- 遇到 `-EPROBE_DEFER` 须提供非零设备地址并声明 `probe_deferred_debug`。`deferred_probes` 按调用顺序保存设备和格式化后的 `reason` 或 `reason_hex`，保留末尾换行。填 true 时另记一条 7 级 `printk` 消息。最多保留 128 条原因，每条不超过 512 字节。打印时该上限也包含错误前缀。不会安排设备重新探测。

### 在来宾堆中按整页分配

将 `I386-memory-O2.ko`、`X64-memory-O2.ko` 或 `AArch64-memory-O2.ko` 作为 `demo` 加载。示例按 2 阶申请三页，检查页对齐和清零，释放后返回 42。峰值占用 16384 字节，存活分配数回到零。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo", "cpu": {"backend": "unicorn"},
    "symbol": "guest_large_alloc", "arguments": [4096, 0],
    "kernel_page_size": 4096, "heap": {"size": 16384, "fill": 165}
  }
}
```

- [`kmalloc_order` 和 `kmalloc_order_trace`](https://github.com/torvalds/linux/blob/v5.15/mm/slab_common.c#L892-L919) 要求请求字节数为正，阶数须与 [`get_order`](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/getorder.h#L26-L44) 相符。x86 使用 4096 字节页。arm64 须提供 `kernel_page_size`（4096、16384 或 65536），并将示例第一个参数设为该值，堆大小改成四页。
- `kmalloc_large`、`kmalloc_large_node`、[`__kmalloc_large_noprof` 和 `__kmalloc_large_node_noprof`](https://github.com/torvalds/linux/blob/v6.12/mm/slub.c#L3935-L3975) 从请求长度计算阶数。带节点参数的接口只接受 `NUMA_NO_NODE`，不能带 `__GFP_THISNODE`。
- 每块至少占一页，页数向上取整为 2 的幂。来宾私有堆空间不足时返回空指针。即使实际占用更大，`kvfree_sensitive` 指定的清零长度仍不能超过最初请求的字节数。

### 分配内核虚拟页

设置 `heap.vmalloc_size` 可以单独保留一段虚拟地址。将 `I386-vmalloc-O2.ko`、`X64-vmalloc-O2.ko` 或 `AArch64-vmalloc-O2.ko` 绑定为 `demo`。样例用 4097 字节的请求占两页，再占用最后一页，检查空间耗尽、地址复用和清零。成功时返回 42，分配和释放各八次。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo", "cpu": {"backend": "unicorn"},
    "symbol": "guest_virtual", "arguments": [4096, 0],
    "kernel_page_size": 4096,
    "heap": {"size": 4096, "fill": 165, "vmalloc_size": 12288}
  }
}
```

虚拟区大小必须是内核页大小的正整数倍。x86 使用 4096 字节。arm64 使用 16384 或 65536 字节页时，同时替换第一个参数并保留三页虚拟区。两个区域合计最多 64 MiB，并受执行内存限制。`heap.size` 仍表示普通堆容量。报告增加 `vmalloc_base` 和 `vmalloc_size`，未释放块数、失败次数、已用字节和峰值均统计两个区域。

- [`vmalloc`、`vzalloc` 和 `__vmalloc`](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c#L3671-L3731) 从低地址开始找第一段能容纳请求的整页空间。`vmalloc` 和 `vzalloc` 的 `_node` 形式只接受 `NUMA_NO_NODE`。分配函数也支持带 `_noprof` 后缀的名称。
- [`vmalloc_array`、`vcalloc` 以及双下划线形式](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L733-L771) 接收元素数和单个元素大小。双下划线形式还接收标志。`vzalloc`、`vcalloc` 或 `__GFP_ZERO` 会清零，否则使用 `heap.fill`。零字节、乘法溢出和连续空间不足返回空指针。要求特定内存区、指定节点或保证成功时停止调用。
- [`is_vmalloc_addr`](https://github.com/torvalds/linux/blob/v6.12/mm/vmalloc.c#L74-L79) 按虚拟区地址范围判断，包含空闲页。`vfree` 接受尚未释放的虚拟块首地址或空指针。`kfree` 拒绝虚拟块。[`kvfree` 和 `kvfree_sensitive`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L654-L678) 可以释放来自两区的普通来宾分配，清零长度上限是原始请求字节数。当前不模拟物理页查找、回收、异步释放或用户映射。

### 复制内核缓冲区

[`kvmemdup`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L148-L166) 在 i386、x86-64 和 arm64 上接收源地址、字节数和 GFP 标志。它按 [`kvmalloc` 的回退规则](#选择带-numa-节点参数的分配接口)分配目标，按指定字节数复制。长度为零时返回 `ZERO_SIZE_PTR`。分配失败时返回空指针，不读取源地址。若分配成功后发现源地址不可读或复制预算不足，执行会停止并释放临时分配。`kmemdup`、`kmemdup_noprof`、`kmemdup_nul` 和 `devm_kmemdup` 也遵循这条清理规则。成功的 `kvmemdup` 副本用 `kvfree` 释放。使用 `heap.linked_imports` 时请把两次调用都绑定到同一个堆。

以 4 KiB 页为例，将 `heap` 设为 `{"size":4096,"fill":165,"vmalloc_size":8192}`，调用 `memory-O2.ko` 的 `guest_kvmemdup(1, 4097, 0)`。预期返回 `0x2A`，两页副本已验证并释放。

### 调整普通内核分配的大小

i386、x86-64 和 arm64 上的 `ksize` 返回来宾分配器提供的容量。`kmalloc_caches` 的 96 字节槽即使占用 128 字节的底层块，也只报告 96 字节。其他普通分配按伙伴系统的块大小计算，最小 16 字节。空指针和 `ZERO_SIZE_PTR` 返回 0。

[`krealloc` 和 `krealloc_noprof`](https://github.com/torvalds/linux/blob/v6.12/mm/slab_common.c#L1129-L1206) 在容量足够时保留指针，更新 `kvfree_sensitive` 可用的长度。需要搬迁时复制旧容量内的内容。长度为零会释放对象并返回 `ZERO_SIZE_PTR`。空间不足时返回空指针，旧对象仍然有效。已有对象必须是普通分配的起始地址，拒绝托管对象、虚拟分配和由其他驱动接口持有的对象。[`krealloc_node_align_noprof`](https://github.com/torvalds/linux/blob/v6.18/mm/slub.c#L6506-L6636) 另需传入不超过 `max(16, new_size)` 的二次幂对齐值和 `NUMA_NO_NODE`。不支持指定内存区、不允许失败或严格指定节点。

使用 `__GFP_ZERO` 原地调整时，会清零新长度到容量末尾的字节。请从首次分配起持续使用清零标志。若非 GKI 内核采用[旧版保留尾部的行为](https://github.com/torvalds/linux/blob/v6.1/mm/slab_common.c#L1251-L1306)，可设 `heap.krealloc_zero_tail` 为 `false`。指定 `gki` 后省略此项。不模拟调试版 slab 的原始长度记录或系统级分配清零策略。用 `{"size":4096,"fill":165}` 作为 `heap`，调用 `memory-O2.ko` 的 `guest_resize(0)`，可验证扩容失败、搬迁和最终释放。预期返回 `0x2A`，没有遗留分配。

### 分配内核位图

[位图分配](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap.c#L681-L709)使用普通客户堆。`bitmap_alloc`、`bitmap_zalloc` 取 32 位无符号位数和标志。`bitmap_alloc_node`、`bitmap_zalloc_node` 还要求 `NUMA_NO_NODE` 且未设置 `__GFP_THISNODE`。位数按客户机 `unsigned long` 向上取整，i386 对最大的 31 个位数加 31 时发生 32 位回绕。零字请求返回 `ZERO_SIZE_PTR`，清零版本追加 `__GFP_ZERO`。`bitmap_free` 使用 `kfree` 的所有权规则，接受空指针和 `ZERO_SIZE_PTR`。这五个符号也可用于 `heap.linked_imports`。

### 选择带 NUMA 节点参数的分配接口

`__kmalloc_node`、`kvmalloc_node` 和 `kvmalloc_node_noprof` 使用 `size, flags, node` 三个参数。对于[参数可变的接口](https://github.com/torvalds/linux/blob/v7.0/mm/slub.c#L6338)，请先从目标内核的函数定义或 BTF 核对原型。相同的符号名可能对应不同数量的实参。

| 导入符号 | 必填的 `heap` 字段 |
|---|---|
| `__kmalloc_node_noprof` | `slab_buckets` |
| `__kvmalloc_node_noprof` | `slab_buckets` 和 `kvmalloc_align_arg` |

这两个布尔值分别表示 `size` 后是否有桶指针和对齐参数，两者都存在时桶指针在前。参数不存在时填写 `false`。只支持空桶指针、`NUMA_NO_NODE`（−1）和不含 `__GFP_THISNODE` 的标志。显式对齐值必须是 2 的幂，最多为 `max(size, 16)`。内存来自来宾私有堆，不模拟 NUMA 放置。

为 `kvmalloc_node` 及其支持的变体设置 `heap.vmalloc_size` 后，普通堆无法满足的大于一页的请求可以尝试使用[内核虚拟页](#分配内核虚拟页)。虚拟区保留原始对齐要求，堆统计每次请求只计一个结果。`__kmalloc_node` 始终使用普通堆。

指定 [GKI 分支](android-gki-kernels.md) 或为自定义内核设置 `heap.kvmalloc_requires_gfp_kernel`。设为真时需要[全部 `GFP_KERNEL` 位](https://github.com/torvalds/linux/blob/v5.15/mm/util.c#L530-L567)，设为假时只检查 [`__GFP_DIRECT_RECLAIM`](https://github.com/torvalds/linux/blob/v6.12/mm/util.c#L611-L642)。两种规则结果不一致且未选择规则时，调用会给出诊断并停止。两者都允许 `GFP_KERNEL`，也都拒绝非阻塞请求回退。

例如用 `memory-O2.ko` 调用 `guest_kvmalloc`，设置 `arguments` 为 `[4096, 0]`、`kernel_page_size` 为 4096、`heap` 为 `{"size":4096,"fill":165,"vmalloc_size":20480}`。样例使用 `__GFP_ZERO | __GFP_DIRECT_RECLAIM` 请求 4097 字节。`android13-5.15` 检查清零、释放后返回 42，`android14-5.15` 得到空指针并返回 17。

i386、x86-64 和 arm64 的 `memory-O2.ko` 在模式 6 下传入五个参数，再用 [`kvfree_sensitive`](https://github.com/torvalds/linux/blob/v7.0/mm/slub.c#L6405) 清零前 7 字节并释放。清零长度不能超过原始申请值。`kvfree` 直接释放。示例返回 `0x2A`，报告显示释放一次，存活分配为零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_heap_nodes",
    "arguments": [6],
    "heap": {"size": 4096, "fill": 165, "slab_buckets": true, "kvmalloc_align_arg": true}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 独立模块的间接调用与定长分配

x86-64 模块的 `__x86_indirect_thunk_<reg>` 入口会在来宾 CPU 上执行寄存器跳转，保留调用者的返回地址与标志位，支持 RSP 以外的 15 个通用寄存器。已绑定内核导出时直接执行来宾内核代码。

没有 `kernel_id` 的模块可通过 `heap.kmalloc_caches` 指定固定大小的分配槽位。以下示例在 x86-64 和 arm64 上将索引 11 的槽位（字节偏移 88）指定为 2 KiB 对象。i386 上同一索引的字节偏移为 44。具体偏移和大小应来自目标构建。

```json
{"heap":{"size":4096,"fill":165,"kmalloc_caches":[{"offset":88,"size":2048}]}}
```

`offset` 不能重复。x86-64 和 arm64 取 0 到 4088 的 8 字节对齐偏移，i386 取 0 到 4092 的 4 字节对齐偏移。`size` 为正，最大 64 MiB。主模块及依赖共享一页只读表，未声明的槽位读为零。`kmem_cache_alloc_trace`、`kmalloc_trace`、`__kmalloc_cache_noprof` 和 `kmem_cache_alloc` 检查缓存指针，并从私有堆预留整个对象。传入长度时，长度必须为正且不能超过对象大小。堆空间不足返回空指针，非法指针或长度使调用停止。报告给出 `kmalloc_caches_base` 和 `kmalloc_cache_count`。缓存指针仅用于标识，无法读取内核内部结构。

### 让指定模块使用来宾堆

绑定 `kernel_id` 后默认调用内核分配器。若内核尚未初始化 slab 缓存，可以用 `heap.linked_imports` 指定需要使用来宾堆的直接调用。每个键是执行目录中主模块或已选依赖的 ID，值是准确的函数名列表。链接器核对内核导出、符号类别及可比对的 CRC，拒绝未使用的名称和保存函数地址的引用。其他模块和内核内部调用保留原绑定。请确保分配和释放使用同一堆。

把下例存为 `heap.json`。在执行目录中将 `X64-linked-heap.elf` 登记为 `provider`、`X64-linked-heap-client.ko` 登记为 `demo`、`X64-linked-heap-valid.ko` 登记为 `heap_helper`。将三个文件的 `X64` 前缀都换成 `I386` 或 `AArch64` 可以验证另外两种架构。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "module_id": "demo",
    "symbol": "init_module",
    "resolve_dependencies": true,
    "heap": {
      "size": 4096,
      "fill": 165,
      "linked_imports": {"heap_helper": ["__kmalloc", "kmalloc_trace", "kfree"]},
      "kmalloc_caches": [{"offset": 8, "size": 64}]
    }
  }
}
```

```sh
python3 scripts/prepare_linux_kernel.py --kernel "$fixtures/X64-linked-heap.elf" \
  --kernel-id provider --options heap.json \
  "$fixtures/X64-linked-heap-client.ko" > execution.json
```

依赖读取填充值 165 和清零字节，主模块仍从内核读取 5 和 3。`init_status` 应为 42248（`0xA508`）。来宾堆分配和释放各两次，没有在用块。可在主模块或 `dependencies` 对应条目的 `declared_imports` 中查看 `heap_function` 和 `heap_caches`。

- 支持的直接调用包括 `__kmalloc`、`__kmalloc_noprof`、`kmemdup`、`kmemdup_noprof`、`kmemdup_nul`、`kvmemdup`、`kfree`、`kfree_sensitive` 和[内核虚拟页辅助函数](#分配内核虚拟页)。也支持[调整普通内核分配的大小](#调整普通内核分配的大小)和[位图分配](#分配内核位图)。还可以按实际的参数布局指定[带 NUMA 节点参数的分配接口](#选择带-numa-节点参数的分配接口)。
- 选择 `kmem_cache_alloc_trace`、`kmalloc_trace` 或 `__kmalloc_cache_noprof` 时同时选中该模块的 `kmalloc_caches` 引用。按上节填写准确的槽位。选用缓存的模块共享这张表，内核的代码和数据保持原样。

### 绑定内核并重放总线驱动注册

用 `--kernel-id` 指定 `--kernel` 对应的执行目录标识。在同一个模块目录中，将这份内核登记为 `provider`，目标模块登记为 `demo`。把下面的请求保存为 `bus.json`。示例使用 x86-64，将两处 `X64` 一同替换成 `I386` 或 `AArch64` 即可切换架构。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "driver_registrations": [{"bus": "platform", "driver": "sensor", "errno": 0}]
  }
}
```

```sh
python3 scripts/prepare_linux_kernel.py --kernel "$fixtures/X64-linked-bus.elf" \
  --kernel-id provider --driver-layouts --options bus.json \
  "$fixtures/X64-linked-bus-valid.ko" > execution.json
```

内核的 `prepare_sensor` 将 `sensor` 从 17 改成 42。主模块对平台注册和注销函数的直接调用由本地入口处理。报告显示绑定了 1 个符号，核对了 3 个版本，`declared_imports` 中有 2 项类型为 `bus_function`，注册记录最终为 `released`。把 `errno` 改为 19 时返回 −19，跳过卸载。去掉 `driver_registrations` 和 `--driver-layouts` 后，测试内核自己的注册函数会返回 −11。

仅显式的 `bus` 记录可选择此行为。主模块必须直接调用注册函数。若导入了注销函数，也只能直接调用或尾跳转。存储函数地址、缺少函数导出或版本冲突都会使加载停止。内核及依赖模块保留原绑定，`lookupExport` 仍可查到内核中的函数地址。`kernel_id` 不能和 `import_kinds`、`import_data`、`driver_policy`、`kernel_page_size` 等独立模块选项同时使用。执行过程不会启动整套内核或连接物理设备。

### 设置整数模块参数

使用 `X64-module_params-O2.ko` 或 `AArch64-module_params-O2.ko`。对 `I386-module_params-O2.ko`，把第二个端口值改成适合 32 位无符号长整型的 `"0xffffffff"`。夹具核对前两个端口、未改动的第三个端口、计数、有符号中断值和各标量，成功后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_parameters",
    "import_kinds": {
      "param_array_ops": "opaque",
      "param_ops_ulong": "opaque",
      "param_ops_int": "opaque",
      "param_ops_short": "opaque",
      "param_ops_bool": "opaque",
      "param_ops_byte": "opaque"
    },
    "module_parameters": [
      {"name": "port", "type": "ulong", "values": [768, "0xffffffffffffffff"], "count": "used"},
      {"name": "irq", "type": "int", "values": [-3]},
      {"name": "limit", "type": "short", "storage": "threshold", "value": -12},
      {"name": "quiet", "type": "bool", "value": true},
      {"name": "enabled", "type": "byte", "value": 255}
    ]
  }
}
```

`module_parameters` 为独立运行的主模块提供 1 到 64 条参数。到达 `loaded` 暂停点时，来宾内存中已写入初值。执行器在写入前核对[重定位后的描述符](https://github.com/torvalds/linux/blob/v6.12/include/linux/moduleparam.h#L62-L91)、模块所有者、名称、标准操作表、可写变量和可选的计数符号。

- `name` 选择 `__param_NAME`。变量名默认为参数名，两者不同时用 `storage` 指明。
- `type` 可用 `bool`、`byte`、`short`、`ushort`、`int`、`uint`、`long` 或 `ulong`。布尔值使用 JSON 布尔类型，有符号值用整数，无符号值可用非负整数或十进制、十六进制字符串。
- 标量用 `value`。数组用 `values`，长度为 1 到 256 且不得超过模块声明的容量，只修改给出的前缀。数组描述符提供计数指针时须填写 `count` 符号，写入的元素数为无符号 32 位整数。描述符中没有计数指针时省略它。
- 准备脚本会补齐标准操作表的 `opaque` 声明，直接运行时按示例填写 `import_kinds`。自定义设置函数、非默认参数级别、不安全标志和重叠写入目标仍不支持。

[硬件参数](https://github.com/torvalds/linux/blob/v6.1/kernel/params.c#L94-L103)需要 `driver_policy.lockdown.module_parameters` 提供来宾检查结果。缺少结果或检查拒绝时，在任何写入前停止。驱动查询 [`LOCKDOWN_DEV_MEM`](https://github.com/torvalds/linux/blob/v7.0/drivers/mtd/devices/phram.c#L388-L397) 时使用 `driver_policy.lockdown.dev_mem`。每个结果为 0 或负错误码，报告中的 `lockdown_checks` 记录检查次数。这些声明不改变宿主策略，也不提供硬件访问。即使来宾随后修改变量，`module_parameters` 报告仍保留初始字节、地址、宽度和计数。

### 重放驱动注册和卸载

把 `X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。这个模块依次注册五个驱动，成功返回 0，随后按相反顺序卸载。把 USB 记录的 `errno` 改为 19 可以检查错误路径。模块会依次撤销 PCI、I²C 和平台驱动的注册，返回 −19。SPI 记录仍待使用，也不会执行 `cleanup_module`。

使用 `I386-drivers-O2.ko` 时，把下面 SPI 记录的 `driver_offset` 设为 16。示例中内嵌驱动之前有 4 个来宾字。使用其他模块时，请按实际布局填写字节偏移。`driver_offset` 和 `owner_offset` 都必须为正，按来宾指针宽度对齐，并且在对象内留有一个指针的空间。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "driver_registrations": [
      {"bus": "platform", "driver": "platform", "errno": 0},
      {"bus": "i2c", "driver": "sensor", "errno": 0},
      {"bus": "pci", "driver": "controller", "module_name": "guest_drivers", "errno": 0},
      {"bus": "usb", "driver": "bridge", "module_name": "guest_drivers", "errno": 0},
      {"bus": "spi", "driver": "spi", "driver_offset": 32, "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

独立模块使用 [module_driver](https://github.com/torvalds/linux/blob/v6.12/include/linux/device/driver.h#L226-L254) 等入口时，可提供最多 64 条有序的注册结果。`driver` 是主模块内的数据符号名称。加载器解析驱动对象和 `__this_module` 的来宾地址，并在实际调用时核对。总线驱动的每条记录都要填写 `errno`，零表示成功，1 到 4095 表示对应的 Linux 错误号。注册后的分支和清理操作由模块自己的机器码执行。

调用顺序或对象不符时，诊断会指出实际调用的函数和从 0 开始的 `driver_registrations[i]` 下标。出错的记录仍处于待处理状态。例如，模块可能先注册总线类型，再注册总线驱动，这时要按调用顺序提供两条记录。

| 总线 | 注册 | 卸载 | 参数核对 |
|---|---|---|---|
| `platform` | `__platform_driver_register` | `platform_driver_unregister` | 所属模块在驱动参数之后 |
| `i2c` | `i2c_register_driver` | `i2c_del_driver` | 所属模块在驱动参数之前 |
| `pci` | `__pci_register_driver` | `pci_unregister_driver` | `module_name` 和 [KBUILD_MODNAME](https://github.com/torvalds/linux/blob/v6.12/include/linux/pci.h#L1471-L1475) 对应 |
| `usb_device` | `usb_register_device_driver` | `usb_deregister_device_driver` | 所属模块是第二个参数 |
| `usb` | `usb_register_driver` | `usb_deregister` | `module_name` 和[第三个参数](https://github.com/torvalds/linux/blob/v6.12/include/linux/usb.h#L1244-L1249)对应 |
| `spi` | `__spi_register_driver` | `driver_unregister` | `driver_offset` 是[内嵌 device_driver](https://github.com/torvalds/linux/blob/v6.12/include/linux/spi/spi.h#L343-L351) 的字节偏移 |
| `hid` | [`__hid_register_driver`](https://github.com/torvalds/linux/blob/v6.12/include/linux/hid.h#L854-L860) | `hid_unregister_driver` | `module_name` 和第三个参数对应 |
| `serio` | [`__serio_register_driver`](https://github.com/torvalds/linux/blob/v6.12/include/linux/serio.h#L91-L98) | `serio_unregister_driver` | `module_name` 和第三个参数对应 |
| `auxiliary` | [`__auxiliary_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/auxiliary_bus.h#L241-L245) | `auxiliary_driver_unregister` | `module_name` 和第三个参数对应 |
| `vmbus` | [`__vmbus_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/hyperv.h#L1269-L1273) | `vmbus_driver_unregister` | `module_name` 和第三个参数对应 |
| `hda` | [`__hda_codec_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/sound/hda_codec.h#L86-L90) | `hda_codec_driver_unregister` | `module_name` 是第二个参数，所属模块是第三个参数 |
| `mipi_dsi` | [`mipi_dsi_driver_register_full`](https://github.com/torvalds/linux/blob/v6.12/include/drm/drm_mipi_dsi.h#L451-L455) | `mipi_dsi_driver_unregister` | 所属模块是第二个参数 |
| `wmi` | [`__wmi_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/wmi.h#L67-L77) | `wmi_driver_unregister` | 所属模块是第二个参数 |
| `soundwire` | [`__sdw_register_driver`](https://github.com/torvalds/linux/blob/v6.12/include/linux/soundwire/sdw_type.h#L17-L22) | `sdw_unregister_driver` | 所属模块是第二个参数 |
| `serdev` | [`__serdev_device_driver_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/serdev.h#L202-L213) | `driver_unregister` | 卸载时传入驱动的首成员地址 |
| `virtio` | [`__register_virtio_driver`](https://github.com/torvalds/linux/blob/v7.0/include/linux/virtio.h#L254-L256) | `unregister_virtio_driver` | 所属模块是第二个参数 |
| `sdio` | [`__sdio_register_driver`](https://github.com/torvalds/linux/blob/v7.0/include/linux/mmc/sdio_func.h#L103-L105) | `sdio_unregister_driver` | 所属模块是第二个参数 |
| `acpi` | [`__acpi_bus_register_driver`](https://github.com/torvalds/linux/blob/v7.0/include/acpi/acpi_bus.h#L626-L628) | `acpi_bus_unregister_driver` | 所属模块是第二个参数 |
| `amba` | [`__amba_driver_register`](https://github.com/torvalds/linux/blob/v7.0/drivers/amba/bus.c#L480-L490) | `amba_driver_unregister` | 所属模块是第二个参数 |
| `pnp` | [`pnp_register_driver`](https://github.com/torvalds/linux/blob/v6.1/drivers/pnp/driver.c#L254-L266) | `pnp_unregister_driver` | `owner_offset` 指向 `driver.owner` |
| `dp_aux` | [`__dp_aux_dp_driver_register`](https://github.com/torvalds/linux/blob/v6.1/drivers/gpu/drm/display/drm_dp_aux_bus.c#L328-L339) | `dp_aux_dp_driver_unregister` | 所属模块是第二个参数 |

以模块实际导入的注册函数为准。旧版 [`register_virtio_driver`](https://github.com/torvalds/linux/blob/v6.6/drivers/virtio/virtio.c#L329-L335)、[`sdio_register_driver`](https://github.com/torvalds/linux/blob/v6.6/drivers/mmc/core/sdio_bus.c#L253-L259) 和 [`acpi_bus_register_driver`](https://github.com/torvalds/linux/blob/v6.6/drivers/acpi/bus.c#L909-L917) 各接收一个参数。使用 `owner_offset` 声明从驱动对象起点到 `driver.owner`、`drv.owner` 或 `owner` 的字节偏移。该字段默认必须保存重定位后的 `__this_module` 地址。对 [btsdio](https://github.com/torvalds/linux/blob/v6.1/drivers/bluetooth/btsdio.c#L350-L357) 等未设置此字段的旧驱动，还需声明 `"owner_is_null":true`。此时检查要求指针为零。单参数 [`amba_driver_register`](https://github.com/torvalds/linux/blob/v6.1/drivers/amba/bus.c#L479-L487) 检查 `drv.owner`。PnP 始终检查内嵌字段。显式传入所属模块的接口不接受这两个字段。

在 i386 上，`prepare_linux_kernel.py --driver-layouts` 会逐个检查总线是否直接导入对应的注册函数。单参数接口需要显式提供 `owner_offset`，SPI 需要 `driver_offset`。这一步不查询 BTF。注册时，NeverD 从重定位后的来宾内存读取 4 字节，检查旧版驱动的所属模块。对于普通的 16 字节 `work_struct`，`--driver-layouts` 可通过第 4 个字的 `R_386_32` 重定位推导省略的 `function`。回调若在运行中初始化，请显式提供函数符号。

在 x86-64 和 arm64 上，同一选项会检查实际导入的注册函数，并从配套内核的 BTF 推导所属模块指针的偏移。输入只需保留总线、符号和预期返回结果。提供 `deferred_work` 时，该选项还会检查 `work_struct` 和 `list_head` 字段。布局矛盾时脚本会报错。若所选镜像缺少类型信息，需要另行核实偏移才能显式填写。初始化失败后，请检查 `active`。只有来宾代码实际卸载了对象，这个计数才会减少。

报告中的 `driver_registrations` 给出所属模块、对象地址、已消耗记录数、仍注册的对象数和各条记录的状态。卸载时还会填写从 1 开始的 `release_order`。参数不符、重复注册尚未卸载的对象或找不到相应的卸载对象时都会停止。这个重放仅核对对象身份和接口返回结果，适用于不依赖驱动核心修改结构字段、设备匹配或探测回调的代码，不连接硬件。

设备类使用只有 `class` 和 `errno` 两个字段的记录，按注册顺序放入同一个 `driver_registrations` 列表。例如 [Arvo HID 驱动](https://github.com/torvalds/linux/blob/v7.0/drivers/hid/hid-roccat-arvo.c#L405-L423)先注册 `{"class":"arvo_class","errno":0}`，再注册 `{"bus":"hid","driver":"arvo_driver","module_name":"hid_roccat_arvo","errno":0}`。若 HID 注册失败，来宾会调用 `class_unregister`。设备类和总线驱动共用 `release_order` 序号。

[`class_register`](https://github.com/torvalds/linux/blob/v6.12/include/linux/device/class.h#L73) 只接收设备类指针，允许只读对象。旧式 [`__class_register`](https://github.com/torvalds/linux/blob/v6.1/include/linux/device/class.h#L82-L91) 要求设备类可写，第二个参数须为非空、非错误指针。报告把这个地址记为 `lock_class_key`，不读取对应的字节。两个接口都不传入所属模块。仅用于后续逻辑不依赖驱动核心状态、sysfs 创建和 lockdep 副作用的场景。

### 遍历空的驱动设备清单

在 `drivers-O2.ko` 中，来宾注册 `controller`、遍历空清单并注销驱动，返回 42。此夹具在 i386 上的 `device_driver_offset` 为 4，x86-64 和 arm64 上为 8。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_walk",
    "arguments": [0],
    "driver_registrations": [
      {"bus": "pci", "driver": "controller", "module_name": "guest_drivers", "errno": 0,
       "device_walk": {"devices": "none", "callback": "visit_device", "device_driver_offset": 8}}
    ]
  }
}
```

成功注册的 PCI、USB 或平台驱动可在 `device_walk` 中声明回调和内嵌 `device_driver` 的偏移。偏移须按指针宽度对齐且位于对象内。调用 [`driver_for_each_device`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/driver.c#L110-L126) 时驱动须仍有效，地址和回调须匹配，起点须为空指针。`devices` 设为 `"none"` 时返回 0，不执行回调。报告记录匹配的遍历次数。

对于注册失败后仍尝试注销的 PCI 或平台驱动，可在失败记录中显式声明 `"unregister_after_error":"warn"`。执行器只记录一次[非致命警告](https://github.com/torvalds/linux/blob/v6.1/drivers/base/driver.c#L251-L259)，报告中的 `unregister_warned` 为真。对象状态仍为失败，且没有释放序号。缺少该声明时，未匹配的注销仍会停止执行。

### 注册两个 SCSI 目标模板

在 `drivers-O2.ko` 中，`guest_target_fabrics` 按相反顺序注销两份模板并返回 42。要检查失败清理，可把参数改为 1、第二条记录的 `errno` 改为 12。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_target_fabrics",
    "arguments": [0],
    "driver_registrations": [
      {"target_fabric": "fabric", "name": "demo", "errno": 0},
      {"target_fabric": "alt_fabric", "name": "demo_v", "alias": "virt", "errno": 0}
    ]
  }
}
```

每条 `target_fabric` 填写来宾 [`target_core_fabric_ops`](https://github.com/torvalds/linux/blob/v7.0/include/target/target_core_fabric.h#L6-L19) 对象名。注册和注销时均检查模块所有者、可选别名和名称。名称和别名长度为 1 到 31 字节。`errno` 提供注册结果。执行器不创建 SCSI 目标、configfs 目录树或存储设备，也不运行传输回调。

### 注册 AMBA、PnP 和 DisplayPort AUX 驱动

将 `X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。使用 `I386-drivers-O2.ko` 时，把两处 `owner_offset` 改成 12。这些偏移仅适用于测试模块。来宾依次检查内嵌的模块指针、明确声明为空的指针和单独传入的模块参数，按逆序注销并返回 `0x2A`。把第三条的 `errno` 设为 19，可观察注册失败后前两个对象的释放顺序。回放只记录注册和注销，不枚举设备、构造驱动核心状态或调用 probe。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_extra_buses",
    "arguments": [0],
    "driver_registrations": [
      {"bus":"amba","driver":"legacy_driver","owner_offset":16,"errno":0},
      {"bus":"pnp","driver":"pnp_driver","owner_offset":16,"owner_is_null":true,"errno":0},
      {"bus":"dp_aux","driver":"panel_aux","errno":0}
    ]
  }
}
```

### 跟踪私有 slab 缓存

将 `I386-drivers-O2.ko`、`X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。来宾创建两项缓存，各分配和归还一个对象，再按相反顺序销毁缓存。预期返回 `0x2A`，`active` 为 `"0x0"`，两条记录的 `release_order` 依次为 2 和 1。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_slab",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"kmem_cache": "packets", "object_size": 62, "alignment": 4, "cache": "0x4B000000"},
      {"kmem_cache": "events", "object_size": 56, "alignment": 4, "cache": "0x4B001000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

对五参数 [`kmem_cache_create`](https://github.com/torvalds/linux/blob/v6.1/mm/slab_common.c#L366-L377) 或 [`__kmem_cache_create`](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h#L384-L389)，按顺序核对名称、大小和对齐值。构造函数须为空，省略 `flags` 时按零处理。`alignment` 为零表示默认值，非零时必须是 2 的幂且不超过堆分配块大小。成功时 `cache` 是互不相同、未映射、按 8 字节对齐的来宾句柄。设为零可重现创建失败，请省略 `errno`。

`kmem_cache_alloc` 与 `kmem_cache_alloc_noprof` 需要显式的 `heap`。每项缓存分别报告 `allocations`、`frees` 和 `live`。调用 `kmem_cache_free` 时须使用分配该对象的缓存。对象仍在用时销毁缓存、重复释放或用 `kfree` 释放都会停止执行。模型不运行构造函数，也不合并缓存。

### 核对缓存创建参数

标志值取自配套内核。服务按实际导入的入口和声明核对标志，未列出的非零组合会停止执行。来宾堆已经按向上取整的 2 的幂对齐，不模拟回收和 CPU 分配策略。

| 入口 | 还可使用的 `flags` |
|---|---|
| [Linux 6.1 的 `kmem_cache_create`](https://github.com/torvalds/linux/blob/v6.1/include/linux/slab.h#L32-L126) | `0x2000` 请求硬件缓存对齐，`0x120000` 表示短期对象和分散分配 |
| [`__kmem_cache_create` 或 `__kmem_cache_create_args`](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h#L21-L76) | `0x10` 请求硬件缓存对齐 |

将 `X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定到 `demo`。此例创建并销毁一个缓存后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_slab_args",
    "arguments": [0],
    "driver_registrations": [
      {"kmem_cache": "items", "object_size": 24, "alignment": 8,
       "args_size": 40, "flags": "0x10", "cache": "0x4B000000"}
    ]
  }
}
```

五参数接口省略 `args_size`。在 x86-64 和 arm64 上调用四参数接口 [`__kmem_cache_create_args`](https://github.com/torvalds/linux/blob/v6.12/include/linux/slab.h#L237-L301) 时，显式填写 32 或 40。运行时会读取按 8 字节对齐的参数块，核对开头的 32 位 `align` 和声明的 `alignment`，其余字节含填充必须全为零。[40 字节布局](https://github.com/torvalds/linux/blob/v7.0/include/linux/slab.h#L275-L364) 还包含 `sheaf_capacity`。若传入空指针，将 `args_size` 和 `alignment` 都设为零。把示例参数改为 1 可以验证 32 字节布局，改为 2 可以验证空指针，同时调整声明。

已有配套内核和模块时，在准备脚本的输入中设置 `"args_size": "btf"`，使用 `--driver-layouts` 核对导入并填入大小。脚本拒绝与镜像冲突的数值。执行时使用脚本输出的数字。

### 跟踪工作队列和块设备主设备号

将 `I386-drivers-O2.ko`、`X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。来宾先对空队列调用 `drain_workqueue`，返回分配到的主设备号 `0xFC`，并依次释放 virtio 驱动、块设备主设备号和工作队列。可对照实际的 [virtio 块设备驱动](https://github.com/torvalds/linux/blob/v6.12/drivers/block/virtio_blk.c#L1559-L1591)。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_disk",
    "arguments": [0],
    "driver_registrations": [
      {"workqueue": "guest-storage-7", "flags": 4, "max_active": 1, "queue": "0x4B000000"},
      {"block": "guestblk", "major": 0, "assigned_major": 252, "errno": 0},
      {"bus": "virtio", "driver": "sensor", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

- `workqueue` 是 [`alloc_workqueue`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L5374-L5390) 或 [`alloc_workqueue_noprof`](https://github.com/torvalds/linux/blob/v7.0/kernel/workqueue.c#L5498-L5507) 格式化后的名称，最多 23 字节。填写准确的无符号标志和非负的 `max_active`。`queue` 是返回的句柄，要求唯一、未映射且按 8 字节对齐。零表示分配返回空指针，记录中不写 `errno`。使用相同句柄的工作项只能在队列有效期间排队。若销毁时还有待处理工作，[`destroy_workqueue`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L5425-L5447) 会停止执行。
- i386 队列句柄上限为 `0xfffff000`。
- `block` 是最多 15 字节的块设备名。只支持探测回调为空的 [`__register_blkdev`](https://github.com/torvalds/linux/blob/v6.12/block/genhd.c#L175-L264)。`errno` 为零时，指定 1 到 511 的固定 `major` 会返回零。指定 `major` 为零时，必须填写 1 到 254 之间的 `assigned_major`，来宾得到这个主设备号。动态分配时要求[散列表中相应的桶](https://github.com/torvalds/linux/blob/v6.12/block/genhd.c#L145-L160)为空。固定主设备号或失败时不填 `assigned_major`。调用 `unregister_blkdev` 时必须同时匹配生效的主设备号和设备名。

资源只在单次来宾执行期间有效。不会创建磁盘、向宿主注册设备或调度工作线程。

### 注册 CPU 热插拔状态

将 `X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。来宾注册动态状态、固定状态和一个 virtio 驱动，按相反顺序释放三者，返回分配到的状态号 `0xCD`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_states",
    "arguments": [0],
    "driver_registrations": [
      {"cpuhp": "guest:online", "state": 201, "dynamic_end": 231,
       "assigned_state": 205, "startup": "cpu_online", "teardown": "cpu_dead", "errno": 0},
      {"cpuhp": "guest:dead", "state": 10, "teardown": "cpu_dead", "errno": 0},
      {"bus": "virtio", "driver": "sensor", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

默认使用[多实例注册](https://github.com/torvalds/linux/blob/v6.1/include/linux/cpuhotplug.h#L342-L352)。单条记录设 `"multi_instance":false` 时使用[单实例 nocalls 接口](https://github.com/torvalds/linux/blob/v6.1/include/linux/cpuhotplug.h#L312-L319)。未指定 `online_cpu` 时，两种形式都要求 `invoke=false`，`__cpuhp_setup_state` 的末参数须与当前记录的实例模式一致。来宾传入的名称、起始状态号和回调地址必须相符。空回调省略字段，至少保留一个回调。固定状态注册成功返回零。动态状态需要用 `dynamic_end` 指定[包含在内的上界](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu.c#L1743-L1765)，成功时还要填写 `assigned_state`。正数 `errno` 会返回对应的负错误码。[移除状态](https://github.com/torvalds/linux/blob/v6.12/include/linux/cpuhotplug.h#L447-L450)时必须传入实际状态号。需要执行回调时，请使用下节的声明。

上面的数值只适用于测试模块。给实际模块准备环境时，可以在 `prepare_linux_kernel.py --driver-layouts` 的输入中用 `"state": "CPUHP_AP_ONLINE_DYN"` 和 `"assigned_offset": 4` 代替数值范围与分配结果。脚本会读取配套内核的 `enum cpuhp_state` 并核对边界，也接受 `CPUHP_BP_PREPARE_DYN` 和固定状态名称。

### 执行 CPU 热插拔回调

在单实例记录中加入 `"online_cpu": 0`，声明 CPU 0 是此状态下唯一符合条件的在线 CPU。
模块在[注册](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu.c#L1945-L1984)或
[移除](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu.c#L2045-L2079)时传入 `invoke=true`，
会用参数 0 在来宾中同步调用对应的非空函数。回调沿用调用者的栈和执行预算，
不会创建工作线程或改变在线 CPU 集合。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_callbacks",
    "arguments": [0],
    "driver_registrations": [
      {"cpuhp": "guest:device", "state": 201, "dynamic_end": 231,
       "assigned_state": 205, "multi_instance": false, "online_cpu": 0,
       "startup": "cpu_setup_device", "teardown": "cpu_remove_device", "errno": 0},
      {"bus": "virtio", "driver": "sensor", "errno": 0}
    ]
  }
}
```

将 `X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。
启动回调会注册下一条驱动。移除回调先注销该驱动，再释放热插拔状态。
成功返回 `0x2A`。报告中的 `startup_status` 和 `teardown_status` 记录实际执行过的回调的有符号返回值。

若配置了注册错误，则不会进入启动回调。若启动回调返回负错误码，热插拔注册也以该错误码失败，
没有其他已启动的 CPU 需要回滚。将 `arguments` 改为 `[1]`，并把 **virtio** 记录的 `errno` 设为 19，
可验证两条记录都失败且不执行移除回调，测试函数仍应返回 `0x2A`。
移除回调必须返回零。嵌套回调、多实例调用和非零 CPU 编号会停止执行。

### 跟踪 vsock 传输和文件系统

接下来的例子都将 `X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。本例中，来宾注册两个传输对象和一个文件系统，按相反顺序注销，最后返回零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_transports",
    "arguments": [0],
    "driver_registrations": [
      {"vsock": "guest_transport", "features": 2, "errno": 0},
      {"vsock": "peer_transport", "features": 9, "errno": 0},
      {"filesystem": "guest_filesystem", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`features` 是 1 到 15 之间的 [vsock 角色掩码](https://github.com/torvalds/linux/blob/v6.12/include/net/af_vsock.h#L90-L98)。[成功注册](https://github.com/torvalds/linux/blob/v6.12/net/vmw_vsock/af_vsock.c#L2413-L2481)的对象不能占用其他活动对象的角色。传输对象可以只读，[文件系统类型](https://github.com/torvalds/linux/blob/v6.12/fs/filesystems.c#L66-L119)必须可写。`unregister_filesystem` 匹配成功时返回零。这里核对对象身份、顺序和返回状态，不创建套接字或挂载文件系统。

### 区分 USB 整机驱动与接口驱动

[整机注册](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/driver.c#L939)传入驱动对象和所属模块，接口注册还需要模块名。分析[同时使用两类注册的驱动](https://github.com/torvalds/linux/blob/v6.12/drivers/net/usb/r8152.c#L9589-L9602)时，应分别核对两个调用。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_usb_selector",
    "driver_registrations": [
      {"bus": "usb_device", "driver": "controller", "errno": 0},
      {"bus": "usb", "driver": "bridge", "module_name": "guest_drivers", "errno": 16}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

本例第二次注册返回 `-EBUSY`。测试模块返回正错误码 `0x10`，未释放先前的选择器。报告会显示一条活动记录和一条失败记录。将第二个 `errno` 改为零可以观察两次释放。

### 核对 SAS 传输句柄

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sas",
    "arguments": [0],
    "driver_registrations": [
      {"sas": "sensor", "transport": "0x4B000000"},
      {"sas_domain": "controller", "transport": "0x4B001000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`sas_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_sas.c#L1636) 和 [`sas_domain_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/libsas/sas_init.c#L584-L598) 接收驱动对象。用 `transport` 指定未映射、按 8 字节对齐的句柄，不能与其他传输或工作队列句柄重叠。填写零表示返回空指针，省略 `errno`。每次 `sas_release_transport` 都要匹配实际返回的句柄。本例先释放域传输，最终返回 `0x2A`。不支持通过句柄读写内存。

### 区分光纤通道和并行 SCSI 的传输对象

把 `I386-drivers-O2.ko`、`X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定到 `demo`。示例依次调用 [`fc_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_fc.c#L2439-L2581) 和 [`spi_attach_transport`](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_spi.c#L1471-L1502)。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_fc_spi",
    "arguments": [0],
    "driver_registrations": [
      {"fc_transport": "sensor", "transport": "0x4B000000"},
      {"spi_transport": "controller", "transport": "0x4B001000"}
    ]
  }
}
```

成功时填写互不相同、尚未映射且按 8 字节对齐的句柄。填零表示返回空指针，省略 `errno`。i386 的句柄还须能放入 32 位指针，且避开错误码范围。这些规则也适用于 SAS。释放时同时核对接口和句柄。本例先调用 `spi_release_transport`，再调用 `fc_release_transport`，最终返回 `0x2A`。将参数改为 1 会把光纤通道句柄交给并行 SCSI 接口，改为 2 会重复释放，两种情况都停止执行。

这里只跟踪句柄的归属和生存期，不支持解引用、发现主机或收发数据。串行外设驱动单独使用 `"bus": "spi"` 注册。

验证 [iSCSI](https://github.com/torvalds/linux/blob/v6.1/drivers/scsi/scsi_transport_iscsi.c#L4521-L4597) 时，执行 `guest_iscsi`，参数为 0，注册列表仅填写 `{"iscsi_transport":"sensor","transport":"0x4B000000"}`。`iscsi_register_transport` 返回句柄，`iscsi_unregister_transport` 接收最初传入的模板地址。将参数改为 1 会误传返回的句柄，执行随即停止。

### 分配和注册串口 TTY 驱动

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial",
    "arguments": [0, 1],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"tty_alloc": 4, "layout": "lp64-short", "flags": "0xC", "errno": 0},
      {"bus_type": "serial_bus", "errno": 0},
      {"tty": "ttyS", "driver_name": "serial", "ops": "serial_ops",
       "major": 4, "minor_start": 64, "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

用 `drivers` 测试模块运行会返回 `0x2A`。分配与注册记录指向同一个来宾地址，总线记录对应传给 `bus_register` 的另一个对象。模块依次调用 `tty_unregister_driver`、`bus_unregister` 和 `tty_driver_kref_put`。改为 `"arguments": [11, 1]` 可以查看三个仍活动的记录和一块尚未释放的堆内存。

* [分配](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_io.c#L3156-L3208)时检查线路数、`__this_module` 和标志，线路数范围为 1 到 4096。正的 `errno` 让分配返回错误指针。成功时需要在来宾堆中容纳 256 字节的驱动区以及四个指针数组，每条线路在 i386 上共需 16 字节，在 x86-64 和 arm64 上共需 32 字节。整块分配向上取整到 2 的幂。
* `lp64-magic` 在引用计数前保留旧版魔数，`lp64-short` 去掉魔数，`lp64-enum` 使用更宽的类型和子类型字段。i386 上相应的布局是 `ilp32-magic`、`ilp32-short` 和 `ilp32-enum`。用配套内核和 `--driver-layouts` 填入或检查布局。使用 `--module-btf` 时，模块中须有 `tty_driver`、`kref` 和 `ktermios` 的定义。测试模块的第二个参数分别取 0、1 或 2。旧包装函数可以先传零，再由调用方写入标志。
* [注册](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_io.c#L3252-L3290)支持普通串口类型，标志为 `REAL_RAW | DYNAMIC_DEV`（`0xC`），也可加上 `RESET_SAVED_TERMIOS`（`0x20C`）。会核对驱动名、设备名、操作表、所有者和设备号范围。申请主设备号零并预期成功时要给出 `assigned_major`。已安装标志保留到最后一次释放引用。这里不创建端口，不打开设备，也不执行串口 I/O。
* 在注册前可以给已分配驱动的 `init_termios` [设置波特率](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_baudrate.c#L119-L183)。数值速率和控制标志里的编码分别保留。

对 [cdc-acm](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/class/cdc-acm.c#L1947-L1985) 等实际导入 `tty_std_termios` 的模块，在 `serial.json` 中按该模块填写 `tty_alloc` 和后续记录，指定配套的内核与模块。

```sh
python3 scripts/prepare_linux_kernel.py --kernel "$KERNEL" \
  --driver-layouts --tty-termios --options serial.json "$MODULE"
```

`--tty-termios` 核对导入、导出地址、架构、BTF 布局和模块要求的 CRC，然后把 `ktermios` 的 44 字节复制到来宾只读数据页。显式声明冲突时会报错。其他外部数据仍由调用方提供。卸载路径若要销毁 IDR，还需要目标构建的 `xarray_mark_shift`。

### 核对 USB 串口驱动数组

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial_array",
    "arguments": [0],
    "driver_registrations": [
      {"usb_serial": "usb_group", "drivers": ["sensor", "bridge"],
       "driver_name": "group", "ids": "usb_ids", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[USB 串口包装函数](https://github.com/torvalds/linux/blob/v6.12/include/linux/usb/serial.h)传入驱动指针数组、名称和 USB 设备 ID 表。`usb_serial` 填数组符号，`drivers` 按来宾顺序填写各个可写的驱动对象符号，省略末尾空指针。执行器支持旧版三个参数的调用和带 `__this_module` 的四个参数调用，报告列出重定位后的地址。i386 的第四个参数从栈中读取，设备 ID 表每项为 24 字节。x86-64 和 arm64 每项为 32 字节。模块用同一个数组注销后返回 `0x2A`。参数改成 1 可测试旧版调用。

### 跟踪来宾堆上的 USB 父驱动

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial_core",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"bus_type": "serial_bus", "errno": 0},
      {"usb_heap": "guest_usb", "module_name": "guest_drivers",
       "size": 64, "driver_offset": "0x10", "attach_empty": true, "errno": 0},
      {"usb_serial_driver": "serial_child", "bus_type": "serial_bus",
       "driver_offset": "0x10", "usb_driver_offset": "0x40",
       "remove_file": "child_file", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

示例覆盖 [USB 串口核心](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/serial/usb-serial.c#L1382-L1444)的嵌套注册。`usb_heap` 填堆上 `usb_driver` 首字段指向的名称。`size` 填申请的字节数，即使实际使用的 kmalloc 缓存更大。`driver_offset` 相对于各自的外层对象，子驱动在 `usb_driver_offset` 处保存父驱动指针。内嵌 `device_driver` 的前三个指针依次指向名称、总线和所有者，宽度由来宾架构决定。i386 测试模块仍申请 64 字节，父对象的 `driver_offset` 填 8，子对象的 `driver_offset` 填 12，`usb_driver_offset` 填 44，父指针恰好占据子对象的最后 4 字节。真实驱动可用 `--driver-layouts` 配合匹配的 BTF 提取大小和偏移。可用 `remove_file` 指定来宾移除的属性对象，执行器记录调用，不操作宿主 sysfs。

`attach_empty: true` 表示总线上没有匹配设备，成功调用 `driver_attach` 后报告中的 `attached` 为真。子驱动必须在注销总线之前注销。来宾若已移除声明的属性，可以先注销父驱动。父、子驱动都注销后才能释放父对象。示例返回 `0x2A`，没有剩余分配。实际模块须使用自己的符号、对象大小和字段偏移，并按需提供缓存槽位和互斥锁所有者。`--driver-layouts` 会从 BTF 获取父对象的申请大小和两个内嵌驱动的偏移，兼容旧版 `usbdrv_wrap`，并检查子驱动的 `usb_driver_offset`。类型在模块的拆分类型表中时加上 `--module-btf`。

如果来宾操作的互斥锁位于 `usb_dynids_lock` 等导入对象中，只在相应的 `import_data` 条目上设置 `writable: true`。每次执行实例各自持有一份副本。

### 解析十六进制位图

[`bitmap_parse`](https://github.com/torvalds/linux/blob/v6.12/lib/bitmap-str.c#L452) 最多读取指定的字节数，遇到 NUL 或换行就停止。它从右向左解析以逗号或空白分隔的组，每组最多 8 个十六进制数字，每组写入 32 位，64 位来宾也一样。遇到 `-EINVAL` 或 `-EOVERFLOW` 时保留已经写完的组。成功时只将缺少的位补零到指定宽度，宽度之外的填充位可能非零。

文本和输出要使用独立缓冲区。负位数和无效来宾内存会使执行停止。以下 `bitmap-O2.ko` 示例调用 8 次，包含截断、非法字符和溢出，在 i386、x86-64 和 arm64 上均返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bitmap_text",
    "arguments": [0, 0]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 选择位图查找 ABI

独立模块直接调用 `_find_next_bit` 时，可用配套内核自动确定参数约定。
将 `NEVERD` 设为 CLI 路径。

```sh
python3 scripts/prepare_linux_kernel.py --neverd "$NEVERD" \
  --kernel "$KERNEL" --bitmap-abi "$MODULE" > module.json
```

工具会核对架构、模块导入和内核导出。模块指定符号版本时，还会核对 CRC。
内核的 BTF 必须给出一个位图指针和两个整数参数，或两个位图指针和四个整数参数。
返回值和整数参数都必须是与目标指针等宽的无符号整数。签名缺失或有冲突时，
工具会停止生成配置。它会保留已指定的 `clamp_nth`，拒绝冲突的 `next_bit_args`。
单靠这个函数签名无法确定查找第 N 位未命中时的返回规则。

独立模块可用 `gki` 选定接口。其他内核可在 `bitmap_abi` 中填写需要的字段。两种配置互斥，报告在 `bitmap_abi` 中列出已选字段。监督器不会按第二个参数的数值猜测它是否为地址。

- [5.10](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/lib/find_bit.c) 使用 `find_first_bit`、`find_first_zero_bit`、`find_next_bit`、`find_next_zero_bit` 和 `find_next_and_bit`，无需配置。
- [5.15](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/lib/find_bit.c) 的 `_find_next_bit(left, right, bits, start, invert, swap)` 对应 `next_bit_args` 为 `6`。`right` 为空时只读取左侧，否则取交集，再与 `invert` 异或。`swap` 非零时反转每个字的字节顺序。
- GKI 6.1 起，`_find_next_bit(data, bits, start)` 对应 `next_bit_args` 为 `3`。独立的 `_find_first_bit`、`_find_first_zero_bit`、`_find_next_zero_bit`、`_find_first_and_bit`、`_find_next_and_bit` 和 `_find_next_andnot_bit` 无需配置。
- `__find_nth_bit`、`__find_nth_and_bit` 和 `__find_nth_andnot_bit` 在非空范围中按从零开始的序号查找置位。GKI 6.1 和 [6.6](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/lib/find_bit.c) 将未命中结果限制在位数以内，对应 `clamp_nth` 为 `true`。[6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/lib/find_bit.c) 和 6.18 可返回更大的位置，对应 `false`。省略该字段时，只有两种结果不同时才会要求补充配置。

以下示例可使用 `I386-bitmap-O2.ko`、`X64-bitmap-O2.ko` 或 `AArch64-bitmap-O2.ko`，调用六参数接口六次，返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bitmap_combined",
    "bitmap_abi": {"next_bit_args": 6}
  }
}
```

### 回放 CPUID 指令

运行 `X64-cpuid-O2.ko` 中的 `guest_cpuid`，可执行两次查询并返回 42。使用 i386 时改用 `I386-cpuid-O2.ko` 并删除 `import_data`。只有 x86-64 测试模块还导入了半虚拟化操作表。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpuid",
    "arguments": [5, 0],
    "import_data": {"pv_ops": {"size": 4096}},
    "x86_cpuid": {
      "queries": [
        {"op": "cpuid", "leaf": 5, "subleaf": 0,
         "eax": 64, "ebx": 128, "ecx": 3, "edx": 32},
        {"op": "cpuid", "leaf": 7, "subleaf": 1,
         "eax": "0xFFFFFFF0", "ebx": "0x80000001", "ecx": 9, "edx": 42}
      ]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`queries` 包含 1 到 4096 条记录，按顺序匹配操作、输入 EAX 的 `leaf` 和输入 ECX 的 `subleaf`。每条记录提供四个 32 位无符号结果。直接执行 `CPUID` 时保留标志位，在 x86-64 上清零四个结果寄存器的高 32 位。查询不匹配或记录耗尽时停止，不消费下一条记录。可以通过 `x86_cpuid.consumed` 和 `x86_cpuid.queries` 核对进度。`x86_match_cpu` 使用的 `x86_cpu` 描述仍单独配置。

### 在 x86-64 上调用半虚拟化 CPU 查询

`X64-cpuid-O2.ko` 中的 `guest_pv_cpuid` 用四个指针调用 `pv_ops.cpu.cpuid`，示例返回 42。直接执行的指令无法消费为半虚拟化调用准备的记录。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pv_cpuid",
    "arguments": [0],
    "import_data": {"pv_ops": {"size": 4096}},
    "x86_cpuid": {
      "pv_ops_offset": 168,
      "queries": [
        {"op": "pv_cpuid", "leaf": 5, "subleaf": 0,
         "eax": 64, "ebx": 128, "ecx": 3, "edx": 32}
      ]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

回调的字节偏移取决于目标内核。使用带 BTF 的配套 x86-64 内核时，`scripts/prepare_linux_kernel.py --driver-layouts` 可以填写 `pv_ops_offset` 或核对显式值。该槽位必须位于只读 `pv_ops` 导入表的第一页，按 8 字节对齐，初始内容为零。其他槽位保持原样。回调先检查四个输出地址互不相同、按 4 字节对齐且可写，再一起写入。两种 CPUID 入口都要求使用不带 `kernel_id` 的独立内核模块。

### 匹配 x86 CPU ID 表

i386 和 x86-64 独立模块调用
[`x86_match_cpu`](https://github.com/torvalds/linux/blob/v7.1/arch/x86/kernel/cpu/match.c)
时，可以显式提供引导 CPU 的信息。匹配成功会返回首个命中表项的原地址，读到结束项则返回空指针。
下面的示例可用 `I386-x86_cpu-O2.ko` 或 `X64-x86_cpu-O2.ko` 运行，调用四次后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_ids",
    "arguments": [1],
    "x86_cpu": {
      "id_layout": "flags",
      "vendor": 5, "family": 6, "model": 15, "stepping": 2,
      "features": [17, 63]
    }
  }
}
```

`vendor` 使用 Linux 厂商编号。`vendor`、`family` 和 `model` 的范围为 0–255，
`stepping` 的范围为 0–15。`features` 填入互不重复的 Linux 特性位编号，范围为 1–65535，
空数组表示不提供任何特性。匹配表中的特性编号 0 表示通配。
这些参数只供该导入函数使用，不会改写 CPUID 或读取宿主 CPU 信息。

| `id_layout` | 表项格式 | `x86_cpu` 还需填写 |
| --- | --- | --- |
| `legacy` | 前五个匹配字段全为零时结束 | 无 |
| `flags` | `flags` 最低位为零时结束 | 无 |
| `typed` | 在 `flags` 后加入 CPU 类型 | `cpu_type`（0–255）、`hybrid`（布尔值） |
| `platform` | 在 CPU 类型前加入平台掩码 | 上述两项及 `platform_id`（0–7） |

混合核心 CPU 直接通过类型检查。其他 CPU 遇到非零类型时，须为 Intel 或 AMD 且类型一致。
平台掩码非零时，`platform_id` 对应的位必须置位。一次调用最多检查 4096 项（含结束项），
匹配字段不可读时停止，不解引用 `driver_data`。

在 x86-64 上，`scripts/prepare_linux_kernel.py --driver-layouts` 会核对直接导入和配套内核
BTF 中的 `struct x86_cpu_id`，自动补入缺少的 `id_layout`，拒绝冲突值。
同一发行系列也可能回移字段。在 i386 上或没有 BTF 时，请显式给出布局。

### 初始化读写信号量

独立模块调用 [`__init_rwsem`](https://github.com/torvalds/linux/blob/v6.12/kernel/locking/rwsem.c)
时，按目标内核初始化函数的实际写入范围设置 `rwsem_layout`。
i386、x86-64 和 arm64 的 `rwsem-O2.ko` 均会检查字段与周围字节，成功后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_rwsem_init",
    "arguments": [0],
    "rwsem_layout": "list-osq"
  }
}
```

- `list-osq` 清零计数、所有者、乐观自旋队列尾部和原始自旋锁，并将 `wait_list` 的两个指针指向来宾链表头。
  i386 写入 24 字节，LP64 写入 40 字节。
- `list-osq-clear-android` 还会清零偏移 40 的厂商字段和偏移 48 的两个 OEM 字段，
  共写入 64 字节，仅适用于 LP64。示例中同时改用 `"arguments": [1]`。

`--driver-layouts` 会检查导入，在 LP64 上还会核对配套内核的 BTF。
i386 加上 `--module-btf` 可用模块类型校验 24 字节的信号量和 8 字节的等待链表头。
不加该选项时，缺少 BTF 的 i386 内核仍可使用固定布局。
即使结构大小都是 64 字节，初始化函数也可能保留 Android 扩展字段，需要核对实际代码。
来宾地址须对齐且整段可写，检查失败时不写入。此处不处理调试锁、lockdep、RT、
`first_waiter` 布局。

### 获取、降级和释放读写信号量

把 `I386-rwsem-O2.ko`、`X64-rwsem-O2.ko` 或 `AArch64-rwsem-O2.ko` 加载为 `demo`。
示例初始化信号量，嵌套获取读锁，检查尝试获取锁的成功和失败路径，再把写锁降级为读锁。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_rwsem_cycle",
    "arguments": ["0x12345000", 0],
    "mutex_owner": "0x12345000",
    "rwsem_layout": "list-osq",
    "rwsem_reader_release": "retain"
  }
}
```

预期返回 `0x2A`。在 `kernel_calls` 中应能看到 `down_write_trylock` 3 次、`downgrade_write` 1 次和 `up_read` 5 次。
第二个参数表示测试模块预期的所有者状态。若目标内核在释放读锁时清除任务地址，把它改成 `1`，
并设 `"rwsem_reader_release":"clear"`。两种策略都保留读者标志。`retain` 保留任务地址，
`clear` 在第一次释放时就清除该地址，即使还有嵌套读锁。请核对目标内核的
[`up_read`](https://github.com/torvalds/linux/blob/v6.18/kernel/locking/rwsem.c) 实现，仅凭结构布局无法判断。

获取和释放需要 `rwsem_layout` 和 `mutex_owner`。只有 `up_read` 要求显式选择释放策略。
支持单个任务和空闲队列下的 `down_read`、`down_write`、对应的 `_trylock` 和 `_killable` 变体、
`down_read_interruptible`、`downgrade_write`、`up_read`、`up_write`。尝试获取忙锁返回 0。
遇到需要阻塞、队列非空或所有者不一致时停止执行。这里不调度等待者或投递信号。

### 提供内存页数

独立模块可通过 [`si_meminfo`](https://github.com/torvalds/linux/blob/v7.0/mm/show_mem.c#L69-L80) 填写来宾的 [`struct sysinfo`](https://github.com/torvalds/linux/blob/v7.0/include/uapi/linux/sysinfo.h)。六个字段都要填写，单位为**目标内核页**。这组观测值不会调整来宾堆，也不会读取宿主内存统计。arm64 需指定 `kernel_page_size`，x86 使用 4096。用 `I386-memory-O2.ko`、`X64-memory-O2.ko` 或 `AArch64-memory-O2.ko` 运行以下示例，字段和保留字节全部匹配时返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_memory_pages",
    "kernel_page_size": 4096,
    "arguments": [4096, 0],
    "memory_pages": {
      "totalram": 1024, "freeram": 512, "sharedram": 6,
      "bufferram": 12, "totalhigh": 128, "freehigh": 64
    }
  }
}
```

写入前会检查两段目标内存的可写性。只写六个来宾字和 32 位的 `mem_unit`，保留运行时间、负载、交换区、进程数及填充字节。i386 计入 28 字节，x86-64 和 arm64 计入 52 字节。每个计数都须能放入来宾的 `unsigned long`，且不能超过总页数。空闲高端内存不能超过空闲内存或高端内存总量。未提供 `memory_pages` 时调用该接口会停止执行。进程系统调用见 [Linux 进程模拟](process-emulation.md)。

### 查询来宾 WMI GUID

独立模块可通过 [`wmi_has_guid`](https://github.com/torvalds/linux/blob/v6.1/drivers/platform/x86/wmi.c#L621-L630)
查询来宾清单。最多填写 256 个带连字符的 GUID，忽略字母大小写，不能重复。
报告以小写排序输出。空列表表示没有可匹配项，未提供清单则停止调用。
`notifier-O2.ko` 还引用了 `pci_bus_type`，本例只需要它的地址。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_wmi_search",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_policy": {
      "wmi_guids": ["1a2b3c4d-5e6f-4123-9abc-defabcdefab1"]
    }
  }
}
```

成功返回 `0x2A`。此查询只读取来宾内存，不执行固件方法或投递 WMI 事件。

### 声明没有 PCI 设备

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_search",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_policy": {"pci_devices": "none"}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

使用 `I386-notifier-O2.ko`、`X64-notifier-O2.ko` 或 `AArch64-notifier-O2.ko`。本例五次查找均为空，最终返回 `0x2A`。设置 `pci_devices: "none"` 后，`pci_get_device`、`pci_get_class`、[`pci_get_base_class`](https://github.com/torvalds/linux/blob/v7.0/drivers/pci/search.c#L390-L417)、`pci_get_subsys` 和 [`pci_get_domain_bus_and_slot`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/search.c#L214-L225) 在首次查找时返回 NULL。[`pci_dev_get(NULL)` 与 `pci_dev_put(NULL)`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci-driver.c#L1435-L1454) 都不会改变引用计数，前者返回 NULL。传入非空设备时停止执行。传入非空的 `from` 涉及[释放上一个设备的引用](https://github.com/torvalds/linux/blob/v6.18/drivers/pci/search.c#L274-L315)，执行会停止。省略该配置时设备清单未知。执行器不会枚举宿主设备。

### 遍历空的 ACPI 设备集合

i386、x86-64 与 arm64 的 `drivers-O2.ko` 示例均可重放没有匹配设备的 [ACPI 遍历](https://github.com/torvalds/linux/blob/v6.1/drivers/acpi/acpica/nsxfeval.c#L520-L572)。`acpi_walk_namespace` 要求类型 6、根句柄、正深度和至少一个可执行的回调地址。回调不会执行，输出槽保持不变。示例预期返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_walk",
    "arguments": [0],
    "driver_policy": {"acpi_devices": "none"}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 查询空的 ACPI 总线

将 `acpi_devices` 设为 `"none"` 时，[ACPI 设备匹配接口](https://github.com/torvalds/linux/blob/v7.0/drivers/acpi/utils.c#L899-L961)找不到设备。`acpi_dev_present` 返回假，`acpi_dev_get_first_match_dev` 和 `acpi_dev_get_next_match_dev` 返回 NULL。如果传入非空的上一设备指针，执行会因无法释放该引用而停止。硬件 ID 必须可读，读到第一个 NUL 或达到 [16 字节](https://github.com/torvalds/linux/blob/v7.0/include/linux/mod_devicetable.h#L200-L203)时停止。没有候选设备时不读 UID。`drivers-O2.ko` 示例的三次查询依次读取 8、8 和 16 字节，最终返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_match",
    "arguments": [0],
    "driver_policy": {"acpi_devices": "none"}
  }
}
```

### 查询空的 ACPI 表列表

`acpi_tables` 与 `acpi_devices` 独立配置。参数有效时，[`acpi_get_table`](https://github.com/torvalds/linux/blob/v6.1/drivers/acpi/acpica/tbxface.c#L277) 将输出指针清零并返回 `AE_NOT_FOUND`（5），`acpi_get_table_header` 保留原表头并返回 5，`acpi_get_table_by_index` 清空输出指针并返回 `AE_BAD_PARAMETER`（`0x1001`）。缺少必填指针时，先返回 `AE_BAD_PARAMETER`，输出保持原值。空表场景只允许 `acpi_put_table` 接收空指针。

`acpi_resources_enforced` 为 `acpi_resources_are_enforced` 提供布尔返回值。以下 `drivers-O2.ko` 示例核对输出槽和状态码，返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_tables",
    "arguments": [0],
    "driver_policy": {"acpi_tables": "none", "acpi_resources_enforced": false}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 查询已选的 ACPI 背光类型

将 `acpi_backlight.type` 设为[目标内核支持的类型](https://github.com/torvalds/linux/blob/v7.0/include/acpi/video.h#L40-L49)，可选 `none`、`video`、`vendor`、`native`、`nvidia-wmi-ec`、`apple-gmux`、`dell-uart`。`acpi_video_get_backlight_type()` 返回该值。双参数接口 `__acpi_video_get_backlight_type(false, out)` 在 `out` 非空时还写入一个字节，此时必须配置 `auto_detect`。首参数为真会请求注册原生背光，执行器在这里停止。以下 `drivers-O2.ko` 示例返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_backlight",
    "arguments": [1],
    "driver_policy": {"acpi_backlight": {"type": "vendor", "auto_detect": false}}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 刷新空闲的外部工作队列

`idle_workqueues` 适用于借用且没有待处理任务的队列。提供互不相同、非零、未映射并按 8 字节对齐的句柄。若队列指针存放在导入变量中，用目标指针宽度将同一值写入对应的 `import_data`。`drain_workqueue`、`__flush_workqueue` 和 `flush_workqueue` 都接受这些外部句柄。三个架构的 `drivers-O2.ko` 示例各调用一次后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idle_queue",
    "arguments": [0],
    "driver_policy": {"idle_workqueues": ["0x4B000000"]}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 等待空闲的 CXL 总线队列

当 [`cxl_bus_drain`](https://github.com/torvalds/linux/blob/v7.0/drivers/cxl/core/port.c#L2159) 为导入函数时，将 `cxl_bus_wq` 设为 `idle_workqueues` 中已声明的句柄。该队列仍有待处理任务时执行会停止。以下 `drivers-O2.ko` 示例先安排任务，再取消任务并等待队列排空，返回 `0x2A`，待处理项为零。若链接了提供该符号的 CXL 核心模块，则执行其来宾代码。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idle_queue",
    "arguments": [8],
    "driver_policy": {"idle_workqueues": ["0x4B000000"], "cxl_bus_wq": "0x4B000000"},
    "deferred_work": [{"work": "task", "function": "worker", "queue": "0x4B000000", "cpu": 32}]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 跟踪总线通知器

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_observer",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_registrations": [
      {"bus_notifier": "observer", "bus_symbol": "pci_bus_type",
       "callback": "changed", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

来宾向空链表注册一个[总线通知器](https://github.com/torvalds/linux/blob/v6.18/drivers/base/bus.c#L909-L933)，再将其注销，返回 `0x2A`。`bus_symbol` 指向不透明导入或数据导入。注册和注销时，可写的 [notifier_block](https://github.com/torvalds/linux/blob/v6.18/include/linux/notifier.h#L51-L55) 都必须包含声明的模块函数，`next` 必须为空。报告列出 `bus_address` 和 `callback_address`，不调用回调。`--driver-layouts` 检查直接注册调用，使用固定的 i386 12 字节布局或经过 BTF 验证的 LP64 24 字节布局。省略回调时，脚本可从静态重定位推导函数。LP64 模块可以像 [DWC PMU](https://github.com/torvalds/linux/blob/v6.18/drivers/perf/dwc_pcie_pmu.c#L771-L822) 一样组合 CPU 热插拔、平台驱动和通知器注册。

### 注册 ACPI 总线类型

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_acpi_glue",
    "arguments": [0],
    "driver_registrations": [{"acpi_bus_type": "guest_acpi_bus", "errno": 0}]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`drivers-O2.ko` 示例调用 [register_acpi_bus_type](https://github.com/torvalds/linux/blob/v6.18/drivers/acpi/glue.c#L29-L55) 注册一个模块对象，再用 `unregister_acpi_bus_type` 注销，最终返回 `0x2A`。`acpi_bus_type` 单独记录这个对象，与 ACPI 驱动注册分开。执行器不遍历固件表，也不调用设备匹配函数。

### 在模块和用户缓冲区之间复制

将 `I386-user_buffer-O2.ko`、`X64-user_buffer-O2.ko` 或 `AArch64-user_buffer-O2.ko` 作为模块 `demo`。驱动分两次读取文件，再把数据传回内核，最后在页尾测试部分复制。执行 `run` 后 `return_value` 为 `0x2A`。从 `0x68000000` 读取六个字节会得到 `45 52 4e 45 4c 06`，最后一个字节保留了初值。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_user_buffer",
    "arguments": ["0x68000000", 4096],
    "user_buffer": {"size": 4096, "bytes_hex": "010203040506"}
  }
}
```

模块环境不设置 `kernel_id` 时，可用 `user_buffer` 在 `0x68000000` 建立一段可读写的来宾内存。`size` 范围为 4 KiB 到 64 MiB，必须是 4096 的倍数，和其他映射一起计入 `memory_limit`。可选的 `bytes_hex` 初始化开头的字节，其余清零。用户指针只能从起始位置连续复制到区域末端。如果起始位置在区域外，即使指向已映射的内核内存，也无法作为用户指针复制任何字节。这里使用固定的可访问范围，不模拟进程缺页处理。

- [文件辅助函数](https://github.com/torvalds/linux/blob/v6.12/fs/libfs.c#L1044-L1124) `simple_read_from_buffer` 和 `simple_write_to_buffer` 按实际复制量推进有符号的 64 位文件偏移，i386 也一样。负偏移返回 `-EINVAL`，到达末尾返回零。需要复制却无法访问任何用户字节时返回 `-EFAULT`。内核内存之间的 `memory_read_from_buffer` 无需配置 `user_buffer`。
- [用户内存复制函数](https://github.com/torvalds/linux/blob/v6.12/include/linux/uaccess.h#L74-L105)返回**未复制**的字节数。`copy_from_user`、`_copy_from_user` 和 `simple_write_to_buffer` 的内部复制会将内核目标中未填满的尾部清零。`__copy_from_user` 和 arm64 的 `__arch_copy_from_user` 则保留原值。向用户写入时支持 `copy_to_user`、`_copy_to_user`、`__copy_to_user` 和 arm64 的 `__arch_copy_to_user`。
- 报告中的 `user_buffer.to_user` 和 `from_user` 分别记录两个方向实际复制的字节数。`zero_filled` 是补零字节数，`faults` 是因用户内存不足而未完整复制的次数。本例四个值依次为 7、11、6 和 5。内核缓冲区或文件偏移不可访问时执行会停止，输出和计数不会部分更新。

### 为随机数助手提供字节

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_random_stream",
    "arguments": [0],
    "random_bytes_hex": "0102830405060708098a0b0c0d0e0f101192"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`drivers-O2.ko` 示例在 i386、x86-64 和 arm64 上均返回 `0x2A`。在 i386 上，`get_random_u64` 将结果高 32 位放在 EDX，低 32 位放在 EAX。来宾函数的外部调用接口仍返回单字。独立模块可用十六进制提供 1 至 65,536 字节。每个实例的 [get_random_bytes 和 u8、u16、u32、u64 四种整数助手](https://github.com/torvalds/linux/blob/v6.18/include/linux/random.h#L34-L38) 按调用顺序共用这段字节。整数按小端读取，缓冲区长度为 `size_t`。剩余字节不足或目标地址不可写时停止，本次请求不消耗输入。报告 `random_bytes` 中的 `size` 和 `consumed` 以字节为单位。输入只用于复现测试，不读取宿主随机源。例如，可核对 [Thunderbolt 初始化属性表时写入的代号](https://github.com/torvalds/linux/blob/v6.18/drivers/thunderbolt/xdomain.c#L2414-L2438)。

### 销毁空 IDR

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idr_cleanup",
    "arguments": [0, 28],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 28
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`idr_destroy`](https://github.com/torvalds/linux/blob/v6.12/lib/radix-tree.c#L1463-L1470)要求可写的 24 字节 [LP64 IDR](https://github.com/torvalds/linux/blob/v6.12/include/linux/idr.h#L18-L31)，锁空闲、空闲标记已设置，根指针为空。清理后保留 ID 基数和游标。示例返回 `0x2A`，移位值 28 只用于这份示例。目标内核的标记位要按下节说明核对。

### 查找空 XArray 中的条目

[`xa_find` 和 `xa_find_after`](https://github.com/torvalds/linux/blob/v7.0/lib/xarray.c#L2059-L2120)
要求与 `xa_destroy` 相同的空根节点。查询只要求可读，索引指针指向一个来宾字。
未命中时返回空指针，保持索引原值，即使索引已达最大值也不改变它。
支持标记 0、1、2 和 `XA_PRESENT`（8）。下面的 `drivers-O2.ko` 示例可在
i386、x86-64 和 arm64 上检查这两项查询。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_array_search",
    "arguments": [0, 27],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27
  }
}
```

### 初始化空闲网络接口

把 `X64-netdevice-O2.ko` 或 `AArch64-netdevice-O2.ko` 加载为 `demo`。
模块自己的初始化回调调用 `ether_setup` 和 `dev_addr_mod`，检查设备地址及其副本。
调用方持有 RTNL 锁时分配名字 `nd3` 并注册，解锁后注销设备。函数返回 42。
报告中的 `phase` 为 `freed`，`address_hex` 为 `123456789ABC`，堆释放次数为 2。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_interface",
    "arguments": [0],
    "import_data": {"init_net": {"size": 4096}},
    "import_kinds": {"eth_mac_addr": "opaque", "eth_validate_addr": "opaque"},
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [{
      "net_device": "nd%d", "unit": 3, "ifindex": 7, "errno": 0,
      "setup": "configure", "ops": "methods", "start_xmit": "transmit",
      "header_ops": "0x4d00e000",
      "layout": {
        "size": 512, "ops_size": 96, "name": 0, "flags": 16,
        "priv_flags": 24, "netdev_ops": 32, "ifindex": 40,
        "hard_header_len": 44, "mtu": 20, "min_mtu": 48, "max_mtu": 52,
        "type": 46, "min_header_len": 56, "name_assign_type": 57,
        "header_ops": 64, "addr_len": 58, "dev_addr": 72, "broadcast": 80,
        "num_tx_queues": 112, "real_num_tx_queues": 116, "num_rx_queues": 120,
        "real_num_rx_queues": 124, "tx_queue_len": 128, "reg_state": 59,
        "needs_free_netdev": 60, "priv_destructor": 136, "nd_net": 144,
        "dev_addr_shadow": 152
      }
    }]
  }
}
```

将参数设为 1 可测试自行加锁的 `register_netdev`。要测试注册失败，将参数改为 2，
把 `errno` 改为 19 并移除 `ifindex`，由来宾显式调用 `free_netdev`。
记录会保留注册失败状态和释放顺序。

真实模块可省去 `layout` 与 `start_xmit`。为 `prepare_linux_kernel.py` 提供配套内核
并启用 `--driver-layouts`，工具会核对 BTF 类型并从模块重定位推导 `ndo_start_xmit`。
示例布局只适用于夹具。外层 `header_ops` 是对齐且未映射的来宾句柄，
`layout` 内同名项是字段的字节偏移。

当前支持 `init_net` 内单个空闲的 LP64 设备，收发各一个队列，没有尾随私有数据，
注销时自动释放。初始化回调在 `ether_setup` 之前安装操作表并设置
`needs_free_netdev`，可选择以太网或 radiotap 类型，写入 6 字节单播地址。
操作表仅允许发送函数和上述两个以太网辅助函数，执行器只核对指针。
此模式不发送通知或网络包，也不操作宿主网络接口。

### 执行网络命名空间回调

将 `X64-pernet-O2.ko` 或 `AArch64-pernet-O2.ko` 绑定为 `demo`。示例在自己的初始化回调中确认私有数据全为零，写入一个值，退出回调再读回这个值，最后返回 42。把参数换成 1 可验证初始化失败后没有调用退出回调。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pernet",
    "arguments": [0],
    "import_data": {"init_net": {"size": 4096, "writable": true}},
    "heap": {"size": 4096, "fill": 165},
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27,
    "driver_registrations": [
      {"pernet_device": "devices", "init": "start_net", "exit": "stop_net",
       "id_symbol": "net_id", "id": 3, "private_size": 32, "gen_offset": 96}
    ]
  }
}
```

需要私有数据时，提供一条 `pernet_device` 或 `pernet_subsys` 记录和一个可写的 `init_net` 页。来宾按[内核注册顺序](https://github.com/torvalds/linux/blob/v6.1/net/core/net_namespace.c#L1069-L1173)运行模块的 `init` 和 `exit`。模块需要同时提供两个函数、64 或 72 字节的 LP64 操作表和一个初值为零的 32 位 ID 变量。预退出和批量回调必须为空。模型中只有一个网络命名空间。为它指定 3 到 511 的已分配 ID，私有数据大小要与模块一致，范围为 1 到 65536 字节。[通用槽位](https://github.com/torvalds/linux/blob/v6.1/include/net/netns/generic.h#L25-L46)和链表头共用另一块分配。初始化失败或退出回调返回后，两块内存均释放，`init_net.gen` 恢复为空，模块的 ID 变量保留已分配的值。

`gen_offset` 表示 `net.gen` 在来宾页内的字节偏移。示例中的 96 只适用于测试模块。使用真实内核时，`--driver-layouts` 核对嵌套 BTF，取得偏移，并从模块重定位解析 `init`、`exit` 和 `id_symbol`。名称、回调或偏移冲突会报错。回调可调用普通助手，包括下文的内联 ID 分配器。执行期间不创建新命名空间，也不并发运行其他网络命名空间回调。

如果初始化函数直接使用导入的 `init_net`，可同时省略 `id_symbol`、`id`、`private_size` 和 `gen_offset`。[初始化回调](https://github.com/torvalds/linux/blob/v6.12/net/core/net_namespace.c#L113-L140)不要求一定有私有槽。夹具中的 `guest_shared_net` 使用 `pernet_device` 对象 `shared` 和 `start_shared`、`stop_shared` 两个回调。它需要同一个可写页和 16 字节的链表头堆空间。

### 在网络命名空间中创建 proc 目录

将 `X64-procnet-O2.ko` 或 `AArch64-procnet-O2.ko` 作为 `demo` 加载。来宾拿到清零的命名空间，字节偏移 248 处填入 `proc_net` 父目录句柄。初始化回调将新目录句柄写入最后一个字，退出时核对并删除该目录，然后释放命名空间。夹具返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_procnet",
    "arguments": [0],
    "heap": {"size": 16384, "fill": 165},
    "driver_registrations": [
      {"pernet_subsys": "spaces", "init": "start", "exit": "stop",
       "net_size": 4480, "proc_net_offset": 248},
      {"proc_net_mkdir": "demo", "parent": "0x48001000", "directory": "0x48002000"}
    ]
  }
}
```

这种 LP64 配置用于通过两个回调获取网络命名空间、没有导入 `init_net` 且没有私有 ID 的模块。紧跟 `pernet_subsys` 或 `pernet_device` 填写一条 `proc_net_mkdir` 记录。`parent` 为非零句柄，`directory` 为另一个句柄。两者都不能指向已映射的来宾内存。创建失败时将 `directory` 填为 0，并把示例的参数改为 1。参数 2 和 3 分别检查创建前失败、创建并删除后失败，两者均跳过退出回调。

对实际模块，`--driver-layouts` 从配套 BTF 的 `struct net` 取得 `net_size` 和 `proc_net_offset`。大小须是 8 的倍数，最多 65536 字节。堆中须留出向上取整到 2 的幂的分配空间，另加 16 字节的链表头。执行器核对 [proc_net_mkdir](https://github.com/torvalds/linux/blob/v6.12/include/linux/proc_fs.h#L209-L213) 内联调用 `_proc_mkdir` 的五个参数，包括零模式、回调收到的命名空间和为真的 `force_lookup`。初始化失败或退出前，须按名称和相同父目录删除已创建的目录。其余命名空间字段初始为零。该示例不填充设备链表、不创建文件或调用读取函数，也不会在宿主创建目录。

### 跟踪网络命名空间的 proc 文件和定时器

沿用上例的 `procnet` 模块，把参数改为 13。初始化时创建两个文件并启动定时器。退出时模块依次移除 `reset`、`stats` 和目录，随后删除定时器。两个回调都读到预期的值时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_procnet",
    "arguments": [13],
    "heap": {"size": 16384, "fill": 165},
    "jiffies": 1003,
    "tick_hz": 250,
    "module_timers": {
      "size": 40,
      "poison_delta": 0,
      "items": [{"pernet_offset": 4328, "function": "update", "initial": "zero"}]
    },
    "driver_registrations": [
      {"pernet_subsys": "spaces", "init": "start", "exit": "stop",
       "net_size": 4480, "proc_net_offset": 248},
      {"proc_net_mkdir": "demo", "parent": "0x48001000", "directory": "0x48002000"},
      {"proc_create_net_single": "stats", "parent": "0x48002000",
       "mode": 420, "show": "show_stats", "data": 0, "file": "0x48003000"},
      {"proc_create_net_single": "reset", "parent": "0x48002000",
       "mode": 292, "show": "show_reset", "data": 3, "file": "0x48004000"}
    ]
  }
}
```

- 按调用顺序把 [`proc_create_net_single`](https://github.com/torvalds/linux/blob/v6.12/fs/proc/proc_net.c#L198-L212) 记录紧跟在网络目录之后。`parent` 必须是该目录的非零句柄。执行器会核对单个名称、权限位（420 即八进制 0644）、父目录、模块内的 `show` 函数地址和 `data` 参数。`file` 是独立的未映射句柄，创建失败时为零。移除目录前须按名称删除成功创建的文件。不会访问宿主文件或调用 `show`。
- LP64 下，可把一个 `module_timers` 条目的 `timer` 换成 `pernet_offset`。这是清零的命名空间内按 8 字节对齐的正偏移。整个 40 或 56 字节的定时器必须放得下，并避开 `proc_net` 指针。回调函数属于注册该命名空间的模块。定时器在注册时绑定。它仍在队列中或链表已损坏时，执行器会阻止释放。正常释放后，`attached` 为假，`address` 为零，仍可查看最后的到期值。时间保持不变，不触发定时器回调。
- 使用 `--driver-layouts` 准备实际模块时，可用 `"pernet_member":"can.stattimer"` 指定 [CAN 统计定时器](https://github.com/torvalds/linux/blob/v6.12/net/can/af_can.c#L741-L786)。脚本支持 `struct net` 的直接成员和一层内嵌结构。它会逐层核对 BTF 的字段类型、宽度与边界，输出 `pernet_offset`。若同时填写偏移，数值必须一致。函数名用实际模块符号，例如 `can_stat_update`。模块使用拆分 BTF 时须提供配套内核和 `--module-btf`。
- 若要模拟第一个文件创建失败，把参数改为 14，第一个 `file` 改为零，定时器大小改为 56。保留示例的其他字段并使用参数 15，可检查初始化回调删除两个文件、取消定时器后返回 -12。两种路径都应释放全部分配。

### 执行依赖模块中仅有退出回调的网络命名空间操作

将配置保存为 `netns.json`。构建 `NeverDLinuxKernelFixtures` 后，选用同一架构的两个模块。下面用 `X64`，也可以把两个文件名中的前缀一同换成 `AArch64`。主模块和 `mac` 故意定义了同名回调，便于检查执行时是否选对了模块。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "core", "symbol": "init_module",
    "cleanup": true, "cpu": {"backend": "unicorn"},
    "dependency_ids": ["mac"], "dependency_lifecycle": ["mac"],
    "share_imports": true, "heap": {"size": 4096, "fill": 165},
    "import_data": {"init_net": {"size": 4096, "writable": true}},
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"dependency_id": "mac", "pernet_device": "namespaces", "exit": "depart"},
      {"dependency_id": "mac", "class": "device_class", "errno": 0},
      {"dependency_id": "mac", "netdevice_notifier": "listener",
       "callback": "observe", "errno": 0},
      {"dependency_id": "mac", "genl_family": "family", "name": "net_sample",
       "version": 1, "module_offset": 96, "id": 37, "errno": 0}
    ]
  },
  "run": {"instruction_quantum": 1}
}
```

```sh
fixtures=build/unittests/emulation/kernel-fixtures
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options netns.json --import-provider "mac=$fixtures/X64-netns-O2.ko" \
  "$fixtures/X64-netns_user-O2.ko"
```

五次暂停时，活动注册数依次是 0、4、4、4、0。主模块清理时把 `init_net` 的首个字写成 41。依赖模块清理时按相反顺序注销对象，最后由它的 `depart` 把这个字加到 42。最终报告中的四条记录应依次显示注销次序 4、3、2、1，第一条记录的 `rtnl_pairs` 是 `"0x1"`。

对于只有 `exit` 的 LP64 `pernet_device` 或 `pernet_subsys`，例如 [802.15.4 的注册操作](https://github.com/torvalds/linux/blob/v6.12/net/ieee802154/core.c#L328-L387)，一起省略 `init`、`id_symbol`、`id`、`private_size` 和 `gen_offset`。操作表中其余回调、ID 指针和大小都必须为零。来宾需要可写的 `init_net` 和 16 字节的堆空间来保存链表头。[注册](https://github.com/torvalds/linux/blob/v6.12/net/core/net_namespace.c#L113-L132)时保留 `net.gen` 的原值，注销时先摘链再[执行退出回调](https://github.com/torvalds/linux/blob/v6.12/net/core/net_namespace.c#L156-L176)。

只允许在网络命名空间的退出回调中成对调用 `rtnl_lock` 和 `rtnl_unlock`，并且需要明确设置 `driver_policy.network_devices` 为 `none`。重复加锁、未加锁就解锁或持锁返回都会中止执行。此模型只包含一个网络命名空间，没有网络设备，不收发数据包，也不分发通知事件。

换用实际模块时，传入 `--driver-layouts` 和对应的 `--import-provider`，让准备脚本核对选定模块的操作表布局和重定位。示例中的 Generic Netlink 家族偏移和 ID 只适用于这组测试模块。

### 跟踪 arm64 的软中断禁用计数

将 `AArch64-softirq-O2.ko` 绑定为 `demo`。来宾两次禁用软中断处理，其中一次使用内联代码，然后恢复两次。确认抢占状态恢复后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bh",
    "arguments": [0, 8],
    "current_task": {"size": 4096, "bytes_hex": "00000000000000000000000001000000"},
    "driver_policy": {
      "need_resched": false,
      "softirqs": {"pending": 0, "preempt_count_offset": 8}
    }
  }
}
```

真实模块可通过 `--current-task` 推导 [arm64 计数器](https://github.com/torvalds/linux/blob/v6.1/arch/arm64/include/asm/thread_info.h#L21-L38)偏移（8 或 16）并设置空闲的重新调度标志。这里和下一个示例都要求非 RT 的进程上下文，没有待处理软中断和重新调度请求。[恢复助手](https://github.com/torvalds/linux/blob/v6.1/kernel/softirq.c#L347-L379)和 `__local_bh_disable_ip` 只接受步长 `0x200`。下溢、上溢、其他抢占状态或切换任务会停止调用。`enables` 和 `disables` 只统计实际进入助手的次数，内联指令不计入。

### 跟踪 i386 和 x86-64 的软中断禁用计数

将 `I386-softirq-O2.ko` 或 `X64-softirq-O2.ko` 绑定为 `demo`。来宾进行相同的嵌套计数检查，成功时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bh",
    "arguments": [0, 0],
    "per_cpu": {"size": 4096, "bytes_hex": "000000000000000000000080"},
    "import_data": {"__preempt_count": {"size": 4, "per_cpu_offset": 8}},
    "driver_policy": {"need_resched": false, "softirqs": {"pending": 0}}
  }
}
```

[x86 计数器](https://github.com/torvalds/linux/blob/v6.1/arch/x86/include/asm/preempt.h#L8-L25)是 `per_cpu` 中的 4 字节 `__preempt_count`。i386 相对 FS 寻址，x86-64 相对 GS 寻址。测试模块使用偏移 8，并将第 31 位置 1。报告包含实际来宾地址和两种助手的调用次数。

### 下半部屏蔽与自旋锁、读写锁

将 `I386-softirq-O2.ko` 或 `X64-softirq-O2.ko` 绑定为 `demo`。来宾会嵌套加锁、尝试取得已占用的锁，再逐一解锁。核对锁字和计数后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_bh_locks",
    "arguments": [513, 8],
    "per_cpu": {"size": 4096, "bytes_hex": "000000000000000000000080"},
    "import_data": {"__preempt_count": {"size": 4, "per_cpu_offset": 8}},
    "driver_policy": {
      "need_resched": false,
      "softirqs": {"pending": 0, "lock_offset": 513}
    },
    "spinlock_layout": "qspinlock",
    "rwlock_layout": "qrwlock"
  }
}
```

根据模块编译时的 [SOFTIRQ_LOCK_OFFSET](https://github.com/torvalds/linux/blob/v6.12/include/linux/preempt.h#L155-L163) 设置 `lock_offset`。开启 `CONFIG_PREEMPT_COUNT=y` 时填 513，关闭时填 512。示例中来宾的第一个参数也要使用相同值。arm64 请沿用上文的 `current_task` 和 `preempt_count_offset` 设置，省略 `per_cpu` 和 `import_data`。如果 x86 模块没有导入 `__preempt_count`，可用 `softirqs.per_cpu_offset` 指定 `per_cpu` 中单独预留的四字节槽。

上述配置支持所选布局的[自旋锁](https://github.com/torvalds/linux/blob/v6.12/include/linux/spinlock_api_smp.h#L114-L165)和[读写锁](https://github.com/torvalds/linux/blob/v6.12/include/linux/rwlock_api_smp.h)导入 `_raw_*_lock_bh`、`_raw_*_unlock_bh`。锁和计数一同更新。`_raw_spin_trylock_bh` 遇到忙锁时返回零，锁与计数都保持原值，报告记录一次屏蔽和一次恢复。报告只统计模型处理的调用，内联操作请查看来宾计数。不支持待处理的软中断、重新调度和 RT 布局。

### 读取驱动、总线或设备类名称

把 `X64-device_names-O2.ko` 绑定为 `demo`。这个独立模块检查名称的选择顺序，成功时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_name",
    "arguments": [0],
    "device_name_layout": {"driver": 16, "bus": 8, "class": 24}
  }
}
```

三个数字分别是 `struct device` 中互不重叠、按指针宽度对齐的字段字节偏移。示例值来自这个测试模块。对 `I386-device_names-O2.ko` 请依次使用 8、4、12。真实模块可以在选项文件中将 `device_name_layout` 设为 `"btf"`，并向 `prepare_linux_kernel.py` 传入 `--driver-layouts`。脚本会检查直接导入、三个指针的类型，以及每个所指结构开头的 `const char *name` 字段。缺少 BTF 时，可从相同的构建中取得三个偏移并省略 `--driver-layouts`。

[Linux 的 `dev_driver_string`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L2249-L2267) 按驱动、总线、设备类的顺序选择第一个存在的对象。服务只读取这条路径，直接返回该对象的来宾名称指针，即使它是空指针。若三个对象均不存在，则返回指向只读空字符串的稳定指针。使用结果期间，设备、相关对象和名称都应保留在来宾内存中。这个操作不会注册或绑定驱动。

### 分配并复用小整数 ID

将 `I386-ida-O2.ko`、`X64-ida-O2.ko` 或 `AArch64-ida-O2.ko` 绑定为 `demo`。示例占满闭区间 2 到 3，检查 `-ENOSPC`，释放后重新取得 2，再用第二个分配器验证内联 ID 的上限，最后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_ids",
    "arguments": [0],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27
  }
}
```

[`ida_alloc_range` 和 `ida_free`](https://github.com/torvalds/linux/blob/v6.1/lib/idr.c#L345-L501) 更新来宾 IDA 偏移 8 处带标记的值。i386 可内联存放 0 到 30，x86-64 和 arm64 可存放 0 到 62。请求上限可以更大，但首个可分配 ID 必须能内联存放。请求范围耗尽时返回 `-ENOSPC`。若分配需要额外位图或节点，或者来宾释放未分配的非负 ID，执行会停止。`ida_destroy` 清空内联值并保留锁和标志。标记位移的选择见下文。

### 检查空 ID 分配器和 XArray

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_array_cleanup",
    "arguments": [0, 27],
    "spinlock_layout": "qspinlock",
    "xarray_mark_shift": 27
  },
  "run": {"limits": {"instructions": 10000}}
}
```

本例调用 [`ida_destroy`](https://github.com/torvalds/linux/blob/v6.1/lib/idr.c#L513) 后返回 `0x2A`。改为 `"arguments": [2, 27]` 可检查 [`xa_destroy`](https://github.com/torvalds/linux/blob/v6.12/lib/xarray.c#L2108)。这两个例子使用了可写、已经初始化的空对象。i386 和 LP64 布局的起始字段均为未上锁的 4 字节 qspinlock，标志在偏移 4，偏移 8 的头指针为空。`xa_destroy` 要求数组为空，IDA 也可以包含上文所述的内联值。遇到已加锁对象、异常标志或节点指针时会停止执行。

按目标构建的[标记定义](https://github.com/torvalds/linux/blob/v6.12/include/linux/xarray.h#L252-L262)和配置填写 `xarray_mark_shift`。5 到 29 可以容纳控制位和三个标记位。示例值 27 仅适用于对应的构建。提供位移后，`--driver-layouts` 会检查 BTF 中的字段和锁类型。仅凭字段偏移无法推断宏值。

若模块包含静态初始化的 [IDA](https://github.com/torvalds/linux/blob/v6.12/include/linux/idr.h#L230-L234)、[IDR](https://github.com/torvalds/linux/blob/v6.12/include/linux/idr.h#L32-L36) 或用于分配的 XArray，可以提供模块中的根对象名来读取位移。下例假设 GNSS 基础配置已指定注册记录和堆。

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$KERNEL" --xarray-root gnss_minors \
  --options gnss-base.json gnss.ko > gnss.json
```

`--xarray-root` 自动启用 `--driver-layouts`。重复指定时，所有对象的位移必须一致。命令要求符号唯一、存储可写且在文件中有初值。i386 须显式指定 `"spinlock_layout":"qspinlock"`，IDA 或 XArray 占 12 字节，IDR 占 20 字节。x86-64 和 arm64 的对应大小为 16 与 24 字节。锁和根指针必须为零，分配标志必须正确，空闲标记必须能唯一确定。IDR 还要求下一编号为零。检查使用 `relocs --json`。其中 `section` 是重定位表名，`target_section` 由 ELF `sh_info` 指定，`addr` 是目标节内的偏移。可能覆盖根对象的重定位会被拒绝。若根对象仅在运行时初始化，或分配策略不含空闲标记，仍需按目标构建提供位移。

### 检查是否需要重新调度

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_reschedule",
    "driver_policy": {"need_resched": false}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

显式声明 `need_resched=false` 后，`__cond_resched` 和 i386、x86-64 的[动态调用入口](https://github.com/torvalds/linux/blob/v6.1/kernel/sched/core.c#L7945-L7966) `__SCT__cond_resched`、`__SCT__might_resched` 返回零。本例的来宾返回值为 `0x2A`。省略声明时遇到调用就会停止。不支持切换任务。`flush_workqueue`、[`__flush_workqueue`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L3647) 和 [`drain_workqueue`](https://github.com/torvalds/linux/blob/v6.1/kernel/workqueue.c#L2759-L2808) 只允许在已声明、仍存活且没有待处理工作项的队列上返回。若队列有待处理工作，执行会停止并保留工作项。这三种调用都不会释放队列。

### 注册协议处理器并运行头部初始化函数

两种架构均可使用 `protocol-O2.ko` 样例。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_header",
    "arguments": [0],
    "random_bytes_hex": "F0",
    "driver_registrations": [
      {"lowpan_nhc": "old_header", "next_header": 17, "id_setup": "setup_id", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[旧版 6LoWPAN 接口](https://github.com/torvalds/linux/blob/v5.15/net/6lowpan/nhc.c#L181-L213)在注册时调用模块自身的 ID 初始化函数。96 字节的 LP64 对象必须指向指定函数，并为 ID 和掩码提供两个不同的可写字节。执行器会检查下一协议头编号和长度 1。回调在来宾 CPU 中运行，共享原有的指令预算。回调可以调用辅助函数消耗已声明的输入。报告包含 `id_setup_address`，只有回调返回后才将 `setup_returned` 设为真。回调中断时，注册记录仍待处理。该例返回 42。要测试[新版接口](https://github.com/torvalds/linux/blob/v6.12/net/6lowpan/nhc.c#L133-L158)，传入 `[1]`，改用 `"lowpan_nhc":"header"` 并去掉 `id_setup`。此时 ID 直接保存在 48 字节的对象里。

[PPP deflate](https://github.com/torvalds/linux/blob/v6.12/drivers/net/ppp/ppp_deflate.c#L570-L591) 的主注册项使用 `"ppp_compressor":"ppp_deflate","protocol":26`，草案版本另用一条协议号为 24 的记录。`tty_ldisc` 指定[终端线路规程](https://github.com/torvalds/linux/blob/v6.12/include/linux/tty_ldisc.h)对象和编号 `number`，`sock_diag` 指定处理器和地址族 `family`。NeverD 从来宾内存核对编号，并按支持的压缩器和诊断对象布局检查所属模块。相同种类的活动记录不得重复占用编号。`rtnl_link` 和 `rate_control` 需要操作表对象和 `errno`。这些调用跟踪注册和注销，不会发送数据包或打开套接字。

### 注册电源管理通知器

[系统电源管理通知链](https://github.com/torvalds/linux/blob/v6.1/kernel/power/main.c#L69-L78)和 [CPU 电源管理通知链](https://github.com/torvalds/linux/blob/v6.1/kernel/cpu_pm.c#L64-L91)各支持一个活动的来宾 `notifier_block`。注册和注销时都要求回调地址与指定函数一致，且 `next` 为空。`--driver-layouts` 可从重定位推导省略的静态回调。两条链可使用同一回调。回放只跟踪对象的生命周期，不挂起 CPU 或发送电源事件。

将 `I386-modrequest-O2.ko`、`X64-modrequest-O2.ko` 或 `AArch64-modrequest-O2.ko` 绑定为 `demo`。来宾注册两个通知器，调用双参数 AMBA 接口，然后逆序注销并返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_power_notifiers",
    "arguments": [0],
    "driver_registrations": [
      {"pm_notifier":"suspend_nb","callback":"power_event","errno":0},
      {"cpu_pm_notifier":"cpu_nb","callback":"power_event","errno":0},
      {"bus":"amba","driver":"monitor","errno":0}
    ]
  }
}
```

### 注册 Netlink 通知器

将 `I386-notifier-O2.ko`、`X64-notifier-O2.ko` 或 `AArch64-notifier-O2.ko` 绑定为 `demo`。来宾注册并移除一个通知器，随后返回 42。同一个测试模块的另一处入口引用了 `pci_bus_type`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_netlink",
    "arguments": [0],
    "import_kinds": {"pci_bus_type": "opaque"},
    "driver_registrations": [
      {"netlink_notifier": "observer", "callback": "changed", "errno": 0}
    ]
  }
}
```

[Netlink 注册与注销](https://github.com/torvalds/linux/blob/v6.1/net/netlink/af_netlink.c#L2629-L2638)使用独立的阻塞通知链。两次操作都会检查重定位后的 `notifier_block`、可执行回调和空的 `next`。`--driver-layouts` 可推导回调。执行时不投递 Netlink 消息或宿主通知。

### 注册网络设备通知器

[网络设备通知器注册](https://github.com/torvalds/linux/blob/v6.12/net/core/dev.c#L1661-L1730)可能重放已有设备的事件。将 `driver_policy.network_devices` 设为 `none`，在空链上注册单个通知器。注册和注销时都检查后继指针为空、回调属于模块。不会分发通知，也不读取宿主网络接口。
[`notifier_block`](https://github.com/torvalds/linux/blob/v6.12/include/linux/notifier.h#L51-L55) 在 i386 上占 12 字节，在 x86-64 和 arm64 上占 24 字节。i386 可用 `--driver-layouts` 根据结构起始处的重定位项取得回调。将对应架构的 `modrequest-O2.ko` 样例绑定为 `demo`，本例的优先级为 17，返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_netdev_notifier",
    "arguments": [0],
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"netdevice_notifier":"net_observer","callback":"network_event","errno":0}
    ]
  }
}
```

### 注册 IPv4 和 IPv6 地址通知器

将对应架构的 `modrequest-O2.ko` 绑定为 `demo`。这个例子依次注册三个独立的通知块，随后按逆序注销。它们可以共用回调函数。NeverD 在注册和注销时都会核对回调地址和空的 `next` 指针。同一条链上重复注册活动通知块，或将同一块同时挂在两条链上，都会停止执行。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_address_notifiers",
    "arguments": [0],
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"netdevice_notifier":"net_observer","callback":"network_event","errno":0},
      {"inetaddr_notifier":"ipv4_observer","callback":"network_event","errno":0},
      {"inet6addr_notifier":"ipv6_observer","callback":"network_event","errno":0}
    ]
  }
}
```

[IPv4](https://github.com/torvalds/linux/blob/v6.12/net/ipv4/devinet.c#L1404-L1414) 和 [IPv6](https://github.com/torvalds/linux/blob/v6.12/net/ipv6/addrconf_core.c#L86-L96) 各自使用独立的通知链，注册时不会重放已有设备。只需这两条链时，将参数改为 7，删去第一条记录和 `driver_policy`。执行期间不收发数据包，不枚举网卡，也不触发地址变更事件。`--driver-layouts` 可以从重定位和匹配的通知块布局中解析静态回调。

### 分配平台设备

在 x86-64、arm64 或 i386 上调用 `platform-O2.ko` 的 `guest_platform`。来宾分配 `sensor`，提交两个资源，添加设备，再注销设备并返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform",
    "arguments": [0],
    "driver_registrations": [
      {"platform_device":"sensor","id":-1,"device":"0x4B000000",
       "resources":"guest_resources","resource_count":2,
       "resource_errno":0,"add_errno":0}
    ]
  }
}
```

名称和编号必须与 `platform_device_alloc` 的参数一致。编号 −1 表示不使用编号，−2 表示自动分配。`device` 是唯一、对齐且未映射的句柄。要模拟分配失败，设为 0 并去掉资源和错误字段，调用返回 NULL。

调用 [`platform_device_add_resources`](https://github.com/torvalds/linux/blob/v7.0/drivers/base/platform.c#L597-L625) 时，指定模块中完整的 `struct resource` 数组符号和元素个数。默认元素大小在 LP64 为 64 字节，在 i386 为 32 字节。若 Android 的布局多出四个 64 位保留字段，填写 `"resource_size":96`。i386 使用 64 位资源地址时填写 `"resource_size":40`。每次分配只接受一次资源复制请求。报告记录数组地址和有符号的 `resource_status`。`resource_errno` 设为 12 可模拟复制失败。若要让后续添加设备失败，改用 1 至 4095 的 `add_errno`。仅当来宾调用 `platform_device_add` 时，报告才包含 `add_status`。

设备添加成功后，来宾可以调用 [`platform_device_unregister`](https://github.com/torvalds/linux/blob/v7.0/drivers/base/platform.c#L774-L787)，也可以先调用 `platform_device_del`，再调用 `platform_device_put`。删除会记录 `"deleted":true`，引用和名称映射保留到释放时。添加失败时直接调用 `platform_device_put`。释放前，设备计入活动记录。使用错误句柄、重复添加或释放方式不匹配都会停止执行。不透明的 `device` 句柄不提供可读字段。单独分配设备不会触发总线探测、预留 I/O 资源或访问宿主设备。

### 读取平台设备名称

一些驱动用 `pdev->name` 为资源命名。将 `name_pointer` 设为 `true` 并省略 `device`，由运行环境分配访客地址。此选项仅用于 `platform_device_alloc`。`*-region-O2.ko` 的 `guest_platform_name` 会读取名称、添加设备再注销，返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_name",
    "arguments": [0],
    "import_kinds": {"ioport_resource": "opaque"},
    "driver_registrations": [
      {"platform_device": "sensor", "id": -1, "name_pointer": true}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

每条名称声明占用 `memory_limit` 中的 4096 字节。只读页以 NUL 结尾的名称开头，末尾按访客指针宽度存放指向该名称的指针，其余字节补零。指针是设备的首个字段，报告中的 `device` 指向该字段。下一页保持未映射。读取设备后续字段或写入名称都会停止执行。`platform_device_put` 和 `platform_device_unregister` 都会撤销映射。释放后报告仍保留 `device` 和 `name_address`，方便排查问题。

### 注册后读取平台设备

选择目标架构的 `platform-O2.ko`。夹具在 `platform_device_add` 后读取两个小端 32 位整数 161 和 43，注销设备后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_added_view",
    "arguments": [0],
    "driver_registrations": [
      {"platform_device": "sensor", "id": 1, "added_prefix_hex": "a10000002b000000"}
    ]
  }
}
```

`added_prefix_hex` 只填写已知的来宾结构体前缀，长度须为指针宽度的整数倍，最大 4096 字节。此配置与 `device`、`name_pointer` 和设置阶段的失败注入互斥。添加成功后才在只读页尾映射这些字节，紧随其后的页面保持未映射。`platform_device_del` 和 `platform_device_unregister` 都会撤销访问。报告保留 `added_prefix_size` 和 `prefix_mapped`。执行器不自动调用探测函数，也不补造指针指向的内容。

### 通过描述符注册平台设备

`platform-O2.ko` 的 `guest_platform_full` 返回 42。执行器核对 [`platform_device_info`](https://github.com/torvalds/linux/blob/v7.0/include/linux/platform_device.h#L105-L123) 中的名称、编号、资源指针和数量。父设备、固件节点、节点复用标志、附加数据及长度、DMA 掩码和属性均须为空或零。没有资源的描述符可省略 `resources`、`resource_count` 和 `resource_size`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_full",
    "arguments": [0],
    "driver_registrations": [
      {"platform_device_full":"sensor","id":-1,"device":"0x4B000000",
       "resources":"guest_resources","resource_count":2,"errno":0}
    ]
  }
}
```

`platform_device_register_full` 成功时返回声明的句柄，退出时调用 `platform_device_unregister`。模拟失败时，`device` 设为 0，`errno` 设为正错误号，来宾收到编码后的错误指针。一次调用消耗一条记录。

### 注册静态平台设备和驱动

独立运行 x86-64 或 arm64 模块时，`--driver-layouts` 会用配套内核 BTF 的 `struct platform_driver` 检查 `bus: "platform"` 和 `platform_drivers`。嵌入的 `device_driver` 必须完整位于对应结构内。模块中指定的每个驱动对象都必须与 `platform_driver` 大小相同，批量注册还会核对指针数组长度。请填写驱动对象本身的符号。初始化和清理代码也可能同时引用设备状态指针，后者大小不同。来宾在注册和注销时还会核对实际传入的地址。

只有一次直接注册时，可写 `{"bus":"platform","errno":0}` 并省去 `driver`。
启用 `--driver-layouts` 后，工具要求只有一个注册调用点，且模块中只有一个已初始化、
可写、大小与内核类型一致的候选对象。工具还会核对 `probe` 重定位指向本地函数，
`driver.name` 指向只读数据中的短可打印名称。校验不通过、多驱动注册、链接运行和
i386 都需要显式填写对象名。工具不会替换已给出的名字。

下面的精简夹具直接使用显式输入，不查询 BTF。

`platform-O2.ko` 的 `guest_platform_groups` 先后注册一个设备、一对设备和一对驱动，最终返回 42。三种调用均适用于 i386、x86-64 和 arm64。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_groups",
    "arguments": [0],
    "driver_registrations": [
      {"platform_devices":["standalone"],"errno":0},
      {"platform_devices":["left","right"],"array":"panels","errno":0},
      {"platform_drivers":["sensor","hub"],"array":"drivers","errno":0}
    ]
  }
}
```

不指定 `array` 时，`platform_devices` 只列出传给 `platform_device_register` 的一个模块对象。指定 `array` 时，写入传给 [`platform_add_devices`](https://github.com/torvalds/linux/blob/v7.0/drivers/base/platform.c#L514-L528) 的指针数组符号。[`__platform_register_drivers`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/platform.c#L966-L1000) 必须指定数组，且所属模块须为 `__this_module`。允许来宾在初始化期间填充数组。调用时的数量和前 1 至 64 个指针须与声明的符号及顺序一致。

整组共用一个返回值，占用一条活动记录，最后一个成员注销后才释放。`unregister_order` 按成员列出注销序号，零表示尚未注销。设备逐个注销。`platform_unregister_drivers` 再次核对数组，按逆序注销驱动。整组调用失败时没有活动成员。不会触发探测或移除回调。

### 初始化空的可伸缩哈希表

将 `X64-rhashtable-O2.ko` 或 `AArch64-rhashtable-O2.ko` 绑定为 `demo`。来宾验证初始桶数组与工作项，销毁表后返回 42。报告保留 16 个桶、以 32 位字计的键长 2、种子 `0x44332211`，并记录堆的一次分配和一次释放。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_table",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "random_bytes_hex": "11223344",
    "driver_registrations": [
      {"rhashtable": "cells", "params": "fixed",
       "hash_function": "0x4D003000", "resize_function": "0x4D004000",
       "work_size": 32, "work_shift": 5}
    ]
  }
}
```

用两个独立的模块符号指定全零的 `rhashtable` 和 40 字节的 `rhashtable_params`。固定长度键的初始桶数和键长单位遵循 [Linux 6.1 的初始化规则](https://github.com/torvalds/linux/blob/v6.1/lib/rhashtable.c#L904-L1019)。仅支持 LP64 下最多 4096 个平铺桶。每张表需要四字节随机输入和足够的来宾堆。默认哈希函数和调整大小函数的标识是两个不同的未映射地址，执行时不会调用它们。暂不支持自定义回调。

`--driver-layouts` 校验两个符号及嵌套 BTF 布局，补入 `work_size`（32 或 48 字节）。请按目标内核的 `WORK_OFFQ_POOL_SHIFT` 设置 `work_shift`（5 或 21）。含 `alloc_tag` 的布局不受支持。直到 `rhashtable_destroy` 执行时，表必须保持为空且内容不变。修改表头或桶、直接 `kfree` 或重复销毁都会停止执行。当前范围不含插入、扩容和后台工作。

### 管理来宾跟踪实例的引用

将 `I386-trace-O2.ko`、`X64-trace-O2.ko` 或 `AArch64-trace-O2.ko` 绑定为 `demo`。模块取得一个引用，启用 `guest` 系统的全部事件，再停用 `idle` 事件并释放引用。示例返回 42，两条事件选择都报告 `consumed: true`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_trace",
    "arguments": [1],
    "driver_registrations": [
      {"trace_array": "demo", "systems": "guest", "instance": "0x4D001000",
       "events": [
         {"system": "guest", "enable": true, "errno": 0},
         {"system": "guest", "event": "idle", "enable": false, "errno": 0}
       ]}
    ]
  }
}
```

每个不同的实例名对应一次 `trace_array_get_by_name`。使用[单参数接口](https://github.com/torvalds/linux/blob/v6.1/include/linux/trace.h#L36-L38)时省略 `systems`，本夹具传入参数 0。使用[双参数接口](https://github.com/torvalds/linux/blob/v6.12/include/linux/trace.h#L46-L48)时填写实际的系统列表字符串。第二个参数为空指针时填写 `null`，夹具传入参数 2。`instance` 是独立、未映射、按 8 字节对齐的句柄。填 0 表示获取失败，此时不能提供 `events`。

可选的 `events` 按调用顺序列出 1 至 64 次 [`trace_array_set_clr_event`](https://github.com/torvalds/linux/blob/v6.1/kernel/trace/trace_events.c#L1063-L1085) 操作。省略 `event` 表示整个系统。匹配一次就消费一条并返回 `errno` 的相反数，`errno` 范围为 0 至 4095。未声明或参数不符时停止，不消费该条目。`trace_array_put` 只释放一次来宾引用。这些操作不采集跟踪缓冲区，也不配置宿主跟踪。

### 回放单路供电调用

将 `I386-supplies-O2.ko`、`X64-supplies-O2.ko` 或 `AArch64-supplies-O2.ko` 绑定为 `demo`。驱动先给 `vdd` 设置电压范围和负载，启用后读到 1.8 V，然后停用并释放句柄。样例完成七次调用，返回 `0x2A`，没有剩余引用。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_supplies",
    "arguments": ["0x1230"],
    "regulators": {
      "transactions": [
        {"op":"devm_regulator_get_optional","device":"0x1230","supply":"vdd","consumer":33},
        {"op":"regulator_set_voltage","consumer":33,"min_uV":1780000,"max_uV":1820000},
        {"op":"regulator_set_load","consumer":33,"load_uA":8000},
        {"op":"regulator_enable","consumer":33},
        {"op":"regulator_get_voltage","consumer":33,"value":1800000},
        {"op":"regulator_disable","consumer":33},
        {"op":"devm_regulator_put","consumer":33}
      ]
    }
  }
}
```

独立模块不填 `kernel_id`，用 `regulators` 依次记录 1 至 4096 次调用。[单路消费者](https://github.com/torvalds/linux/blob/v6.12/include/linux/regulator/consumer.h)和 `regulator_bulk` 各自记录调用顺序和引用。

- `initial` 最多借入 4096 个句柄，例如 `[{"consumer":88,"enabled":1}]`。初始启用次数默认为零，最多 4096。模块不能释放借入的句柄。
- `regulator_get`、`regulator_get_optional`、`regulator_get_exclusive` 及其 `devm_` 版本核对设备指针和电源名。只有非托管接口允许设备指针为零。成功时填唯一的非零 `consumer`，失败时填 1 至 4095 的 `errno`。独占获取成功时可以用 `"enabled":1` 继承一次启用引用。
- `regulator_set_voltage` 使用 `min_uV` 和 `max_uV`。`regulator_set_current_limit` 使用 `min_uA` 和 `max_uA`。`regulator_set_load` 使用 `load_uA`。这些参数限非负的 32 位有符号数。`regulator_get_voltage`、`regulator_get_current_limit` 的 `value` 分别以微伏、微安为单位。`regulator_is_enabled` 单独记录设备状态 0 或 1。读取失败用 `errno` 代替 `value`。
- `regulator_enable` 成功时增加一次引用，`regulator_disable` 成功时减一次。`regulator_put` 和 `devm_regulator_put` 要求获取方式匹配，且已归还所有启用引用。
- [托管接口](https://github.com/torvalds/linux/blob/v6.12/drivers/regulator/devres.c) `devm_regulator_get_enable`、`devm_regulator_get_enable_optional` 和 `devm_regulator_get_enable_read_voltage` 不填写消费者指针。最后一个成功时还需指定电压读数 `value`。每次成功都保留一个已启用的消费者，计入报告的 `live` 和 `enabled`，直到会话结束。回放不改动宿主机供电状态。

### 回放批量供电调用

将 `I386-regulators-O2.ko`、`X64-regulators-O2.ko` 或 `AArch64-regulators-O2.ko` 绑定为 `demo`。这个独立模块一次申请两路电源。启用时两个 `ret` 分别写入 `-5` 和 `-22`，函数返回第一个错误。整组仍处于停用状态，驱动可以直接释放它。两个消费者指针清零后，样例返回 `0x2C`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_regulators",
    "arguments": ["0x1230", 1, 0],
    "regulator_bulk": {
      "layout": "supply-consumer-load-ret",
      "transactions": [
        {"op":"regulator_bulk_get","group":"aux","device":"0x1230",
         "supplies":[{"name":"vdd","consumer":33},
                     {"name":"vcc","consumer":34,"init_load_uA":350}]},
        {"op":"regulator_bulk_enable","group":"aux","errors":[5,22]},
        {"op":"regulator_bulk_free","group":"aux"}
      ]
    }
  }
}
```

`prepare_linux_kernel.py --driver-layouts` 可以根据 BTF 补齐 [regulator_bulk_data](https://github.com/torvalds/linux/blob/v6.12/include/linux/regulator/consumer.h) 的布局。带类型信息的模块可加 `--module-btf`。手动填写时，三字段结构选 `supply-consumer-ret`。若 `init_load_uA` 位于消费者指针之前，选 `supply-load-consumer-ret`，位于之后则选 `supply-consumer-load-ret`。只有四字段结构可以填写初始负载，默认值为零。

- 不填 `kernel_id`，按顺序记录 1 至 4096 次调用。每次 `regulator_bulk_get`、`devm_regulator_bulk_get` 或 `devm_regulator_bulk_get_exclusive` 给一组 1 至 64 路电源命名，累计最多 4096 路。设备、名称、顺序和非负初始负载必须与来宾一致。每个成功的位置都需要唯一的非零消费者句柄。
- 申请失败时填入 1 至 4095 的 `errno`。`failed_index` 从零计数，默认零。只为此前成功的位置填写句柄。回滚后这些指针值仍可见，整组无有效引用。成功申请后，后续操作必须使用原数组和原消费者指针。
- `regulator_bulk_enable` 的 `errors` 按顺序记录每路的非负错误码，默认全零。只有全部成功才增加整组的启用计数。`regulator_bulk_disable` 返回错误时计数不变。`regulator_bulk_free` 只接受已停用的非托管组。报告中的 `regulator_bulk.live` 是有效组数，`enabled` 是各组尚未配对的启用次数之和。托管句柄保留至会话结束。回放不操作真实电源，也不启动异步工作。

### 回放设备运行时电源管理调用

把 `I386-runtime_pm-O2.ko`、`X64-runtime_pm-O2.ko` 或 `AArch64-runtime_pm-O2.ko` 加载为 `demo`。驱动给已挂起的设备启用运行时电源管理，恢复设备，归还引用并推迟一次自动挂起。另一次恢复失败后，来宾代码自行归还引用，把设备状态改回活动，然后禁用运行时电源管理。入口返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_runtime_pm",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":0},
    "runtime_pm": {
      "layout": {"usage_count":4,"disable_depth":8,"runtime_status":12,"last_status":16,"runtime_error":20},
      "transactions": [
        {"op":"__pm_runtime_set_status","device":"0x60000000","status":2},
        {"op":"pm_runtime_enable","device":"0x60000000"},
        {"op":"__pm_runtime_resume","device":"0x60000000","flags":4,"usage":0},
        {"op":"__pm_runtime_idle","device":"0x60000000","flags":4,"usage":2},
        {"op":"__pm_runtime_suspend","device":"0x60000000","flags":12,"defer":true},
        {"op":"pm_runtime_get_if_active","device":"0x60000000","ignore_usage_count":false},
        {"op":"pm_runtime_get_if_active","device":"0x60000000","ignore_usage_count":true},
        {"op":"__pm_runtime_suspend","device":"0x60000000","flags":0,"usage":0},
        {"op":"__pm_runtime_resume","device":"0x60000000","flags":4,"errno":5,"latch_error":true},
        {"op":"__pm_runtime_set_status","device":"0x60000000","status":0,"usage":0},
        {"op":"__pm_runtime_disable","device":"0x60000000","check_resume":true}
      ]
    }
  }
}
```

独立模块可声明 1 至 4096 条有序调用，每条给出 `op` 和四字节对齐的来宾 `device` 地址。可选的 `usage` 在调用前核对引用计数。驱动内联的 `pm_runtime_get_noresume` 与 `pm_runtime_put_noidle` 直接读写同一份来宾内存。`pm_runtime_get_sync` 失败后保留引用，[恢复并取得引用的封装](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/include/linux/pm_runtime.h) 会在失败时归还引用。

布局采用相对于 `struct device` 起点的字节偏移。示例使用紧凑测试布局。真实模块用 `--driver-layouts` 核对直接导入，按选定的 BTF 推导偏移，可配合 `--module-btf` 使用模块类型。计数必须是四字节的 `atomic_t`，`disable_depth` 占 32 位字的最低三位，`runtime_status` 为四字节枚举。旧布局可省略不存在的 `last_status`，仍需指定 `runtime_error`。更新前检查全部目标的写权限，保留同一字中的其他位。

- `pm_runtime_enable` 和 `__pm_runtime_disable` 更新嵌套深度。后者须提供布尔值 `check_resume`。`__pm_runtime_set_status` 接受活动状态 0 或挂起状态 2。
- `__pm_runtime_resume`、`__pm_runtime_suspend` 和 `__pm_runtime_idle` 的 `flags` 低四位依次表示异步、不等待、增减引用、自动挂起。恢复操作不接受自动挂起标志。异步请求成功提交后保持当前状态。同步空闲或自动挂起在观测到推迟时可用 `defer:true`。
- 正整数 `errno` 表示同步回调失败。恢复失败时还须提供 `latch_error`，指定内核是否保留 `runtime_error`。[6.1](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/drivers/base/power/runtime.c) 与 [6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/drivers/base/power/runtime.c) 的错误处理存在差异。暂不支持挂起或恢复回调返回 `EACCES`。
- `pm_runtime_get_if_active` 的 `ignore_usage_count` 在[双参数接口](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/include/linux/pm_runtime.h)中填写布尔值，在[单参数接口](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/include/linux/pm_runtime.h)中填写 `"implicit"`。`pm_runtime_get_if_in_use` 只对已有引用的活动设备增加计数。它作为独立导入时只能与单参数接口配合使用。旧版内核将它内联为 `pm_runtime_get_if_active(dev, false)`。

模型适用于状态稳定、配置普通回调、无活动父设备或供应方依赖的设备，不实际运行回调、工作队列或计时器，不维护时间统计，也不控制硬件。未配对的释放、尚在切换的状态和未生效的回调观测会停止执行。报告给出 `transactions` 与 `consumed`。

### 回放 USB 接口电源管理

使用同一模块的 `guest_usb_pm` 入口。它先验证恢复失败后引用计数是否回滚，重试成功后交替使用同步和异步接口。来宾代码检查两个设备的内存，成功时返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_usb_pm",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":0},
    "monotonic_ns": "0x123456789abcdef0",
    "runtime_pm": {
      "layout": {
        "usage_count":16, "disable_depth":20, "runtime_status":24,
        "last_status":28, "runtime_error":32, "usb_interface_dev":16,
        "device_parent":8, "last_busy":40
      },
      "transactions": [
        {"op":"usb_autopm_get_interface","device":"0x60000010","usage":0,"errno":5,"latch_error":false},
        {"op":"usb_autopm_get_interface","device":"0x60000010","usage":0},
        {"op":"usb_autopm_get_interface_async","device":"0x60000010","usage":1},
        {"op":"usb_autopm_put_interface_no_suspend","device":"0x60000010","usage":2,"parent":"0x60000200"},
        {"op":"usb_autopm_get_interface_no_resume","device":"0x60000010","usage":1,"parent":"0x60000200"},
        {"op":"usb_autopm_put_interface_async","device":"0x60000010","usage":2,"parent":"0x60000200"},
        {"op":"usb_autopm_put_interface","device":"0x60000010","usage":1,"parent":"0x60000200"},
        {"op":"usb_autopm_get_interface_async","device":"0x60000010","usage":0},
        {"op":"usb_autopm_put_interface_no_suspend","device":"0x60000010","usage":1,"parent":"0x60000200"}
      ]
    }
  }
}
```

- 对[这些 USB 接口](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/driver.c)，`device` 填 `&intf->dev`。来宾传入 `intf`，两者相差 `usb_interface_dev` 字节，其余偏移均相对 `struct device`。`--driver-layouts` 可从 BTF 推断三个新增偏移。若接口内嵌的是另一份设备类型，脚本会逐一核对用到的字段。
- `usb_autopm_get_interface` 和 `usb_autopm_get_interface_async` 成功返回零，失败时归还本次获取的引用。`usb_autopm_put_interface` 可用 `defer` 表示推迟，也可提供同步空闲回调的 `errno`。异步获取和归还成功时只改引用计数，保留当前电源状态，不调度工作线程。
- `usb_autopm_get_interface_no_resume` 增加引用但不恢复设备。`usb_autopm_put_interface_no_suspend` 仅在计数为正时减一，不触发空闲处理。以上两项和所有 USB 归还操作都要指定 `parent` 并配置 `monotonic_ns`。模型按 `device_parent` 偏移核对 `intf->dev.parent`，再按 `last_busy` 偏移写父设备的 64 位 `power.last_busy`。指针不符时两个设备都保持原值，事务也不会被消耗。

### 回放自动挂起策略

把 `I386-runtime_pm-O2.ko`、`X64-runtime_pm-O2.ko` 或 `AArch64-runtime_pm-O2.ko` 加载为 `demo`。驱动因负延迟持有一次引用，禁止运行时电源管理后再持有一次。两次引用独立释放。入口返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_autosuspend",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":0},
    "runtime_pm": {
      "layout": {"usage_count":4,"disable_depth":8,"runtime_status":12,"last_status":16,"runtime_error":20,"autosuspend_delay":24},
      "transactions": [
        {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-1},
        {"op":"__pm_runtime_use_autosuspend","device":"0x60000000","use":true},
        {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":-7,"usage":1},
        {"op":"pm_runtime_forbid","device":"0x60000000","usage":1},
        {"op":"pm_runtime_forbid","device":"0x60000000","usage":2},
        {"op":"pm_runtime_allow","device":"0x60000000","usage":2},
        {"op":"pm_runtime_allow","device":"0x60000000","usage":1},
        {"op":"pm_runtime_set_autosuspend_delay","device":"0x60000000","delay":25,"defer":true},
        {"op":"__pm_runtime_use_autosuspend","device":"0x60000000","use":false},
        {"op":"pm_runtime_forbid","device":"0x60000000","usage":0},
        {"op":"pm_runtime_allow","device":"0x60000000","usage":1}
      ]
    }
  }
}
```

四个策略调用都需要 `layout.autosuspend_delay`，它指向 `runtime_error` 之后的四字节字段。这份扩展布局还约定从 `disable_depth` 起算的第 7 位是 `runtime_auto`，第 11 位是 `use_autosuspend`。使用 `--driver-layouts` 时，准备脚本核对 BTF 中的位偏移，支持无符号字和布尔存储。

- `delay` 是有符号 32 位毫秒数。只有 `use` 为真时负延迟才阻止挂起。切换到另一个负值不会重复计数。
- 改动任一设置都可能立即触发空闲处理。若设备活动、已启用且没有引用，`"defer":true` 表示正延迟尚未到期。其余符合条件的空闲处理立即完成。
- 重复调用 `pm_runtime_forbid` 或 `pm_runtime_allow` 不重复调整引用。禁止时可以恢复设备，允许时释放引用，后续的异步空闲处理留在回放范围之外。

策略调用假定回调成功，保留其他标志位。引用释放不配对或无法应用指定的延迟时停止执行。

### 回放复位控制调用

把 `I386-resets-O2.ko`、`X64-resets-O2.ko` 或 `AArch64-resets-O2.ko` 加载为 `demo`。驱动两次解除共享复位，再两次请求复位，随后发出复位脉冲。提供方返回 `-EIO`，脉冲计数回到零。入口返回 `0x2D`，一个托管句柄仍然有效。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_resets",
    "arguments": ["0x1230"],
    "reset_controls": {
      "get_abi": "booleans",
      "transactions": [
        {"op":"__devm_reset_control_get","device":"0x1230","connection":"bus","flags":3,"reset":33},
        {"op":"reset_control_deassert","reset":33},
        {"op":"reset_control_deassert","reset":33},
        {"op":"reset_control_status","reset":33,"status":0},
        {"op":"reset_control_assert","reset":33},
        {"op":"reset_control_assert","reset":33},
        {"op":"reset_control_reset","reset":33,"errno":5}
      ]
    }
  }
}
```

- 独立模块可以指定 1 到 4096 条有序的 `transactions`，以及最多 4096 个调用者借入的 `initial` 句柄。一个非零句柄对应一条有效复位线。范围限于单个消费者，不覆盖批量调用、重复获取同一有效句柄、设备自动清理或真实硬件。
- `__reset_control_get` 和 `__devm_reset_control_get` 根据模块的实际声明选择 `get_abi`。[Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/include/linux/reset.h) 的 `booleans` 依次传递共享、可选、已取得控制权三个布尔值。[Linux 6.13](https://github.com/torvalds/linux/blob/v6.13/include/linux/reset.h) 使用 `flags`。i386 的前三个参数走寄存器，其余参数走栈。两种声明都按 `device`、`connection`（最多 256 字节，省略表示空指针）、`index`（默认 0）和 `flags` 校验。`flags` 取 0 表示已释放的独占线，4 表示已取得控制权的独占线，1 表示共享线。可选时加 2。使用 `flags` 参数的托管接口还可加 8，获取共享线或取得独占线控制权时自动解除复位。成功时给出 `reset` 句柄，可选线缺失时给 0，失败时提供 1 到 4095 的正 `errno`。
- 初始记录如 `{"reset":7,"flags":1,"deassert_count":2}`。标志只能取 0、1 或 4。只有共享线允许非零的 `deassert_count` 或 `triggered_count`，两者上限均为 4096，不能同时非零。`reset_control_deassert` 和 `reset_control_assert` 对第一项做加减，`reset_control_reset` 和 `reset_control_rearm` 对第二项做加减。仅首次解除复位、最后一次请求复位或首次脉冲能返回提供方错误。脉冲失败时回退计数。
- 独占线使用 `reset_control_acquire` 和 `reset_control_release`。获取时遇忙填 `errno:16`，驱动已释放的线填 `errno:1`。`reset_control_status` 返回非负 `status` 或错误。`reset_control_put` 可归还空闲的非托管句柄。空指针调用成功且不改变状态。报告的 `consumed`、`live`、`acquired` 和两个共享计数只推进到实际名称和参数都匹配的调用。

### 回放时钟消费者调用

独立模块可用 `clocks` 按顺序回放驱动调用的[时钟接口](https://github.com/torvalds/linux/blob/v6.12/include/linux/clk.h)。把 `I386-clocks-O2.ko`、`X64-clocks-O2.ko` 或 `AArch64-clocks-O2.ko` 作为模块 `demo`。下例让 `clk_enable` 返回 `-EIO`，驱动随后撤销准备操作并释放句柄。函数返回 `0x2E`，8 条记录全部消费，存活句柄和引用计数均为零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_clocks",
    "arguments": ["0x1230"],
    "clocks": {
      "transactions": [
        {"op":"devm_clk_get_optional","device":"0x1230","connection":"bus","clock":33},
        {"op":"clk_round_rate","clock":33,"rate":24000001,"result":24000000},
        {"op":"clk_set_rate","clock":33,"rate":24000000},
        {"op":"clk_get_rate","clock":33,"rate":24000000},
        {"op":"clk_prepare","clock":33},
        {"op":"clk_enable","clock":33,"errno":5},
        {"op":"clk_unprepare","clock":33},
        {"op":"devm_clk_put","device":"0x1230","clock":33}
      ]
    }
  }
}
```

`transactions` 接受 1 至 4096 条记录，`op` 使用实际导入的函数名。报告显示总数 `transactions`、已消费数 `consumed`、存活句柄数 `live`、准备引用数 `prepared` 和启用引用数 `enabled`。调用与记录不符时停止，保留当前记录。

- `clk_get` 和 `clk_get_optional` 接受 `device` 和最多 256 字节的 `connection`。省略连接名表示传入空指针。[托管接口](https://github.com/torvalds/linux/blob/v6.12/drivers/clk/clk-devres.c) 使用 `devm_` 前缀且要求设备非零，还支持 `_prepared`、`_enabled` 和带有参数 `rate`（赫兹）的 `devm_clk_get_optional_enabled_with_rate`。若可选接口被内联，请记录实际导入名。成功时给出唯一的存活句柄 `clock`，可选时钟缺失时填零。失败时省略句柄，填写 1 至 4095 的 `errno`。
- `clk_prepare`、`clk_enable` 和 `clk_set_rate` 可指定 `errno`。启用成功前必须已准备时钟。用 `clk_disable` 和 `clk_unprepare` 对应释放显式引用。`clk_put` 释放非托管句柄，`devm_clk_put` 要求 `device` 与获取时相同，并释放获取时自动增加的引用。
- `clk_get_rate` 返回 `rate`。`clk_set_rate` 和 `clk_round_rate` 核对请求的 `rate`，其范围为客体的 `unsigned long`。取整成功时填非负的客体 `long` 值 `result`，失败时填 `errno`。每次读取的速率分别指定。
- 调用者预先持有的句柄写入 `clocks.initial`，最多 4096 个，例如 `[{"clock":7,"prepared":1,"enabled":1}]`。两个引用计数默认均为零，上限均为 4096。借用句柄不能通过 `put` 释放。`clk_is_match` 比较 `clock` 和 `other`，不同句柄可用相同的正数 `core` 表示同一个时钟源，省略时默认使用句柄值。

模型核对消费者的引用和实参，不操作宿主时钟，不运行提供方回调、频率传播或设备自动拆除。

### 回放 GPIO 消费者调用

i386、x86-64 和 arm64 上的独立模块可以按顺序核对 1 至 4096 次 GPIO 调用。下面的 `gpio-O2.ko` 样例中，`guest_gpio` 先收到可选线路缺失的 `NULL`，再收到必选线路缺失的 `ERR_PTR(-ENOENT)`，最后返回 44。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_gpio",
    "arguments": ["0x1230"],
    "gpio": [
      {
        "op": "devm_gpiod_get_index_optional",
        "device": "0x1230",
        "connection": "reset",
        "index": 9,
        "flags": 11,
        "errno": 2
      },
      {"op": "gpiod_get", "device": "0x1230", "flags": 1, "errno": 2}
    ]
  }
}
```

`op` 填写[消费者接口](https://github.com/torvalds/linux/blob/v6.12/include/linux/gpio/consumer.h)的实际函数名。`gpiod_get` 及其 `_index`、`_optional`、`_index_optional` 变体都可使用 [`devm_` 托管版本](https://github.com/torvalds/linux/blob/v6.12/drivers/gpio/gpiolib-devres.c)。每次指定 `device` 和数字 `flags`（0、1、3、7、11 或 15）。连接名为空指针时省略 `connection`，否则填入完全相同的名称，长度为 1 至 256 个 UTF-8 字节。只有带索引的调用需要无符号 32 位 `index`。成功时指定新的 `descriptor`。失败时省略描述符，填写 1 至 4095 的 `errno`。仅可选接口将错误 2 转成空指针。设备和描述符都使用非零、避开错误指针区间的来宾指针作为标识。

除 [`gpiod_put(NULL)`](https://github.com/torvalds/linux/blob/v6.12/drivers/gpio/gpiolib.c) 外，后续操作必须指定仍然有效的 `descriptor`。空指针清理写成 `{"op":"gpiod_put","descriptor":0}`，消耗一次调用，存活计数不变。`gpiod_direction_input` 和 `gpiod_direction_output` 要求填写 `errno`，成功时为 0。输出方向还要填写 `value`。`gpiod_get_value`、`gpiod_set_value` 及其 `_cansleep` 变体使用逻辑值 0 或 1。读取失败时省略 `value`。写入时按函数原型决定是否填写 `errno`，[返回 void](https://github.com/torvalds/linux/blob/v6.1/include/linux/gpio/consumer.h#L87-L114) 时省略，[返回 int](https://github.com/torvalds/linux/blob/v6.18/include/linux/gpio/consumer.h#L90-L115) 时填写。`gpiod_to_irq` 成功时填写有符号 32 位正整数 `value`，失败时填写正数 `errno`。普通描述符用 `gpiod_put` 释放，托管描述符用 `devm_gpiod_put` 并核对原 `device`。

驱动还可以读取 [GPIO 控制器的私有数据](https://github.com/torvalds/linux/blob/v6.12/drivers/gpio/gpiolib.c#L787-L791)。在 `gpio` 中加入 `{"op":"gpiochip_get_data","chip":"0x1230","data":"0x8010"}`。非零的 `chip` 必须匹配调用参数。显式填写 `data`，空指针填 0。两者都必须符合来宾指针宽度并避开错误指针区间。该调用返回记录的数据指针，不会获取或释放线路描述符。若驱动要解引用此指针，应在对应地址提供可读的来宾内存。

报告中的 `gpio` 给出记录总数 `transactions`、已消费数 `consumed` 和仍然有效的描述符数 `live`。调用不符时停止，保留未匹配的记录。该模型不自动拆除设备，不模拟电气状态，也不访问宿主 GPIO 线路。

### 核对中断注册与释放

在 i386、x86-64 和 arm64 上，`irq_action-O2.ko` 的 `guest_irq_action` 为 IRQ 17 注册两组处理函数，按逆序释放，并检查 `free_irq` 返回的原始名称指针。成功时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_irq_action",
    "arguments": [0],
    "driver_registrations": [
      {
        "irq_action": "sensor",
        "irq": 17,
        "handler": "status_irq",
        "thread_fn": "sample_irq",
        "flags": "0x2081",
        "dev_id_symbol": "cookie",
        "errno": 0
      },
      {
        "irq_action": "second",
        "irq": 17,
        "thread_fn": "sample_irq",
        "flags": "0x2081",
        "device": "0x41000400",
        "dev_id": "0x42000400",
        "errno": 0
      }
    ]
  }
}
```

每条记录按顺序匹配一次[中断请求](https://github.com/torvalds/linux/blob/v6.12/kernel/irq/manage.c#L2014-L2053)。`irq_action` 必须与来宾传入的名称完全相同。`handler` 和 `thread_fn` 至少填写一个模块函数符号。`dev_id_symbol`（模块对象）和 `dev_id`（来宾值）二选一。填写非零 `device` 时使用[设备托管接口](https://github.com/torvalds/linux/blob/v6.12/kernel/irq/devres.c) `devm_request_threaded_irq` 和 `devm_free_irq`，否则使用 `request_threaded_irq` 和 `free_irq`。模拟器按架构从寄存器和来宾栈读取参数，包括托管请求的第七个参数。

IRQ 取值为 0 至 2³¹−1。`errno` 为 1 至 4095 表示预期失败，消费本条记录并返回相反数。`errno` 为 0 时注册保持有效，释放时须匹配 IRQ、设备标识和对应的托管设备。重复释放会停止执行。支持的[标志](https://github.com/torvalds/linux/blob/v6.12/include/linux/interrupt.h#L70-L84)包括触发方式、共享、禁止均衡、单次屏蔽、禁止挂起、禁止线程化、条件挂起和禁止自动启用。同一 IRQ 上的活动注册必须都设置 `IRQF_SHARED`、使用不同的非零设备标识，并且触发方式和 `IRQF_ONESHOT` 位一致。报告保留回调地址和释放顺序。这里只核对注册和释放，不投递中断、不调度线程，也不自动释放托管对象。

### 创建来宾中断域

`irq_domain-O2.ko` 的 `guest_irq_domain` 在 i386、x86-64 和 arm64 上返回 42。它先分配一个具名固件节点并建立空的 ACPI 中断域，退出时先删除中断域，再释放私有数据和节点。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_irq_domain",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"irq_fwnode": "vector", "node": "0x4d001000"},
      {
        "acpi_irq_domain": "vector_ops",
        "node": "0x4d001000",
        "domain": "0x4d002000",
        "size": 96,
        "host_size": 64,
        "alloc": "give_irq",
        "free": "drop_irq",
        "activate": "enable_irq_line"
      }
    ]
  }
}
```

节点和中断域的返回值是两个独立、对齐且未映射的来宾句柄。返回 0 模拟失败。如果节点分配失败，省略后面的中断域记录。[ACPI 中断域创建函数](https://github.com/torvalds/linux/blob/v6.1/drivers/acpi/irq.c#L301-L328)要求标志为 0，中断数量、活动节点和 `irq_domain_ops` 符号与声明一致。最后一个参数必须指向来宾堆中仍存活的 `host_size` 字节分配。`irq_domain_remove` 之前，提前释放节点或私有数据会停止执行。

`--driver-layouts` 会核对 LP64 [操作表](https://github.com/torvalds/linux/blob/v6.1/include/linux/irqdomain.h#L101-L125)。加载器支持 10 或 11 个来宾指针，包含可选的[末尾字段](https://github.com/torvalds/linux/blob/v7.0/include/linux/irqdomain.h#L113)。只有 `alloc`、`free`、`activate` 可以非零，三者都必须指向声明的模块函数。不路由中断，也不调用这些回调。驱动可能主动保留中断域，例如 [arm64 Hyper-V PCI](https://github.com/torvalds/linux/blob/v6.1/drivers/pci/controller/pci-hyperv.c#L866-L901)。报告会保留两个活动记录和对应的堆分配。

### 添加和删除模块定时器

在 i386、x86-64 或 arm64 上使用 `timers-O2.ko`。模块先挂起四个定时器，再把中间节点移到另一个非空桶。`returned` 阶段的两个到期值为 234 和 734，均经过无符号字长回绕。`cleaned` 时桶已清空，第四个定时器已关闭。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "jiffies": "0xfffffffffffffff0",
    "module_timers": {
      "poison_delta": 0,
      "items": [
        {"timer": "first", "function": "fire", "initial": "zero"},
        {"timer": "second", "function": "fire", "initial": "static"},
        {"timer": "third", "function": "fire", "initial": "zero"},
        {"timer": "fourth", "function": "fire", "initial": "static"}
      ]
    }
  }
}
```

- 声明 1 至 64 个可写的 `timer_list` 对象及各自的回调函数。`zero` 要求先用 `init_timer_key` 或 `timer_init_key` 初始化。`static` 核对重定位后的函数指针和[静态标记](https://github.com/torvalds/linux/blob/v6.1/include/linux/timer.h#L72-L81)。按模块的内核配置传入 `poison_delta`，取 0 或 LP64 的 `"0xdead000000000000"`。
- `size` 在 i386 默认 20 字节，LP64 默认 40 字节。带两个保留字段的 Android 布局需设为 56 字节。`--driver-layouts` 可核对 LP64 内核 BTF 并填入大小。i386 上加 `--module-btf` 可用模块 BTF 核对 20 字节的定时器和两个 4 字节链表指针。
- 时钟固定在 `jiffies`。用于没有 `kernel_id`、`delays`、lockdep、CPU 绑定或额外标志的模块。按来宾字长计算到期差值，限于 CPU 0 [时间轮前七层](https://github.com/torvalds/linux/blob/v6.1/kernel/time/timer.c#L486-L533)，小于 `63 << 18` 个节拍。不会触发回调。报告可核对挂起状态、桶编号及到期值，来宾内存中可检查链表。链表损坏时停止，保留调用前的内存。
- 支持 `add_timer`、`mod_timer`、`mod_timer_pending`、`timer_reduce`、`del_timer`、`timer_delete`、`timer_shutdown` 及删除和关闭操作的 `_sync` 版本。关闭后清空函数指针，当前模型不支持重新初始化。

### 对来宾节拍计数取整

将 `I386-timers-O2.ko`、`X64-timers-O2.ko` 或 `AArch64-timers-O2.ko` 作为 `demo` 加载。相对延迟为 250 个节拍，目标为 1253。CPU 0 将其取整为 1250，因此来宾返回 247（`0xF7`）。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo", "cpu": {"backend": "unicorn"},
    "symbol": "guest_round", "arguments": [2, 250],
    "jiffies": 1003, "tick_hz": 250
  }
}
```

第一个参数依次选择 `round_jiffies`（0）、`round_jiffies_up`（1）、`round_jiffies_relative`（2）和 `round_jiffies_up_relative`（3）。四个接口均须提供 `jiffies` 与 `tick_hz`，按来宾字长处理回绕，并遵循 [CPU 0 的取整规则](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c#L333-L367)。余数小于 `tick_hz / 4` 且没有指定向上取整时向下取整。若结果已不在当前时刻之后，则保留原值。计数器本身不会前进。

### 删除空闲定时器

即使设备没有执行探测函数，驱动退出时也可能调用 [`timer_delete_sync`](https://github.com/torvalds/linux/blob/v7.0/kernel/time/timer.c#L1571-L1579) 或 `del_timer_sync`。用模块对象的符号和字节偏移指定零初始化的定时器。下例在 x86-64 或 arm64 上执行 `platform-O2.ko` 的 `guest_idle_timer`。两次删除都返回 0，来宾返回 42。i386 样本将偏移改为 4，大小改为 20。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_idle_timer",
    "arguments": [0],
    "driver_policy": {
      "idle_timers": [
        {"symbol":"timeout","offset":8,"size":40}
      ]
    }
  }
}
```

按实际 `timer_list` 布局填写大小。i386 支持 20 字节，LP64 支持 40 字节或带两个 Android 保留字段的 56 字节布局。列表可放 1 至 64 项。每项必须对齐、可写、位于对应的模块对象内，且每次调用时整段内容均为零。报告给出解析后的 `address` 和成功检查次数 `checks`。此策略不处理已初始化的定时器、排队回调、lockdep 布局或异步投递。

### 在无网络设备的场景中注册 CAN 协议

执行 `protocol-O2.ko` 的 `guest_can`。它注册通知器和 CAN 协议，再依次撤销协议和通知器，预期返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_can",
    "arguments": [0],
    "driver_policy": {"network_devices": "none"},
    "driver_registrations": [
      {"netdevice_notifier": "observer", "callback": "on_netdev", "errno": 0},
      {"can_proto": "raw_table", "protocol": 1, "socket_type": 3,
       "ops": "raw_ops", "prot": "raw_socket", "name": "CAN_RAW", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[CAN 协议表](https://github.com/torvalds/linux/blob/v6.12/include/linux/can/core.h#L21-L33)包含套接字类型、协议号和两个不同的指针。[注册与注销](https://github.com/torvalds/linux/blob/v6.12/net/can/af_can.c#L693-L740)时都要核对这两个指针、`ops` 中的 CAN 地址族，以及 `prot` 中的所属模块、名称和非零对象大小。协议号范围是 0 到 7，支持数据报（2）、原始（3）和顺序分组（5）套接字。将第二条记录的 `errno` 改为 16 可观察[原始 CAN 驱动的回滚顺序](https://github.com/torvalds/linux/blob/v6.12/net/can/raw.c#L1013-L1039)。协议注册失败后，来宾注销通知器并返回 16。

### 注册套接字协议和分组处理函数

执行同一模块的 `guest_packet`，预期返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_packet",
    "arguments": [0],
    "driver_registrations": [
      {"proto": "datagram", "name": "datagram", "alloc_slab": true, "errno": 0},
      {"packet_type": "packet", "ethertype": 246, "receive": "receive_frame"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`proto` 记录按表地址、所属模块、内嵌名称和 `alloc_slab` 参数匹配 [`proto_register`](https://github.com/torvalds/linux/blob/v6.12/net/core/sock.c#L3791-L3830)。注册结果由场景提供。分配器、协议链表的实际操作和套接字收发需要额外的服务支持。

[分组处理对象](https://github.com/torvalds/linux/blob/v6.12/include/linux/netdevice.h#L2566-L2583)的 `ethertype` 填写普通整数，来宾内存按网络字节序存储，246 对应字节 `00 f6`。支持 72 和 104 字节布局，设备指针须为空，接收函数指针位于偏移 16。[`dev_add_pack`](https://github.com/torvalds/linux/blob/v6.12/net/core/dev.c#L563-L571) 没有返回值，不接受 `errno`。注销时按对象地址匹配。不会调用接收函数或发送数据帧。

这四种注册项都能用 `--driver-layouts` 检查导入函数、符号大小和 BTF 字段。支持的 LP64 `proto` 大小为 416、432、448、456 和 464 字节。拆分 BTF 使用 `--module-btf` 并提供匹配的基础内核。当绝对地址重定位唯一指向符号时，脚本可自动补齐静态初始化的 `callback`、`ops`、`prot` 和 `receive`，也能读取 `proto.name`，按网络字节序还原 `packet_type.ethertype`。对 CAN，填写 `{"can_proto":"raw_table","errno":0}` 即可让脚本沿两个指针检查 CAN 协议族和协议对象的模块所有者，并补齐 `name`、`socket_type` 和 `protocol`。

自动补齐时，脚本也会核对同一对象的已填名称和数值。运行时初始化的字段请全部显式填写。`alloc_slab` 等调用参数和注册结果仍由调用方提供。

### 注册文本搜索算法

将 `demo` 绑定到 `NeverDLinuxKernelFixtures` 生成的 `I386-textsearch-O2.ko`、`X64-textsearch-O2.ko` 或 `AArch64-textsearch-O2.ko`。本例设置可选的析构函数，注册算法后注销，返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_search",
    "arguments": [2],
    "driver_registrations": [
      {"textsearch": "demo_ops", "name": "demo", "errno": 0,
       "init": "demo_init", "find": "demo_find", "destroy": "demo_destroy",
       "get_pattern": "demo_pattern", "get_pattern_len": "demo_length"}
    ]
  }
}
```

[`ts_ops` 操作表](https://github.com/torvalds/linux/blob/v6.1/include/linux/textsearch.h#L36-L47)包含九个来宾字。i386 占 36 字节，x86-64 和 arm64 占 72 字节。执行器核对算法名称、四个必需回调、可选的 `destroy`、`__this_module` 和两个指向链表头自身的指针。操作表须可写，析构函数为空指针时省略 `destroy`。64 位静态初始化表可用 `--driver-layouts` 根据配套 BTF 和 ELF 重定位补齐省略的回调名。i386 也支持 `--driver-layouts`，使用固定的 36 字节布局和 `R_386_32`，需要直接的注册导入和原始 REL 字段。此时省略 `--module-btf`。运行时赋值的回调须显式填写，例如本例的 `demo_destroy`。

对 i386 可装载 `PROGBITS` 节中的 `R_386_32`、`R_386_PC32`、`R_386_PLT32`，`relocs --json` 在字段完整时提供重定位前的有符号 `implicit_addend`。REL 的 `addend` 字段仍为零。`hex` 查询的是映射后的镜像，其中可能已写入最终指针。

[注册](https://github.com/torvalds/linux/blob/v6.1/lib/textsearch.c#L138-L191)使用场景提供的 `errno`。同名算法无法同时成功注册，注销时再次核对活动表的地址和内容。报告给出各回调名和对应的 `_address` 字段。执行器保留原链表头，注册与注销不会调用算法。可另用来宾调用执行回调。

### 注册 Generic Netlink 协议族

运行 `*-genl-O2.ko` 的 `guest_genl`。访客会检查分配到的协议族编号和组播组编号，注销协议族并返回 42。使用 i386 时将 `module_offset` 改为 68。该测试模块的协议族结构体在 i386 上为 72 字节，在 x86-64 和 arm64 上为 104 字节。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_genl",
    "arguments": [0],
    "driver_registrations": [
      {"genl_family": "first_family", "name": "sensor", "version": 1,
       "module_offset": 96, "id": 33, "errno": 0,
       "groups": ["sample", "change"], "group_size": 17, "mcgrp_offset": 40}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`genl_family` 指定模块中的可写对象。运行环境会检查结构体内的名称、版本、模块指针以及有序的组名和组数。协议族名和组名各自最多 15 个字节，末尾另加终止符。64 位目标可使用 `--driver-layouts` 核对配套内核的 BTF，填写 `module` 的字节偏移和每条组记录的大小。执行时还会核对模块中的符号长度。

对于静态初始化的家族，使用 `--driver-layouts` 时可将上例 `driver_registrations` 数组里的记录精简为下面这条。

```json
{"genl_family": "first_family", "id": 33, "mcgrp_offset": 40, "errno": 0}
```

省略 `name`、`version` 中的任一项，或填写 `mcgrp_offset` 但省略 `groups`，准备脚本就会从模块中读取名称、版本和有序的组名，并核对所有者重定位是否指向 `__this_module`。指定 `dependency_id` 时只查该依赖的符号。i386 使用支持的 72 字节布局，从输入字段读取 REL 隐式加数。运行时分配的编号和 `errno` 仍需明确指定。动态初始化的对象请使用完整记录。两种写法都会在来宾内存中再次核对。

动态编号取值为 19 到 1023。保留的 `VFS_DQUOT` 和 `pmcraid` 分别使用 17 和 18。没有组播组时省略所有组字段。声明 1 到 64 个组时，`mcgrp_offset` 为首个组编号。同时活动的协议族必须名称不同、编号不同，组编号区间互不重叠。模拟分配编号前的拒绝时，使用 `errno` 17 或 22 并省略 `id` 和 `mcgrp_offset`。注销时会复核访客收到的编号。此模型不分配套接字私有数据，也不收发消息。

### 注册套接字协议族和 9P 传输

`protocol-O2.ko` 中的样例注册一个协议族和两个传输对象，按注册顺序注销传输，最后注销协议族。预期返回 42。注册过程中只检查创建回调的地址，不调用回调。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_p9_family",
    "arguments": [0],
    "driver_registrations": [
      {"sock_family": "family", "family": 24, "create": "create_socket", "errno": 0},
      {"p9_transport": "tcp_transport", "name": "tcp", "create": "create_tcp"},
      {"p9_transport": "fd_transport", "name": "fd", "create": "create_fd"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[Linux 套接字协议族](https://github.com/torvalds/linux/blob/v6.12/net/socket.c#L3048-L3094)注册时传入[操作表](https://github.com/torvalds/linux/blob/v6.12/include/linux/net.h#L219-L224)，注销时传入协议族编号。支持 24 字节的 LP64 结构，编号范围为 [0 到 45](https://github.com/torvalds/linux/blob/v6.12/include/linux/socket.h#L228)。两次调用都检查编号、模块所有者和创建回调。[PPPoX](https://github.com/torvalds/linux/blob/v6.12/drivers/net/ppp/pppox.c#L129-L142) 对应 `pppox_proto_family`、24 和 `pppox_create`。

[9P 注册函数](https://github.com/torvalds/linux/blob/v6.12/net/9p/mod.c#L60-L78)接收[传输对象](https://github.com/torvalds/linux/blob/v6.12/include/net/9p/transport.h#L37-L53)，返回类型为 void，省略 `errno`。对 104 字节和 [96 字节](https://github.com/torvalds/linux/blob/v7.0/include/net/9p/transport.h#L47-L56)的布局均检查名称、所有者和创建回调。按对象地址跟踪注册和注销，活动名称需互不相同。这里不构造内核内部的传输链表，也不建立连接。

对于 `sock_family`、`p9_transport` 和 `sysfs_bin`，`prepare_linux_kernel.py --driver-layouts` 会检查注册导入、访问的字段、回调原型和模块内每个指名对象的大小。如果类型定义在模块的拆分 BTF 中，加上 `--module-btf`，并指定提供基础类型的配套内核。

对于静态初始化的表，使用 `--driver-layouts` 时可省略 `create`、`read` 或工作项的 `function`。若 `sock_family` 的 `create` 指向模块内的函数，所有者指向本模块的 `__this_module`，也可省略 `family`。脚本按 BTF 成员偏移定位绝对指针重定位。`relocs --json` 返回 ELF 的 `symbol_type`。在普通节中定义的符号还有 `symbol_section` 和 `symbol_value`，分别标明引用的节和加上重定位加数之前的偏移。若表中直接引用带 `.cfi_jt` 后缀的入口，脚本保留完整函数名。若表中引用节符号，计算出的地址必须唯一对应一个符号。运行时才初始化的指针或有歧义的名称请显式填写。执行器始终核对重定位后的来宾指针与声明的函数地址。

### 移除 proc 目录树

`proc_mkdir` 和 `kobject_create_and_add` 需要声明一级名称、父目录和返回的目录句柄。父目录为零表示命名空间的根。成功时使用独立、未映射且按 8 字节对齐的句柄，返回零可模拟创建失败。父目录可以是同类的前序目录，也可以是外部借用的句柄。例如使用 `acpi_root_dir` 时，需按目标字节序和指针宽度通过 `import_data` 提供相同值。这些句柄不能解引用，不会在宿主机创建目录。

[`remove_proc_entry`](https://github.com/torvalds/linux/blob/v7.0/fs/proc/generic.c#L665-L768) 按名称与父目录匹配，本模型要求目录为空。`proc_remove` 按句柄移除，`remove_proc_subtree` 按名称与父目录移除。两者都先清理子项，同级按名称长度和字节序列排序。找不到目录或重复释放时停止。以下 `driver_files-O2.ko` 示例在 i386、x86-64 和 arm64 上返回 `0x2A`，释放顺序为 `a`、`z`、`stats`、`driver`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_proc_directories",
    "arguments": [5],
    "driver_registrations": [
      {"proc_mkdir": "driver", "parent": "0x4A000000", "directory": "0x4B000000"},
      {"proc_mkdir": "stats", "parent": "0x4B000000", "directory": "0x4B001000"},
      {"proc_mkdir": "z", "parent": "0x4B000000", "directory": "0x4B002000"},
      {"proc_mkdir": "a", "parent": "0x4B000000", "directory": "0x4B003000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 跟踪 sysfs 对象和父对象的引用

创建成功时有一个引用。子对象还会持有父对象的引用。[`kobject_del`](https://github.com/torvalds/linux/blob/v6.1/lib/kobject.c#L562-L644) 将对象从目录树摘除并释放它对父对象的引用。摘除后的对象仍然存活，直到最后一次 `kobject_put`。如果对象仍挂在树上，最后一次释放也会将它摘除。`kobject_get` 和 `kobject_get_unless_zero` 可以增加存活对象的引用。报告提供 `references`、`detached` 和最终的 `release_order`。

这里跟踪通过 `kobject_create_and_add` 创建的对象。直接访问对象内部字段、任意 sysfs 文件操作和摘除仍有子项的父对象均会停止。以下 `driver_files-O2.ko` 示例先释放调用方对父对象的引用，最后释放子对象时才依次回收子对象和父对象。预期返回 `0x2A`，活动注册数为零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sysfs_objects",
    "arguments": [5],
    "driver_registrations": [
      {"kobject_create_and_add": "driver", "parent": "0x4A000000", "directory": "0x4B000000"},
      {"kobject_create_and_add": "stats", "parent": "0x4B000000", "directory": "0x4B001000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

### 注册 PCI 驱动属性

调用 `driver_files-O2.ko` 的 `guest_driver_files`。来宾注册 `controller` 和两个属性，退出时先移除属性，再注销 PCI 驱动。预期返回 42，各记录的释放序号为 `[3,2,1]`。使用 i386 样本时，两处 `device_driver_offset` 都改为 16。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_files",
    "arguments": [0],
    "driver_registrations": [
      {"bus":"pci","driver":"controller","module_name":"guest_files","errno":0},
      {"driver_file":"status","pci_driver":"controller","device_driver_offset":32,
       "name":"status","mode":292,"show":"show_status","errno":0},
      {"driver_file":"level","pci_driver":"controller","device_driver_offset":32,
       "name":"level","mode":420,"show":"show_level","store":"store_level","errno":0}
    ]
  }
}
```

每次 [`driver_create_file`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/driver.c#L165-L190) 调用都要指定模块中的 `driver_attribute` 对象和已注册的 PCI 驱动。偏移量从 `struct pci_driver` 起点算到内部的 `driver` 字段。JSON 数值 292 和 420 分别表示八进制权限 0444 和 0644。可读时提供 `show`，可写时提供 `store`。注册和移除时都会核对名称、权限、父对象与两个回调指针。执行器不会调用这些回调，也不会创建宿主 sysfs 文件。来宾须在 `pci_unregister_driver` 前逐个移除已注册属性。

对真实 LP64 模块，`--driver-layouts` 可从配套 BTF 补齐 `device_driver_offset`，从重定位补齐静态回调名。i386 需显式指定偏移，使用 16 字节的 `driver_attribute`。若将第二个属性的 `errno` 改为 16，该样本只会移除第一个属性、注销 PCI 驱动并返回 16。

### 注册并读取 sysfs 二进制属性

`binattr-O2.ko` 的样例从偏移 1 读取 3 个字节，检查实际内容、两侧保护字节和末尾的零长度读取，成功返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sysfs_binary",
    "arguments": [0],
    "import_data": {"kernel_kobj": {"size": 4096, "bytes_hex": "0050341200000000"}},
    "import_kinds": {"sysfs_bin_attr_simple_read": "function"},
    "driver_registrations": [
      {"sysfs_bin": "new_attr", "parent_symbol": "kernel_kobj", "name": "guest.bin",
       "read": "sysfs_bin_attr_simple_read", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[二进制属性](https://github.com/torvalds/linux/blob/v6.12/include/linux/sysfs.h#L277-L290)要求权限为 0444、长度为正，且只声明读取回调。LP64 下，内嵌 `attribute` 为 16 字节时支持 [56](https://github.com/torvalds/linux/blob/v5.10/include/linux/sysfs.h#L157-L167)、64 和 72 字节的对象，为 40 字节时支持 88 和 96 字节的对象。父对象以不透明地址标识。上例在 `kernel_kobj` 的首个字中按小端写入 `0x12345000`。注销时重新核对父对象、名称、读取函数、私有数据地址和长度。

[旧版 kheaders 模块](https://github.com/torvalds/linux/blob/v6.12/kernel/kheaders.c#L28-L51)用 `kheaders_attr`、`kheaders.tar.xz` 和模块内的 `ikheaders_read`。[新版模块](https://github.com/torvalds/linux/blob/v6.18/kernel/kheaders.c#L29-L38)可能导入 [`sysfs_bin_attr_simple_read`](https://github.com/torvalds/linux/blob/v6.18/fs/sysfs/file.c#L762-L769)。省略 `read` 后，同时传入 `--driver-layouts --import-addresses`，脚本会在读取回调的重定位指向此函数时声明该导入。其他情况下，请在模块确实引用它时显式声明。它从已注册的来宾数据读取，遇到越界、父对象不符或已注销对象会停止。不会创建宿主 sysfs 文件。

### 分配空闲 USB 请求

使用 `I386-urb-O2.ko`、`AArch64-urb-O2.ko` 或 `X64-urb-O2.ko`。模块分配一个带有三个等时传输描述符的
USB 请求，检查两条空链表，增加并释放第二个引用，最后释放该请求。
请求头单独初始化，描述符字节遵循来宾堆的填充设置。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_requests",
    "arguments": [0, 184],
    "heap": {"size": 4096, "fill": 165},
    "usb_urb_size": 184
  }
}
```

将 `usb_urb_size` 设为 `"btf"` 并运行 `prepare_linux_kernel.py --driver-layouts`，
可从内核核对 `struct urb`、`kref` 和 16 字节的描述符。若模块自身带有完整的 BTF，
可加 `--module-btf`。i386 支持 124 和 132 字节的请求头，两个链表头位于偏移 20 和 28，
指针宽 4 字节。LP64 支持 184、192、216 和 224 字节。示例函数的第二个参数要与
`usb_urb_size` 一致，例如 i386 使用 64 位 DMA 地址时，两者都填 132。`usb_init_urb` 要求只有一个
引用，`usb_get_urb` 和 `usb_free_urb` 会校验空闲请求头。直接调用 `kfree`、重复释放
或改写请求头会停止运行。`usb_urbs` 报告给出分配、失败、释放、存活请求和剩余引用的
数量。不执行请求提交、设备通信或完成回调。

### 注册 UART 驱动

使用 `I386-uart-O2.ko`、`X64-uart-O2.ko` 或 `AArch64-uart-O2.ko`。模块检查注册时写入的
两个句柄是否不同、注销后是否都已清零。全部通过后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_serial",
    "arguments": [0],
    "driver_registrations": [
      {"uart_driver": "sample", "driver_name": "uart-demo", "dev_name": "ttyTest",
       "major": 0, "minor": 0, "nr": 32, "state": "0x35000000",
       "tty_driver": "0x35100000", "errno": 0}
    ]
  }
}
```

驱动描述符应属于当前模块，名称和设备号范围须与记录一致。控制台和两个私有指针初始值为
空。`state` 和 `tty_driver` 是不同的、已对齐的来宾句柄，不可解引用。设置
`"errno":12` 并省略两个句柄可以验证首次分配失败路径。`--driver-layouts`
可用内核 BTF 核对 LP64 布局。i386 结构为 36 字节。此模型不枚举端口，也不收发串口数据。

### 分配字符设备号

运行 `I386-character-O2.ko`、`X64-character-O2.ko` 或 `AArch64-character-O2.ko` 中的 `guest_characters`，可验证两类[字符设备注册](https://github.com/torvalds/linux/blob/v6.12/fs/char_dev.c#L178-L287)。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_characters",
    "arguments": [0],
    "driver_registrations": [
      {"chrdev_region": "demo", "major": 0, "minor_start": 7, "count": 5,
       "devt": "first", "assigned_major": 240, "errno": 0},
      {"chrdev": "ports", "ops": "operations", "major": 0, "minor_start": 3,
       "count": 16, "assigned_major": 511, "errno": 0},
      {"chrdev_region": "fixed", "major": 240, "minor_start": 12, "count": 2, "errno": 0},
      {"chrdev": "aux", "ops": "operations", "major": 240, "minor_start": 14,
       "count": 1, "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`chrdev_region` 预留一段设备号。`major` 为零时，`alloc_chrdev_region` 成功后将起始设备号写入四字节的可写位置。可选的 `devt` 指定该位置对应的模块对象。固定主设备号使用 `register_chrdev_region`，无需 `devt`。`chrdev` 记录匹配 `__register_chrdev` 及其 `file_operations` 对象。所属模块指针默认必须指向 `__this_module`，显式声明 `owner_is_null` 时才要求为零。注册成功时，动态 `chrdev` 返回分配的主设备号，固定 `chrdev` 返回零。i386 的所属模块指针占头四个字节。`__register_chrdev` 的前三个参数用寄存器传递，名称和操作表指针从来宾栈读取。

每段设备号只能使用一个小于 512 的主设备号，次设备号占 [20 位](https://github.com/torvalds/linux/blob/v6.12/include/linux/kdev_t.h#L6-L11)。只有成功的动态请求才填写 `assigned_major`，取值范围为 234–254 或 384–511，还需符合[分配器的哈希桶检查](https://github.com/torvalds/linux/blob/v6.12/fs/char_dev.c#L61-L80)。TTY 和字符设备共用设备号空间。注销时必须匹配注册种类和范围，`__unregister_chrdev` 还要匹配名称。报告会按需给出 `devt_address` 或 `ops_address`。若把第二条记录改为 `"errno":16` 并删除所分配的主设备号，即可检查来宾如何回退第一笔分配。

### 在已注册的类中创建设备

上面三种架构的样例均提供 `guest_class_devices`。来宾先注册静态设备类，将名称格式化为 `ttyN7`，随后删除设备、注销设备类，返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_class_devices",
    "arguments": [0],
    "driver_registrations": [
      {"class":"port_class","errno":0},
      {"device_create":"ttyN7","class_record":0,"major":240,"minor":7,
       "device":"0x4B100000","errno":0}
    ]
  }
}
```

- [`device_create`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/core.c#L3981-L3994) 要求父设备和驱动数据均为空。`class_record` 是之前某条 `class` 或 `class_create` 记录的下标，从零开始。对应设备类必须仍处于活动状态。来宾传入的类指针、格式化后的完整名称和 32 位 `dev_t` 均须匹配。i386 在栈上传递整个变参调用。名称只能是单个路径分量，主次设备号分别占 12 位和 20 位。
- 成功时返回对齐且未映射的 `device` 句柄。它没有可读取的 `struct device`，也不会创建宿主设备节点。失败时省略 `device` 并提供正数 `errno`，来宾将收到错误指针。两种路径都会报告设备类地址。
- [`device_destroy`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/core.c#L4043-L4056) 使用活动类和相符的设备号。一个类中不能重复使用仍在使用的名称或设备号。`class_unregister` 和 `class_destroy` 均要求先删除该类的全部设备。

### 释放由模块自行分配的设备类

使用 `AArch64-heapclass-O2.ko` 或 `X64-heapclass-O2.ko`。模块分配清零的设备类，
写入名称和回调，再注册并注销。类释放回调释放一次内存，调用者返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_heap_class",
    "arguments": [0, 120],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"heap_class": "guest", "class_size": 120,
       "class_release": "guest_class_release",
       "dev_release": "guest_dev_release", "errno": 0}
    ]
  }
}
```

`heap_class` 是设备类名，`class_release` 和可选的 `dev_release` 是模块函数符号。
注册和注销时会核对完整对象、分配大小和地址。带键的 `__class_register` 支持
120 或 152 字节，`class_register` 支持 96 或 128 字节。使用 `--driver-layouts`
可从配套 BTF 填入大小。仅类释放回调会在调用者的来宾栈上执行，它必须对这个对象调用
`kfree`。注册失败时由模块执行自己的清理路径。

### 创建设备类并销毁

下例使用 `X64-character-O2.ko` 或 `AArch64-character-O2.ko` 中的动态设备类。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_device_class",
    "arguments": [0, 0],
    "heap": {"size": 4096, "fill": 165},
    "driver_registrations": [
      {"class_create": "demo", "class_size": 96, "class_release": "0x38100000", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`class_create`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/class.c#L250-L289)从声明的堆中分配 96 或 128 字节的零初始化对象，保留来宾名称指针并写入释放函数的标识。来宾可自行设置属性组和事件处理函数。对 [`__class_create`](https://github.com/torvalds/linux/blob/v6.1/drivers/base/class.c#L212-L237)，在样例中传入 `[0,1]`，大小选 120 或 152 字节，并加上 `"class_private":"0x38200000","dev_kobj":"0x38300000"`。旧接口还会检查所属模块和锁类别键。`--driver-layouts` 核对导入接口和设备类布局，涉及操作表时也会核对 `file_operations.owner` 偏移。

创建成功时，所提供的标识必须对齐且不指向已映射内存。注入错误时，省略这些标识并提供正数 `errno`，调用方会收到错误指针。只有 `class_destroy` 可以释放所创建的类。执行器会核对保留的标识字段和堆分配记录。此过程不会创建宿主设备、sysfs 节点或文件描述符。

### 回退杂项设备和 LED 触发器的注册

将 `I386-drivers-O2.ko`、`X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。下例让第二个触发器注册失败，来宾返回 `0xC`。报告中 `led_a` 和 `misc_device` 的 `release_order` 分别为 1 和 2，最后没有仍处于注册状态的对象。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_accessories",
    "arguments": [0],
    "driver_registrations": [
      {"misc": "misc_device", "errno": 0},
      {"led_trigger": "led_a", "errno": 0},
      {"led_trigger": "led_b", "errno": 12}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

[`misc_register`](https://github.com/torvalds/linux/blob/v6.12/drivers/char/misc.c#L199-L258) 和 [`led_trigger_register`](https://github.com/torvalds/linux/blob/v6.12/drivers/leds/led-triggers.c#L286) 各接收一个可写对象，分别使用 `misc_deregister` 和 `led_trigger_unregister` 卸载。每条记录都要填写对应的对象字段和 `errno`。对象在受管依赖里时再加上 `dependency_id`。可把设备类、杂项设备、LED 触发器、总线驱动放入同一份有序列表。来宾自己执行失败后的清理，实际例子见 [rfkill 初始化](https://github.com/torvalds/linux/blob/v6.12/net/rfkill/core.c#L1326-L1369)。本模型不分配次设备号，不修改内核链表，也不调用触发器回调。

使用 `led_trigger_register_simple` 时可填写 `{"led_trigger_simple":"trigger_slot","name":"test-tx","trigger":"0x32000000"}`。辅助函数将结果写入来宾中一个可写的指针槽位。非零句柄必须未映射，零表示注册失败。`led_trigger_unregister_simple` 接收结果值，允许空指针。

### 运行一个内核线程

使用 `AArch64-thread-O2.ko`。工作线程将 `steps` 加两次后让调用者继续执行，
退出时再加十。调用者核对计数和线程的有符号返回值 `-37` 后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_worker_example",
    "current_task": {"size": 4096},
    "shadow_call_stack": true,
    "kernel_thread": {
      "function": "guest_threadfn", "data": "steps",
      "name": "guest-test", "node": -1, "errno": 0,
      "task": {"size": 4096}, "stop_check": 2
    }
  }
}
```

使用 `X64-thread-O2.ko` 时移除 `current_task` 和 `shadow_call_stack`，并在环境中加入
`"per_cpu":{"size":4096},"import_data":{"const_current_task":{"size":8,"per_cpu_offset":0}}`。
使用 `I386-thread-O2.ko` 时只移除上述两个 arm64 字段。工作线程独立使用一份栈，
与调用者共享来宾内存和执行预算。arm64 提供任务页时，两份任务页大小必须相同，
`--current-task` 可根据同一份 BTF 分别初始化。x86 导入当前任务时须指定每 CPU 区里的
一个指针槽位。省略线程任务页时，线程句柄不能解引用。

独立模块调用 `kthread_create_on_node` 时，函数、数据、节点和名字都须与声明一致。
`data` 可为数据符号名或数字 0。名字最多 15 字节，不含百分号。错误号 4 或 12
会返回错误指针，此时不能配置 `task`、`wake_queue`、`stop_check`、`bind_cpu` 或 `nice`。
第一次 `wake_up_process` 运行工作线程。若指定 `wake_queue`，线程先进入就绪态，
等调用者成功对指定的空队列执行 `__wake_up` 再启动。这需要 `qspinlock` 和匹配的
`waitqueue_abi` 或 GKI 配置。`stop_check` 从 1 起计数。当工作线程执行到指定的
`kthread_should_stop` 时，调用者恢复执行。调用者对该句柄执行 `kthread_stop` 后，
暂停的检查返回真，工作线程继续执行，其有符号返回值交还给调用者。首次唤醒前停止会返回
`-EINTR`。省略停止检查时，工作线程可以独立返回。模块若留下就绪或暂停的线程，
报告保留其状态。此模型不调用宿主调度器，不支持阻塞睡眠、第二个工作线程或自动清理。

### 在 CPU 回调中运行工作线程

使用 `AArch64-thread-O2.ko`。启动回调将线程绑定到来宾 CPU 0 并唤醒它，在第二次停止检查时取回控制权。移除回调停止同一工作线程。夹具检查每个回调都恢复了原任务，清理完毕后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_cpu_thread",
    "arguments": [8],
    "current_task": {"size": 4096},
    "shadow_call_stack": true,
    "kernel_thread": {
      "function": "guest_threadfn", "data": "steps", "node": 0, "errno": 0,
      "name": "guest/0", "name_format": "guest/%d", "bind_cpu": 0, "nice": -20,
      "task": {"size": 4096}, "stop_check": 2
    },
    "driver_registrations": [
      {"cpuhp": "guest:thread", "state": 201, "dynamic_end": 231,
       "assigned_state": 205, "multi_instance": false, "online_cpu": 0,
       "startup": "cpu_thread_start", "teardown": "cpu_thread_stop", "errno": 0}
    ]
  }
}
```

x86-64 沿用上一例的每 CPU 配置。i386 还需省略 `driver_registrations`，其夹具直接调用两个函数。可选的 `name_format` 只允许末尾有一个 `%d` 或 `%u`，参数为 0，结果须与 `name` 相同。指定 `bind_cpu: 0` 时，来宾须在唤醒前调用一次 `kthread_bind`。配置 −20 到 19 的 `nice` 后，工作线程可调用一次匹配的 `set_user_nice`。报告用 `bound_cpu` 与 `nice` 记录实际调用，不改变宿主的亲和性和调度。

### 排队与取消工作项

将 `I386-drivers-O2.ko`、`X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。参数为 0 时，`guest_deferred` 完成两次排队和取消，返回 `0x2A`。参数为 2 时，返回后仍有一个待处理工作项。执行失败时也可查看 `deferred_work.pending`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_deferred",
    "arguments": [0],
    "deferred_work": [
      {"work": "task", "function": "worker", "queue": "0x4B000000", "cpu": 32}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

独立模块可声明 1 到 64 个普通工作项。`work` 和 `function` 分别填写模块中可写的 `work_struct` 和可执行回调的符号名。`queue` 是非零且按 8 字节对齐的来宾标识，`cpu` 是传给 [`queue_work_on`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L2215-L2229) 的非负 C `int` 值。此例用 32 表示不绑定 CPU，其他模块请使用来宾编译时的约定。如果从 `system_wq` 导入队列指针，在对应的 `import_data` 页开头按小端序写入同一个标识。

工作项起始处依次为空闲状态字、自链接的空链表和已声明的回调。池编号最多占 31 位。[Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/include/linux/workqueue.h#L61-L79) 使用 5 位移位量，[带有 16 位禁用计数的布局](https://github.com/torvalds/linux/blob/v6.12/include/linux/workqueue.h#L46-L66) 使用 21 位。

| 来宾架构 | 链表偏移 | 回调偏移 | 左移 5 位的空闲值 | 左移 21 位的空闲值 |
| --- | --- | --- | --- | --- |
| i386 | 4、8 | 12 | `0xFFFFFFE0` | `0xFFE00000` |
| x86-64、arm64 | 8、16 | 24 | `0xFFFFFFFE0` | `0xFFFFFFFE00000` |

首次排队只设置待处理位，重复排队返回假。[`cancel_work_sync`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L4074-L4085) 清除待处理位，返回是否取消了一个工作项。报告分别统计成功排队、重复排队、成功取消和空闲时取消。本模型只覆盖工作线程运行前取消的情况，不调度回调。暂不支持禁用的工作项、调试对象布局、直接访问线程池内部数据和并发执行。

### 排队与取消延迟工作项

将 `I386-delayed_work-O2.ko`、`X64-delayed_work-O2.ko` 或 `AArch64-delayed_work-O2.ko` 加载为 `demo`。示例会尝试重复排队，修改到期时间，取消工作，再测试零延迟排队。函数返回 `0x2A`。报告会记录两次成功排队、两次取消、两次修改待处理工作和一次重复排队。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_delayed",
    "arguments": [0, 1003],
    "jiffies": 1003,
    "import_kinds": {"delayed_work_timer_fn": "function"},
    "deferred_work": [
      {"work": "first", "function": "worker", "queue": "0x4b000000", "cpu": 32}
    ],
    "module_timers": {
      "poison_delta": 0,
      "items": [{"delayed_work": "first", "initial": "static"}]
    }
  }
}
```

[延迟工作项](https://github.com/torvalds/linux/blob/v6.12/include/linux/workqueue.h#L103-L110)内嵌普通工作项和定时器。两张表中填入相同的名称。若工作项属于依赖模块，两处还要使用相同的 `dependency_id`。工作回调位于模块内，`delayed_work_timer_fn` 是导入的函数。静态声明的 `DECLARE_DELAYED_WORK` 选 `"static"`，运行时经 `INIT_DELAYED_WORK` 初始化的零值对象选 `"zero"`。后者必须传入正确的定时器回调和 `TIMER_IRQSAFE` 标志。可推迟的工作项使用[独立的定时器队列](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c#L907-L916)时，在定时器记录中添加 `"deferrable": true`。

`cpu` 填来宾构建中 `WORK_CPU_UNBOUND` 的正整数值。必须固定 `jiffies`，不能同时提供 `delays`。当前范围不包括绑定特定 CPU、迁移定时器、触发超时或执行工作线程。

- [`queue_delayed_work_on`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L2317-L2384) 对已排队的工作返回假。零延迟使工作直接进入待处理状态，定时器保持空闲。正延迟将队列、CPU 和到期时间写入来宾内存。待处理位和定时器链表一次提交。
- [`mod_delayed_work_on`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L2387-L2418) 返回修改前是否已有待处理工作。重新设置定时器会将它移到对应时间槽的表头，即使槽号没有改变。
- [`cancel_delayed_work` 与 `cancel_delayed_work_sync`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L4090-L4122) 返回是否成功取消待处理工作。`flush_delayed_work` 检查空闲工作时返回假，遇到待处理工作会停止并保留现场。

#### 设备结构中的工作项

i386 下可用 `--driver-layouts --module-btf` 核对 16 字节的 `work_struct`、20 字节的 `timer_list` 和 44 字节的 `delayed_work`。指定容器类型时还会核对成员类型、大小与 4 字节对齐。没有模块 BTF 时，仍可显式提供容器大小及成员的偏移和长度。

工作项没有独立符号时，可以提供一个私有的设备对象。以下 `deferred_work` 条目适用于 `WORK_CPU_UNBOUND` 为 32、空闲池编号从第 21 位开始的 arm64 或 x86-64 构建。准备时使用 `--driver-layouts --module-btf --import-addresses`。

```json
{
  "work": "poll_work",
  "function": "rfkill_poll",
  "queue": "0x4b001000",
  "cpu": 32,
  "container": {"type": "rfkill", "pool_shift": 21}
}
```

在 `module_timers.items` 中配对声明 `{"delayed_work":"poll_work","initial":"initialized"}`。准备脚本根据内核和模块配对的 BTF 查找 `struct rfkill` 及其 `poll_work` 成员，将 `type` 替换为设备大小 `size`、成员偏移 `offset` 和成员大小 `member_size`，单位为字节。直接编写执行配置时需明确给出这三个数。i386 的成员大小为 44，LP64 支持 88、104 和 136。Android 的 136 字节布局使用 56 字节定时器。请根据实际初始化指令确认 `pool_shift` 是 5 还是 21。

每个设备对象最多占用 64 KiB，独立于来宾堆。首个对象从 `0x30400000` 开始，后续对象按 4 KiB 对齐。在 `loaded` 暂停时读取 `deferred_work.items[].container.base`。执行环境会初始化工作项和定时器，其余字节清零。调用函数前填入需要的其他字段。例如，[rfkill 轮询](https://github.com/torvalds/linux/blob/v6.12/net/rfkill/core.c#L825-L851)会读取 `ops->poll` 和设备的挂起标志。队列句柄必须与 `system_power_efficient_wq` 的内容一致。整个过程不在宿主机注册设备。

### 检查空闲工作项

用 `drivers-O2.ko` 中的 `guest_flush` 验证。工作项空闲且数据字未改变时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_flush",
    "arguments": [0],
    "deferred_work": [{"work": "task", "function": "worker"}]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

仅检查空闲工作项时，可同时省略 `queue` 和 `cpu`。[`flush_work`](https://github.com/torvalds/linux/blob/v6.12/kernel/workqueue.c#L3942-L3957) 确认空闲后返回假。如果工作项还在排队，执行器会保留待处理位并停止，因为完成它需要调度工作线程。调用 `queue_work_on` 时两个字段都必须填写。

[`9pnet_fd` 卸载](https://github.com/torvalds/linux/blob/v6.12/net/9p/trans_fd.c#L1132-L1139)时，用 `p9_poll_work` 和 `p9_poll_workfn` 分别声明工作项和回调。模块先检查工作项，再依次注销 TCP、Unix 和 FD 传输。

### 跟踪初始化与卸载

将[五种总线的注册示例](#重放驱动注册和卸载)保存为 `driver.json`。在仓库根目录运行[驱动跟踪脚本](../../scripts/trace_linux_driver.py)，使用启用 CPU 后端的库和 `NeverDLinuxKernelFixtures` 生成的模块。

```sh
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options driver.json build/unittests/emulation/kernel-fixtures/X64-drivers-O2.ko
```

如果配置了堆、固件、延迟、寄存器、SMBus、USB 控制传输或随机字节，每个阶段都会记录资源使用和输入消耗情况。可比较卸载前后的 `heap.live`。执行意外停止时，最后一个快照保留当时仍被占用的资源。

脚本会加入阶段暂停点，保留原有执行预算。arm64 可以换用 `AArch64-drivers-O2.ko`。按顺序查看 `stages`。`loaded` 列出待注册对象。`returned` 给出有符号的 `init_status` 和 `init_module` 已经完成的回退。配置 `cleanup: true` 时，初始化返回零才会执行 `cleanup_module`，返回后记录 `cleaned`。来宾正常完成时，脚本退出码为零，即使初始化返回了错误。对象不匹配、预算耗尽等情况会得到非零退出码，报告中保留最后一次观察结果，原因见 `stop`。创建环境失败时会向标准错误输出诊断。

下列两条命令分别演示绑定内核和跟踪依赖。第一条使用[总线驱动示例](#绑定内核并重放总线驱动注册)生成的 `execution.json`。第二条使用[依赖模块示例](#运行选定的依赖模块)，将对应配置保存为 `life.json`。切换架构时把文件名前缀 `X64` 全部换为 `I386` 或 `AArch64`。

```sh
fixtures=build/unittests/emulation/kernel-fixtures
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options execution.json --kernel "$fixtures/X64-linked-bus.elf" \
  "$fixtures/X64-linked-bus-valid.ko"
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options life.json --import-provider "life_bridge=$fixtures/X64-lifecycle-2.ko" \
  --import-provider "life_base=$fixtures/X64-lifecycle-1.ko" "$fixtures/X64-lifecycle-3.ko"
```

`--kernel` 与 `environment.kernel_id` 配对使用，报告中可核对 `kernel_sha256`、`checked_versions` 和 `bound_symbols`。为 `dependency_ids` 中的每个 ID 提供一次 `--import-provider ID=MODULE`。开启 `resolve_dependencies` 时，监督器只在指定文件中按 `depends=` 解析依赖。第二条命令故意颠倒了参数顺序。在 `dependencies_ready` 和 `dependencies_cleaned` 的 `dependencies` 中可以分别看到按链接顺序初始化、按相反顺序卸载。依赖初始化失败时可能跳过主模块，先核对 `failed_dependency` 和 `stop`。

以 arm64 GKI 的 `cdc_eem.ko` 为例。先核实该构建通过 `usb_register_driver` 注册 `eem_driver`。将以下配置保存为 `eem.json`，用 `IMAGE` 指定包含 BTF 的匹配内核，用 `DRIVER` 指定模块。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "shadow_call_stack": true,
    "driver_registrations": [
      {"bus": "usb", "driver": "eem_driver", "module_name": "cdc_eem", "errno": 0}
    ]
  },
  "run": {"limits": {"instructions": 200000, "events": 2048, "timeout_microseconds": 30000000}}
}
```

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$IMAGE" --gki-from-image --current-task --import-addresses \
  --options eem.json "$DRIVER" > execution.json
python3 scripts/trace_linux_driver.py --library build/bin/libneverd.so \
  --options execution.json "$DRIVER"
```

对 x86-64 GKI，将 `"shadow_call_stack": true` 换成 `"per_cpu": {"size": 4096}`，并去掉 `--current-task`。请按实际构建核对驱动对象和模块名。该驱动的 `errno` 改成 19 后，预期 `init_status` 为 −19，且不会出现 `cleaned` 阶段。

### 声明退出时为空的子系统

独立模块执行以下无返回值调用时，需要分别声明对应的空状态。

- `rcu_callbacks` 对应 [`rcu_barrier`](https://github.com/torvalds/linux/blob/v6.1/kernel/rcu/tree.c#L3676-L3687)，要求没有尚未完成的回调。
- `mmu_notifier_callbacks` 对应 [`mmu_notifier_synchronize`](https://github.com/torvalds/linux/blob/v6.1/mm/mmu_notifier.c#L1036-L1055)，要求没有待完成的通知器释放。
- `vga_switcheroo` 对应 [`vga_switcheroo_unregister_handler`](https://github.com/torvalds/linux/blob/v6.1/drivers/gpu/vga/vga_switcheroo.c#L246-L260)，要求没有活动的显卡切换、客户端或处理器。

三个字段相互独立，只接受 `"none"`。回放不会调度回调、推进 RCU 宽限期、切换显卡或提供硬件响应。报告包含每项声明和实际调用次数。将 `I386-modrequest-O2.ko`、`X64-modrequest-O2.ko` 或 `AArch64-modrequest-O2.ko` 绑定为 `demo` 后，下例验证三个入口并返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_quiet_teardown",
    "arguments": [0],
    "driver_policy": {
      "rcu_callbacks": "none",
      "mmu_notifier_callbacks": "none",
      "vga_switcheroo": "none"
    }
  }
}
```

### 记录来宾内核警告

将 `X64-warnings.ko` 或 `AArch64-warnings.ko` 绑定为 `demo`。使用 `I386-warnings.ko` 时把 `layout` 改为 `absolute`。入口在警告后读取来宾 taint 掩码并返回 `0x200`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "driver_policy": {"taint": {"initial": 0, "panic_on_taint": 0}},
    "kernel_warnings": {
      "layout": "relative",
      "panic_on_warn": false,
      "sites": [
        {"offset": 0, "file": "drivers/guest/example.c", "line": 42,
         "message": "Example device unavailable\n"}
      ]
    }
  }
}
```

必须提供 `driver_policy.taint` 和主模块可写的 `__bug_table` 中 1 至 64 个位置。`offset` 是相对于该节起点的字节偏移。文件名、行号（1 至 65535）、消息都要精确匹配，消息末尾的换行符也要保留。文件名和消息各占 1 至 512 个 UTF-8 字节，不含 NUL。暂不支持含 `%` 的格式串或带 `kernel_id` 的链接执行。

| 布局 | 每项字节数 | 核对的触发路径 |
| --- | ---: | --- |
| `absolute` | 12 | i386 先调用 `__warn_printk`，随后执行 `UD2` |
| `relative` | 12 | 地址字段为相对偏移，`__warn_printk` 后接 x86 的 `UD2` 或 arm64 的 `BRK #0x800` |
| `relative-format` | 16 | x86-64 的 `__SCT__WARN_trap` 接收表项指针，表内含格式串偏移 |

旧布局只接受标志 `0x909`。静态调用布局只接受初始标志 `0x913`，首次调用时置位 `BUGFLAG_DONE`。运行 `X64-warnings-once.ko` 时选用 `relative-format`，同一处调用两次，记录一次警告和一次重复抑制。执行器在模块内存中核对重定位后的表项、直接调用、返回地址、源码位置和消息。未登记的调用、致命 `BUG` 和其他陷阱不能经此路径继续执行。来宾代码字节保持原样。

`kernel_warnings.sites` 报告表项地址、PC、`reported` 和 `suppressed` 计数。新警告在 `printk` 中追加一条级别为 4 的记录。启用 `panic_on_warn` 时，执行在设置第 9 位前停止。否则先设置 `TAINT_WARN`，再用更新后的掩码检查 `panic_on_taint`。参见[停止顺序](https://github.com/torvalds/linux/blob/v6.1/kernel/panic.c#L561-L594)和[单次警告标志](https://github.com/torvalds/linux/blob/v7.0/lib/bug.c#L209-L232)。

### 跟踪来宾内核的 taint 标志

`drivers-O2.ko` 的 `guest_taint` 从第 12 位已经置位的掩码开始，两次设置第 2 位后核对 `0x1004`。每次执行使用独立的来宾掩码。该例在 i386、x86-64 和 arm64 上返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_taint",
    "arguments": [0],
    "driver_policy": {
      "taint": {"initial": "0x1000", "panic_on_taint": 0}
    }
  }
}
```

必须显式提供两个掩码。支持[编号 0 至 18 的标志](https://github.com/torvalds/linux/blob/v6.1/include/linux/panic.h#L47-L78)、`test_taint`、`get_taint` 和传入 `LOCKDEP_STILL_OK` 的 `add_taint`。更新后的掩码与 `panic_on_taint` 有交集时，报告中的 `panicked` 为真并停止执行。整个过程不会查询或修改宿主内核。参见[内核实现](https://github.com/torvalds/linux/blob/v6.1/kernel/panic.c#L449-L460)。

### 设置驱动启动选项

将 `I386-drivers-O2.ko`、`X64-drivers-O2.ko` 或 `AArch64-drivers-O2.ko` 绑定为 `demo`。下例返回 `0x6`，在 `printk` 数组中记录一条 `video 1:1`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_driver_policy",
    "driver_policy": {
      "usb_disabled": false,
      "firmware_drivers_only": true,
      "drm_debug": "0x8"
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

独立模块的 `driver_policy` 可按需提供以下字段。调用缺少相应字段的接口时，执行会停止。这些值仅影响当前来宾，不修改宿主启动选项。

- `sysfs_links` 最多给出 64 组互不重复的父对象和名称，例如 `[{"parent":"platform_bus","name":"vhci_hcd","present":false}]`。在 `import_kinds` 中把父对象声明为 `opaque`。每次匹配的 `sysfs_remove_link` 都会把 `present` 置为假，累加 `remove_calls`，即使链接此前已不存在。未知组合会停止执行。

- `usb_disabled` 决定 [usb_disabled()](https://github.com/torvalds/linux/blob/v6.1/drivers/usb/core/usb.c#L48-L59) 的返回值。
- `hyperv_initialized` 提供 [hv_is_hyperv_initialized()](https://github.com/torvalds/linux/blob/v6.1/include/asm-generic/mshyperv.h#L240) 的布尔结果。设为假时，[Hyper-V PCI 驱动](https://github.com/torvalds/linux/blob/v6.1/drivers/pci/controller/pci-hyperv.c#L3771-L3789) 会在注册前返回 `-ENODEV`。设为真时，模块可继续执行，后续 VMBus 注册仍需单独提供记录。此设置不提供超级调用、中断或宿主设备。
- `firmware_drivers_only` 同时用于 [drm_firmware_drivers_only()](https://github.com/torvalds/linux/blob/v6.1/drivers/gpu/drm/drm_nomodeset.c#L5-L11) 和 [video_firmware_drivers_only()](https://github.com/torvalds/linux/blob/v7.0/drivers/video/nomodeset.c#L6-L12)。模块可以据此拒绝注册或执行自己的回退路径。
- `drm_debug` 是空描述符形式的 `___drm_dbg` 和 [`__drm_dev_dbg`](https://github.com/torvalds/linux/blob/v7.0/drivers/gpu/drm/drm_print.c#L312-L329) 使用的[类别掩码](https://github.com/torvalds/linux/blob/v7.0/include/drm/drm_print.h#L138-L156)。i386 使用 32 位，x86-64 和 arm64 使用 64 位。启用的类别记录格式化文本、级别 7 和 `drm_category`，设备版本还记录来宾地址 `device`。未启用的类别跳过格式串和设备检查。暂不支持动态 DRM 描述符。
- `"debugfs":"off"` 选择[禁用 debugfs](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/inode.c#L882-L905)。`debugfs_initialized` 返回假，`debugfs_lookup` 返回空指针。创建目录或普通文件时返回 [`ERR_PTR(-EPERM)`](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/inode.c#L322-L328)，涵盖 [full 和 short 接口](https://github.com/torvalds/linux/blob/v7.0/fs/debugfs/inode.c#L342-L350)及 unsafe 变体。[`debugfs_create_blob`](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/file.c#L1082-L1088) 先提取权限位，再返回同样的错误指针。`debugfs_create_file_size` 和 `debugfs_lookup_and_remove` 无副作用。[数值和数组接口](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/file.c#L514-L1245)使用 `debugfs_create_` 前缀，支持的后缀有 `u8`、`u16`、`u32`、`u64`、`x8`、`x16`、`x32`、`x64`、`size_t`、`atomic_t`、`str`、`regset32` 和 `u32_array`。这些接口检查普通文件模式，不读取或改写数据，无返回值。[`debugfs_remove`](https://github.com/torvalds/linux/blob/v6.12/fs/debugfs/inode.c#L769-L772) 即使未提供此选项也接受空指针和错误指针。此模式不允许删除活动项，也不创建文件系统。

禁用 debugfs 后，`debugfs_create_bool` 和 `debugfs_create_ulong` 遵循[所选 GKI](android-gki-kernels.md) 的原型。两个 5.10 分支返回 `ERR_PTR(-EPERM)`，从 5.15 起无返回值。不选 GKI 时仍按 `void` 处理。旧原型可显式配置 `driver_policy.debugfs_bool_ulong_dentry` 为 `true`。该开关要求 `"debugfs":"off"`，不能与 GKI 标签并用。

### 匹配来宾 DMI 机型信息

将 `X64-dmi-O2.ko` 或 `AArch64-dmi-O2.ko` 绑定为 `demo`。下例核对模块内的匹配表，包括 OEM 字符串精确匹配，并返回指向 `Beam 7` 的稳定只读指针。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dmi",
    "dmi": {
      "bios_date": "",
      "sys_vendor": "NeverD Labs",
      "product_name": "Beam 7",
      "board_name": "K1",
      "oem_strings": ["panel-la"]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

独立模块的 `dmi` 声明来宾的全部机型信息。[字段名](https://github.com/torvalds/linux/blob/v6.12/include/linux/mod_devicetable.h#L514-L551)去掉 `DMI_` 前缀并转为小写。省略的字段表示缺失，与空字符串不同。`"dmi": {}` 表示没有机型信息。省略 `dmi` 时这些接口不可用。每个值最多 4,095 个 UTF-8 字节，不含内嵌 NUL。`oem_strings` 最多 128 项。

`dmi_get_system_info` 返回报告 `dmi.addresses` 中列出的地址或空指针。`dmi_match` 精确比较字符串，两个空指针视为相等。对于小端 i386 和 LP64 [机型表](https://github.com/torvalds/linux/blob/v6.12/drivers/firmware/dmi_scan.c#L796-L885)，`dmi_first_match` 返回首个匹配表项的来宾地址，`dmi_check_system` 统计匹配数量，在来宾 CPU 上执行选中的回调，参数为当前表项的来宾地址。回调返回 0 时读取下一项，非零时结束遍历，计数包括最后匹配的表项。`dmi_first_match` 不调用回调。扫描上限为 4,096 项，含结束标记。每项最多四个区分大小写的子串或精确匹配条件，OEM 字符串始终精确匹配。

### 在来宾中执行 DMI 回调

将 `I386-dmi-O2.ko`、`X64-dmi-O2.ko` 或 `AArch64-dmi-O2.ko` 绑定为 `demo`。第一个回调修改了后面的一个表项，使它也能匹配。第二个回调返回 −7，`dmi_check_system` 返回 3，其中一个匹配项没有回调。把参数改为 1 可遍历全部 4 项，完成 3 次回调。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dmi_callbacks",
    "arguments": [0],
    "dmi": {"board_name": "K1"}
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`dmi.callbacks_returned` 累计本实例中已经返回的回调数。回调使用调用者的栈和执行预算，可以查询机型信息。回调地址不可执行或在回调中再次触发同步回调时，执行停止。

### 声明导入地址

[准备脚本](../../scripts/prepare_linux_kernel.py)加 `--import-addresses` 后会读取 `headers --module-imports`。对于只需要符号地址的重定位，已知函数或同时有直接分支的符号会得到 `function`，其他符号得到 `opaque`。类型未定时可以显式提供函数声明。纯直接调用已有调用入口。需要读取内容时必须显式提供 `import_data` 或配套提供者。声明冲突或未使用时脚本会报错。

模块可能保存外部函数或操作表的地址，即使当前调用不会访问它们。可根据配套源码，在没有 `kernel_id` 的主模块中用 `import_kinds` 声明类型。默认只作用于主模块，不覆盖已有导出。依赖模块有外部引用时可以[启用共享](#在多模块间共享外部地址)。将 `X64-imports-O2.ko` 或 `AArch64-imports-O2.ko` 绑定为 `demo` 后，下例比较指针，再直接和间接调用 `ktime_get`，返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_imports",
    "arguments": [0],
    "monotonic_ns": 42,
    "import_kinds": {
      "ktime_get": "function",
      "deferred_callback": "function",
      "parameter_ops": "opaque",
      "other_ops": "opaque"
    }
  }
}
```

- `function` 让同一符号的直接调用和函数指针使用相同的入口。没有实现的回调真正被调用时，执行会停止并报告符号名。
- `opaque` 只给出独立的未映射地址，可以保存和比较。读写对象内容会触发来宾内存故障，直接调用也不被允许。
- 每个声明须在生效范围内对应已分配节中的重定位，且不能与 ELF 已知类型冲突。支持精确绝对地址、arm64 的 ADR 或 ADRP/ADD 地址构造，以及普通直接调用。不可执行的数据表还可保存从字段本身到符号起点的有符号偏移（x86-64 的 PC32 或 arm64 的 PREL32/PREL64）。例如 x86-64 的 `.static_call_sites` 记录可以引用已声明的跳板函数。执行时不会改写调用点。指向对象内部的偏移和需要真实字节的载入重定位仍需提供方。报告中的 `declared_imports` 按符号名列出 `kind` 和 `address`。

### 运行选定的依赖模块

在同一架构下，依次把 `lifecycle-1.ko`、`lifecycle-2.ko`、`lifecycle-3.ko` 的清单 ID 设为 `life_base`、`life_bridge`、`demo`。下例适用于 i386、x86-64 和 arm64。最后一个退出函数返回后，`life_events + 4` 处的 32 位小端整数应为 123654。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "resolve_dependencies": true,
    "dependency_lifecycle": ["life_base", "life_bridge"],
    "share_imports": true,
    "import_data": {
      "life_events": {"size": 4096, "writable": true, "bytes_hex": "00"}
    }
  }
}
```

`dependency_lifecycle` 按链接顺序选取 `dependency_ids` 或自动解析结果中的一个或多个 ID，每个 ID 只写一次。主模块需使用无参数 `init_module` 并启用 `cleanup`。选中的配套模块必须同时定义可执行的 `init_module` 和 `cleanup_module`。其他依赖只装载，不自动调用。

`loaded` 之后依次初始化依赖，`dependencies_ready` 之后才进入主模块。主模块返回时可在 `returned` 暂停，初始化成功并执行清理后可在 `cleaned` 暂停。接下来按相反顺序清理已初始化的依赖，最后到达 `dependencies_cleaned`。报告保留每个依赖的入口地址、有符号返回状态和调用顺序。

依赖返回负数时跳过主模块，在清理先前已初始化的依赖后停止，`failed_dependency` 标明失败模块。主模块返回负数时只跳过自身的退出函数。显式启用这一流程后，按 [Linux 装载逻辑](https://github.com/torvalds/linux/blob/v6.1/kernel/module/main.c#L2304-L2318)记录正数并继续执行。各模块共用同一来宾及服务预算。遇到意外陷阱或未支持的导入时立即停止，不再调用来宾函数。

### 绑定依赖模块里的驱动对象

沿用[依赖示例](#运行选定的依赖模块)的三个模块。将下面的配置保存为 `life.json`，执行[跟踪示例](#跟踪初始化与卸载)中的第二条命令。`life_events` 首字节为 `05` 时会执行注册。i386 需要把 `driver_offset` 改为 4，三个文件都改用 `I386` 前缀。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "cleanup": true,
    "resolve_dependencies": true,
    "dependency_lifecycle": ["life_base", "life_bridge"],
    "share_imports": true,
    "import_data": {
      "life_events": {"size": 4096, "writable": true, "bytes_hex": "05"}
    },
    "driver_policy": {"debugfs": "off", "cxl_einj": "off"},
    "driver_registrations": [
      {"dependency_id": "life_base", "bus": "platform", "driver": "life_platform", "errno": 0},
      {"dependency_id": "life_bridge", "bus_type": "life_bus", "errno": 0},
      {"dependency_id": "life_bridge", "device_driver": "life_child",
       "driver_offset": 8, "bus_symbol": "life_bus", "name": "life", "errno": 0}
    ],
    "deferred_work": [
      {"dependency_id": "life_bridge", "work": "life_work", "function": "idle"}
    ]
  }
}
```

`dependency_id` 可以用于总线驱动记录、`bus_type`、`device_driver`、`deferred_work`、`class`、`misc`、`led_trigger`、`genl_family`、`pernet_device` 和 `pernet_subsys`，也可用于 `netdevice_notifier`、`inetaddr_notifier`、`inet6addr_notifier`、`pm_notifier`、`cpu_pm_notifier` 和 `netlink_notifier`。取值必须出现在 `dependency_lifecycle` 中。省略时使用主模块。加载器只在选定模块中查找对象、所有者或回调，找不到同名符号时不会改用其他模块。记录内的 `owner` 是选定模块地址，外层的 `driver_registrations.owner` 是主模块地址。

调用 [driver_register](https://github.com/torvalds/linux/blob/v7.0/drivers/base/driver.c#L212) 时，`driver_offset` 表示 `device_driver` 相对外层对象的字节偏移，独立对象填零。起始的三个指针依次指向名称、总线和所有者。总线须已在同一模块中注册。注销驱动时会再次核对三个字段。先注销驱动，再注销总线。不执行设备探测。结合 `--driver-layouts` 和 `--import-addresses` 使用时，按链接顺序逐一指定 `--import-provider ID=MODULE`。换用其他构建时先核对配套内核的 BTF 布局。

若要在 `life_base` 里再测试两种注册，把 `life_events` 的 `bytes_hex` 改为 `"09"`，在平台驱动后面插入下面两条记录。三个模块里都有同名局部对象。核对两个地址是否都来自 `life_base`，五条记录的注销次序应依次为 5、4、3、2、1。

```json
[
  {"dependency_id": "life_base", "misc": "life_misc", "errno": 0},
  {"dependency_id": "life_base", "led_trigger": "life_led", "errno": 0}
]
```

如果依赖通过 `INIT_WORK` 在执行时初始化工作项，请在对应的 `deferred_work` 条目中明确指定 `function`。例如，`rfkill` 在执行时给 `rfkill_global_led_trigger_work` 设置 `rfkill_global_led_trigger_worker` 回调，BSS 里的对象没有静态回调重定位。监督器会在入队前核对来宾写入的实际地址。

示例还通过 [CXL 协议错误通知接口](https://github.com/torvalds/linux/blob/v7.0/drivers/acpi/apei/ghes.c#L712-L730)登记、移除一个空闲工作项。监督器核对声明的对象和回调。同一时间只能登记一个工作项，重复登记或没有匹配项时注销均返回 `-22`。`deferred_work.items[].cxl_cper` 只统计成功次数。来宾不接收错误记录，也不启动工作线程。`cxl_einj` 只接受 `"off"`，向[可用性查询](https://github.com/torvalds/linux/blob/v7.0/include/cxl/einj.h#L38)返回假。关闭 `debugfs` 后，[debugfs_create_bool](https://github.com/torvalds/linux/blob/v7.0/fs/debugfs/file.c#L947-L953) 不创建条目。在 `dependencies_ready` 应观察到三条活动注册和一个已登记的工作项。在 `dependencies_cleaned` 应观察到零条活动注册和一次空闲取消。

### 在多模块间共享外部地址

用 `--import-provider ID=MODULE` 逐个指定依赖，先写被依赖的模块。`ID` 是执行清单中的编号。运行时要在清单中用相同编号绑定相同文件。这个例子省略 `kernel_id` 与 `resolve_dependencies`。准备脚本只读取列出的文件，不修改清单，也不运行模块。

配合 `--import-addresses` 使用时，脚本先按加载顺序解析各模块提供的符号，再对剩余导入应用 `--per-cpu`、`--tty-termios` 和 `--bitmap-abi`。这些选项也覆盖只有依赖模块才引用的内核符号。多个模块对同一外部符号要求的 CRC 必须一致。已由前序模块提供的定义不会再次绑定到同名内核符号。

例如 x86-64 主模块只导入栈保护变量，依赖还用到 `__preempt_count` 和 `cpu_number`。此时 `--per-cpu` 会把三项绑定到同一个初始模板。省略这些符号的普通 `import_data` 页及 `import_kinds` 声明，核对报告中的地址是否等于 `per_cpu_base` 加各自偏移。运行期任务位置和后续写入仍需来宾证据。

可选用架构前缀相同的 `shared-user.ko` 和 `shared-provider.ko` 测试文件。分别将 `USER_KO` 和 `PROVIDER` 设为它们的路径，`KERNEL` 指向配套的内核 ELF，输入配置保存为 `inputs.json`。

```json
{
  "environment": {
    "cpu": {"backend": "unicorn"},
    "symbol": "init_module",
    "import_kinds": {"strlen": "function"},
    "import_data": {
      "shared_data": {"size": 4096, "writable": true, "bytes_hex": "28"}
    }
  }
}
```

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel "$KERNEL" --options inputs.json --module-id consumer \
  --import-addresses --import-provider support="$PROVIDER" "$USER_KO" \
  > execution.json
```

脚本核对架构、内核发行版本、依赖顺序以及双方都有的符号版本，按顺序写入 `dependency_ids`。它先去掉前置模块已经导出的符号，再按名称汇总剩余引用。一个模块中的直接调用可以确定另一个模块所保存的函数指针类型。类型冲突、重复导出和未使用的声明会报错。

仍有外部声明时，脚本会写入 `"share_imports": true`。本次运行中，同名 `import_data` 共享一份私有存储，同名函数共用一个调用入口，`opaque` 地址仍不映射。手工配置时也能配合自动解析的依赖列表使用。默认情况下，声明仅用于主模块。

按上述配置绑定 `consumer` 和 `support` 后，`init_status` 为零，`checked_versions` 为 `0x1`，`strlen` 被调用两次。提供方将同一字节从 40 改为 42。`declared_imports` 列出声明的地址，由实际模块导出的 `shared_update` 不在其中。

### 提供只读模块数据

独立模块需要读取外部对象时可使用 `import_data`。将 `X64-data-O2.ko` 或 `AArch64-data-O2.ko` 绑定为 `demo`。下例核对 `flags` 的首个 32 位值，再把第二个值 37 和 `limits` 的首个值 5 相加，预期返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_data",
    "arguments": [0],
    "import_data": {
      "limits": {"size": 4096, "bytes_hex": "0500"},
      "flags": {"size": 4096, "bytes_hex": "7856341225000000"}
    }
  }
}
```

最多提供 256 个具名对象。每个 `size` 须在 4096 到 65536 之间且为 4096 的倍数。可选的 `bytes_hex` 按来宾字节序提供开头的内容，其余字节为零。每个私有映射都计入 `memory_limit`，末尾留一个未映射的保护页。报告的 `declared_imports` 列出 `kind`、`address` 和 `size`。对象内的指针须已是有效的来宾地址。

主模块必须引用每个对象。名称不能与 `import_kinds` 重复，不能覆盖已有提供方或代替函数。两类声明合计最多 4096 项。写入只读对象或访问保护页会触发来宾故障。若要直接使用已链接内核中的数据，请单独使用 `kernel_id`。

在 x86-64 上，`movabs r64, imm64` 可以先算出对象之前的基址。例如元素占 8 字节、下标从 1 开始时，基址可以是 `array - 8`。这种立即数的 `R_X86_64_64` 负加数允许落在前一个保护页内。该页仍然不可访问。存储的指针和绝对内存操作数使用相同负偏移时会被拒绝。依赖内核地址布局时请使用匹配的已链接内核。

### 核对 i386 直接映射地址

有些 i386 模块会把内核对象的地址减去 `CONFIG_PAGE_OFFSET`，计算 `__pa_symbol(S)`。需要模拟这种运算时，在 `import_data` 中为该对象填写 `i386_page_offset`。将 `I386-page-3g.ko` 绑定到 `demo` 可验证 3 GiB 用户空间布局。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo",
    "cpu": {"backend": "unicorn"}, "symbol": "page_address",
    "import_data": {
      "empty_zero_page": {"size": 4096, "i386_page_offset": "0xc0000000"}
    }
  }
}
```

返回值应等于 `declared_imports.empty_zero_page.physical_address`。来宾只能通过虚拟地址 `address` 访问这页数据，地址值等于 `physical_address` 加上 `i386_page_offset`。模拟物理地址没有映射，只在本次执行中充当数值，不能用来读取宿主内存或真实页描述符。

所有选中的页必须采用同一种 [x86 内核地址布局](https://github.com/torvalds/linux/blob/v6.1/arch/x86/Kconfig#L1373-L1380)。可选偏移为 `0x40000000`、`0x78000000`、`0x80000000`、`0xb0000000` 和 `0xc0000000`。镜像内有配置记录时，准备脚本会核对该值。链接器要求 `R_386_32` 的加数恰好为偏移的相反数，同时能在长度已知的函数中解码出取地址的指令。访存位移或存入数据区的指针仍须落在对象内。普通导入页无需填写此字段。

### 写入私有导入对象

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_data",
    "arguments": [1],
    "import_data": {
      "flags": {"size": 4096, "bytes_hex": "7856341225000000", "writable": true},
      "limits": {"size": 4096, "bytes_hex": "05"}
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

只有 `flags` 可以写入。`data` 模块把第一个 32 位值改成 1 并返回零。从 `declared_imports` 给出的地址读取 8 字节，应得到 `0100000025000000`。报告给这个对象标出 `writable: true`。新执行实例仍从原始字节开始。

所有导入页都不可执行，默认只读。只有来宾确实需要更新的对象才指定 `writable`，例如初始状态已知的外部互斥锁。写入不影响原文件、其他执行实例或宿主内核。

### 调整数据包缓冲区

独立模块的[缓冲区助手](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L2437-L2527)读写来宾内存中的 `struct sk_buff` 和线性数据。LP64 内核把 `head` 和 `data` 存为 64 位指针，[`tail` 和 `end`](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L666-L674) 存为相对 `head` 的 32 位偏移量。i386 的这四个字段都直接存放 32 位指针。遇到 `sk_buff_data_t` 时，准备脚本还会核对其底层类型。三种架构的配置中都填写结构大小和各字段在结构中的**字节偏移**。同一版本的不同构建也可能不同。可用 `neverd types --no-debug --layout --type=sk_buff --json IMAGE` 查阅，或用[准备脚本](#用匹配的内核准备独立模块环境)自动填写。

下面的布局适用于仓库生成的 `X64-skb-O2.ko` 和 `AArch64-skb-O2.ko`。任选一份绑定为 `demo`。`guest_packet` 会核对返回指针、相邻字节、超长请求和带分片缓冲区的线性前缀，成功时返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_packet",
    "arguments": [0],
    "sk_buff_layout": {
      "size": 232, "len": 112, "data_len": 116,
      "tail": 188, "end": 192, "head": 200, "data": 208
    }
  }
}
```

- `skb_put` 扩展线性缓冲区，返回原尾部地址。`skb_push` 使用头部预留空间，返回新的数据指针。
- `skb_pull` 移动数据指针。请求超过总长时返回空指针，跨入分片内容时停止执行。
- `skb_trim` 缩短线性缓冲区，目标长度大于或等于原长度时保持不变。

换成 `I386-skb-O2.ko` 时，将 `size` 设为 192，其余字段按上例顺序依次填入 84、88、160、164、168 和 172。其他模块需按各自的构建核对。

将上例的 `arguments` 改为 `[9]` 可检查 [`skb_copy_bits`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L2776-L2866)。该用例从线性数据和头部预留区复制到单独的来宾缓冲区。偏移是相对 `data` 的有符号整数，负偏移最远可到 `head`。非空复制的结束位置最多到 `tail`。范围超过数据包总长时返回 `-EFAULT`，不写入目标。范围有效且长度为零时不访问负载。成功返回零，保留原有游标。

报告包含布局、调用次数和计入预算的头部字节数。每复制一字节负载，计一次读取和一次写入。字段关系不一致、游标空间不足、长度溢出或尝试缩短带分片的缓冲区时会报错。读取分片内容、源与目标重叠、读取 `head` 之前的字节或长度超出非负有符号 32 位范围时也会停止执行。所有读写都限定在来宾内存中。

### 分配线性数据包缓冲区

i386、x86-64 和 arm64 独立模块可以调用 [`__alloc_skb`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L604-L650)。配置 `heap` 和 `skb_allocator` 后，给 `prepare_linux_kernel.py` 加上 `--sk-buff`，脚本会根据配套 BTF 填写 `sk_buff_layout` 和 `skb_allocator.layout`。若已给出布局，两份结果必须一致。后者各字段是 `sk_buff` 内的字节偏移，只有两项例外。`shared_size` 是 `skb_shared_info` 的大小，`dataref` 是其中的偏移。`cloned` 指向克隆和头部标志所在的字节。目标类型没有 `_nfct` 或 `active_extensions` 时省略对应项。

需要明确指定目标的[对齐值](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L266-L268)和每种请求大小对应的**线性区可用容量**，单位为字节。单靠 BTF 无法确定分配器会给出多大的块。`alignment` 必须是来宾指针宽度到 4096 之间的二次幂。`capacities` 接受 1 到 4096 个不同的请求大小，容量应对齐且至少等于请求大小。第三个参数须为零，NUMA 节点须为 `-1`。请求未列出时停止，堆空间不足时返回空指针。

下面的紧凑布局仅供 `X64-skb_alloc-O2.ko` 或 `AArch64-skb_alloc-O2.ko` 使用。任选其一绑定为 `demo`。成功时来宾返回 `0x2A`，堆报告释放四次，存活数为零。将参数改成 `[2]` 后，4096 字节的线性区加上元数据会超过堆容量，来宾应走空指针路径并返回 `0x63`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_skb_cycle",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "sk_buff_layout": {
      "size": 96, "len": 48, "data_len": 52,
      "tail": 64, "end": 68, "head": 72, "data": 80
    },
    "skb_allocator": {
      "alignment": 64,
      "capacities": [{"size": 42, "capacity": 128}, {"size": 4096, "capacity": 4096}],
      "layout": {
        "sk": 16, "_skb_refdst": 24, "destructor": 32, "_nfct": 40,
        "cloned": 56, "active_extensions": 57, "transport_header": 58,
        "mac_header": 60, "truesize": 88, "users": 92,
        "shared_size": 32, "dataref": 8
      }
    }
  }
}
```

一个来宾堆块依次放置对齐后的头结构、线性区和对齐后的共享结构，三者合计为 `truesize`。两个引用计数初值都是 1，数据和尾部游标都从线性区起点开始，负载按堆策略填充。`consume_skb`、`kfree_skb`、`kfree_skb_reason` 和传入空套接字的 [`sk_skb_reason_drop`](https://github.com/torvalds/linux/blob/v6.18/include/linux/skbuff.h#L1251-L1258) 接受空缓冲区指针或本服务分配的独占缓冲区。释放前须先出队。克隆、分片、共享结构被修改、存在外部引用、重复释放或跨分配器释放时停止执行。此模型不模拟 slab 缓存、设备收发和丢包跟踪。

### 按中断掩码释放网络数据包

单一进程上下文调用 [`__dev_kfree_skb_any`](https://github.com/torvalds/linux/blob/v5.10/net/core/dev.c) 或 [`dev_kfree_skb_any_reason`](https://github.com/torvalds/linux/blob/v6.18/net/core/dev.c#L3213-L3241) 时，按调用点的来宾中断掩码决定释放时机。开中断时立即释放。i386 和 x86-64 的 IF 位为 0，或 arm64 的 DAIF.I 位为 1 时，数据包进入待回收队列。受检 arm64 的初始状态为关中断。`__dev_kfree_skb_irq` 和 `dev_kfree_skb_irq_reason` 始终延迟释放。四个函数均接受空指针，非空数据包须满足 `consume_skb` 的独占条件。

延迟释放需要在 `skb_allocator.layout.cb` 指定 48 字节控制区的起始偏移。`--sk-buff` 可以从 BTF 读取该字段。没有 `cb` 的旧显式布局仍可立即释放。入队时将 32 位原因写入 `cb` 开头，将 `users` 清零，再通过 `next` 插到来宾 CPU 的完成队列头部。首次入队后可以从 `skb_allocator.tx_completion` 的 `head` 和 `pending` 查看队首和数量。排队期间堆块保持占用，不能重复释放。模型不运行网络发送软中断，重新开中断也不会清空队列。

### 为接收缓冲区预留包头空间

[`__netdev_alloc_skb`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L676-L736) 保存可为空的设备指针，并将 `data` 和尾部游标向前移动 [`NET_SKB_PAD`](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L3002-L3004) 字节。用 `skb_allocator.netdev.padding` 指定该值，取 32 到 4096 之间的二次幂。`netdev.capacities` 中的 `size` 是**预留前的请求大小**，`capacity` 是**包含预留区的总可用容量**。只使用接收分配时可以省略普通的 `skb_allocator.capacities`。两张表合计最多 4096 项。

使用 `--sk-buff` 可核对 `layout.dev` 紧跟两个队列指针。根据内核和分配标志，为每种接收请求填写实测的页片段标志 `head_frag`。模型把标志写入头部，在释放时检查它是否保持不变。线性数据放在独占的来宾堆块中，不分配共享页池，也不模拟网络输入。

将 `X64-skb_alloc-O2.ko` 或 `AArch64-skb_alloc-O2.ko` 绑定为 `demo`，执行 `guest_netdev_cycle`。两种分配都成功释放后，堆中应无存活对象，返回值为 `0x2A`。下列紧凑偏移仅适用于该测试模块。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "symbol": "guest_netdev_cycle",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 165},
    "sk_buff_layout": {
      "size": 96, "len": 48, "data_len": 52,
      "tail": 64, "end": 68, "head": 72, "data": 80
    },
    "skb_allocator": {
      "alignment": 64,
      "netdev": {
        "padding": 64,
        "capacities": [
          {"size": 42, "capacity": 256, "head_frag": false},
          {"size": 43, "capacity": 256, "head_frag": true}
        ]
      },
      "layout": {
        "dev": 16, "sk": 24, "_skb_refdst": 32, "destructor": 40,
        "cloned": 56, "active_extensions": 57, "transport_header": 58,
        "mac_header": 60, "truesize": 88, "users": 92,
        "shared_size": 32, "dataref": 8
      }
    }
  }
}
```

### 追加 Netlink 属性

在[数据包缓冲区示例](#调整数据包缓冲区)中改用 `"symbol":"guest_attributes"` 和 `"arguments":[0]`，即可在 i386、x86-64 和 arm64 上核对六个[属性函数](https://github.com/torvalds/linux/blob/v6.12/lib/nlattr.c#L848-L1078)。用例验证数据包长度、尾部位置、标志、填充和剩余容量，成功时返回 42。

| 导入函数 | 成功时的结果 | 空间不足 |
| --- | --- | --- |
| `nla_put`、`nla_put_64bit` | 将负载复制到属性头后，返回零 | `-EMSGSIZE` |
| `nla_put_nohdr` | 直接复制负载，返回零 | `-EMSGSIZE` |
| `nla_reserve`、`nla_reserve_64bit` | 写入属性头，保留原有负载字节，返回属性头地址 | 空指针 |
| `nla_reserve_nohdr` | 清零整个预留区，返回起始地址 | 空指针 |

属性头由两个小端 16 位字段组成，依次是包含头部的长度和类型的低 16 位。每次追加都按四字节对齐并清零填充区。[x86](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Kconfig) 和 [arm64](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/Kconfig) 都选择 `HAVE_EFFICIENT_UNALIGNED_ACCESS`，因此 [64 位负载变体](https://github.com/torvalds/linux/blob/v6.12/include/net/netlink.h) 使用相同的对齐方式。

带分片的包按零剩余空间处理。空间不足时不改包，也不读取源负载。零字节无头追加要求线性包。不支持的长度、输入与输出重叠或无法访问的内存会使调用停止。元数据与属性字节一起提交，只在来宾内存中构造消息。

### 读取 Netlink 属性

用 `I386-strings-O2.ko`、`X64-strings-O2.ko` 或 `AArch64-strings-O2.ko` 调用 `guest_attribute_copies`，参数为零。用例检查二进制和字符串复制，成功返回 42。这些独立模块导入函数读取来宾四字节 `nlattr` 头中的长度，无需配置包布局。

- [`nla_memcpy`](https://github.com/torvalds/linux/blob/v6.12/lib/nlattr.c#L779-L798) 取负载长度和请求字节数的较小值进行复制，返回实际复制的字节数，不计补零部分。
- [`nla_strscpy`](https://github.com/torvalds/linux/blob/v6.12/lib/nlattr.c#L716-L755) 成功时返回源长度，截断或容量为零时返回 `-E2BIG`。容量超过 65,535 时，在内核会发出警告的位置停止执行。
- 旧版 [`nla_strlcpy`](https://github.com/torvalds/linux/blob/v5.10/lib/nlattr.c#L670-L697) 在容量不足时仍返回源长度。

两个字符串函数只扣除一个末尾 NUL，保留中间的 NUL。容量大于零时会留出终止字节。三个函数都会把目标区域的剩余部分补零。长度无效、负载与目标重叠、内存不可访问或助手字节预算耗尽时，调用停止。

### 将缓冲区加入和移出队列

把 `I386-skb_queue-O2.ko`、`X64-skb_queue-O2.ko` 或 `AArch64-skb_queue-O2.ko` 绑定为 `demo`。例程从两端入队，移除中间节点，再次使用已移除的缓冲区。成功返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_queue_round_trip",
    "spinlock_layout": "qspinlock"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

在 `prepare_linux_kernel.py` 中加 `--skb-queue` 可从配套内核的 BTF 核对队列头、节点、锁偏移和锁类型。仅符合下述布局时才会写入 `"spinlock_layout": "qspinlock"`。它可单独使用，也可和 `--sk-buff` 一起查询，后者另外提供数据游标偏移。

独立模块需先核对对应内核的 [队列布局](https://github.com/torvalds/linux/blob/v6.12/include/linux/skbuff.h#L2135-L2147)。空队列 `sk_buff_head` 的两个指针都指向自身，32 位的 `qlen` 为零，四字节 qspinlock 未上锁。下表中的大小和偏移量均以字节计。

| 来宾 | 大小 | `next` | `prev` | `qlen` | 锁 |
| --- | ---: | ---: | ---: | ---: | ---: |
| i386 | 16 | 0 | 4 | 8 | 12 |
| x86-64、arm64 | 24 | 0 | 8 | 16 | 20 |

新节点开头的两个指针都应为空。入队和移除节点不访问负载，无需提供 `sk_buff_layout`。

- `skb_queue_head` 和 `skb_queue_tail` 分别从队首、队尾入队。
- `skb_dequeue` 和 `skb_dequeue_tail` 分别从队首、队尾移除并返回节点。空队列返回空指针。
- `skb_unlink(节点, 队列)` 按地址移除节点。三种移除操作都会清空该节点的两个链接。

两端操作检查队列头和相邻链接，移除中间节点时还会沿链表核对归属。读写均计入 `helper_bytes`。更新前先检查全部写入目标。单个调用者在处理期间暂停，返回时中断掩码和未上锁的锁字保持不变。锁忙时停止执行。该布局不适用于调试锁、RT 锁或多方并发写入。

[`skb_queue_purge`](https://github.com/torvalds/linux/blob/v5.10/net/core/skbuff.c) 和 [`skb_queue_purge_reason`](https://github.com/torvalds/linux/blob/v6.12/net/core/skbuff.c#L3691-L3707) 清空空队列时只需 `spinlock_layout: "qspinlock"`。非空队列还需要 `skb_allocator`，每个节点必须是由它分配、仍然存活的独占线性包。两个函数先核对完整链表、计数、归属和全部写入目标，再清空链接、恢复空队列头并立即释放全部包。设备待回收队列中的包不能用此方法释放。原因参数不产生丢包跟踪记录。

### 跟踪可抢占 RCU 读锁

独立模块可用 `rcu_read` 将 [`__rcu_read_lock` 与 `__rcu_read_unlock`](https://github.com/torvalds/linux/blob/v6.18/kernel/rcu/tree_plugin.h#L364-L423) 绑定到来宾内存中的同一个任务。将 `I386-rcu-O2.ko`、`X64-rcu-O2.ko` 或 `AArch64-rcu-O2.ko` 绑定为 `core`。此例检查嵌套读锁，深度恢复到零时返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_rcu",
    "cpu": {"backend": "unicorn"},
    "heap": {"size": 4096, "fill": 0},
    "arguments": ["0x60000000", 0],
    "rcu_read": {
      "task": "0x60000000",
      "nesting_offset": 16,
      "special_offset": 20
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

上例的偏移仅适用于测试模块。实际模块需指定任务地址，可用 `prepare_linux_kernel.py --task-state` 和配套 BTF 核对 `task_struct.rcu_read_lock_nesting`（32 位有符号整数）及 `rcu_read_unlock_special`（四字节联合体）。没有 BTF 时需填写两个对齐的字节偏移。arm64 可以在配置 `current_task` 内存块后指定 `"task":"current_task"`，由执行器核对 `SP_EL0`。已配置的 `mutex_owner`、`wait_event` 和 `schedule_task` 必须与此处的任务一致，两个 RCU 字段也不能与睡眠状态重叠。报告记录任务地址和偏移，嵌套计数在多次来宾调用之间保留。

模型限定一个 PREEMPT_RCU 调用者，无严格宽限期工作、上下文切换和回调。负计数、无匹配的解锁或加锁后超过 `INT_MAX / 2` 都会停止执行。只有最外层解锁检查特殊状态字，非零时保留原计数并停止。模型不会启动宽限期线程。

### 核对单个任务的条件等待

在 i386、x86-64 或 arm64 上使用 `wait_event-O2.ko`。测试模块用一页零填充的来宾内存表示任务，状态字段位于偏移 16。它检查链表、重复准备、独占等待和信号中断，成功时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_wait_event",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 0},
    "spinlock_layout": "qspinlock",
    "wait_event": {
      "task": "0x60000000",
      "state_offset": 16,
      "wake_function": "0x51000200",
      "prepare": [
        {"state": 1},
        {"state": 2},
        {"state": 258},
        {"state": 1, "interrupted": true}
      ]
    }
  }
}
```

独立驱动需要对齐的任务地址和可写状态字段的字节偏移。arm64 配置了 `current_task` 时，用 `"task":"current_task"` 选择 SP_EL0 指向的任务。`mutex_owner` 若存在也必须与它一致。可给[配置脚本](../../scripts/prepare_linux_kernel.py)加 `--wait-queue`，从 BTF 读取队列布局和 `task_struct.__state` 或旧版 `state`。加 `--module-btf` 使用模块类型。显式指定的 `state_offset` 和 `state_size` 必须与 BTF 相符。不用 BTF 时宽度默认为 4 字节，LP64 也可以指定 8 字节。

[`init_wait_entry`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/wait.c#L242-L249) 写入任务指针和 `autoremove_wake_function` 的地址。模块若导入该函数且只取其地址，给 `import_kinds` 中的对应项填 `"function"`，省略 `wake_function` 即可。其他情况应提供观察到的来宾地址。模拟器不调用该指针。

每次 `prepare_to_wait_event` 对应一条 `prepare`，最多 256 条。支持的[任务状态](https://github.com/torvalds/linux/blob/v6.12/include/linux/sched.h#L95-L129)有可中断（1）、不可中断（2）、普通（3）、可终止（258）和空闲（1026）。可中断和可终止状态还可带冻结标志（`0x2001`、`0x2102`）。状态含可中断或可终止位时，可给尚未入队的等待项指定 `interrupted`，模拟待处理信号并返回 `-ERESTARTSYS`（−512）。否则普通等待项排在优先项之后，独占等待项排在队尾，重复准备保持原位。[`finish_wait`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/wait.c#L333-L357) 恢复运行状态和自指链表。`wait_event` 报告包含已消费次数、中断次数、活动等待项和任务状态。该模式只处理一个调用者，不能与 `kernel_thread` 一起使用，不执行调度和回调。

#### 回放等待期间的唤醒

同一模块的 `guest_wait_resume` 会检查两次 `schedule` 返回后到下一次准备之间的队列状态，成功时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_wait_resume",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 0},
    "spinlock_layout": "qspinlock",
    "wait_event": {
      "task": "0x60000000",
      "state_offset": 16,
      "wake_function": "0x51000200",
      "prepare": [
        {"state": 2, "resume": "event"},
        {"state": "0x2102", "resume": "signal"},
        {"state": "0x2102", "interrupted": true}
      ]
    }
  }
}
```

只有当本次准备确实在[等待循环](https://github.com/torvalds/linux/blob/v6.1/include/linux/wait.h#L278-L298)里调用 `schedule` 或 `schedule_timeout` 时才填 `resume`。`event` 表示[事件唤醒成功](https://github.com/torvalds/linux/blob/v6.1/kernel/sched/wait.c#L385-L395)，等待项立即恢复自指。`signal` 表示[任务被信号直接唤醒](https://github.com/torvalds/linux/blob/v6.12/kernel/signal.c#L715-L729)，任务恢复运行，等待项仍在队列。下一条必须是相同状态的中断记录，由该次准备退队并返回 `-ERESTARTSYS`。缺少、多出或重复调用 `schedule` 都会停止执行。`wait_event` 报告的 `event_wakes` 和 `signal_wakes` 分别统计两种唤醒。模拟器不切换任务、不设置信号位、不冻结进程，也不替驱动改变等待条件。如果等待前还单独检查是否需要调度，只在确认没有待调度请求时设置 `driver_policy.need_resched` 为 false。

#### 回放定时等待队列

[定时等待循环](https://github.com/torvalds/linux/blob/v6.1/include/linux/wait.h#L358-L388) 直接使用 `wait_event` 的任务，无需填写 `schedule_task`。每次 `schedule_timeout` 调用都要配一条 `delays` 记录，`state` 必须和当前等待项一致。

把 `wait_event-O2.ko` 绑定为 `core`，调用 `guest_timed_wait`。第一次等待被事件唤醒，剩余三个节拍。第二次等待超时，驱动再次检查条件后调用 `finish_wait`。最后一次独占等待被信号中断。测试函数返回 42，`jiffies` 最终为 14。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "symbol": "guest_timed_wait",
    "arguments": [0],
    "heap": {"size": 4096, "fill": 0},
    "spinlock_layout": "qspinlock",
    "jiffies": 7,
    "wait_event": {
      "task": "0x60000000", "state_offset": 16,
      "wake_function": "0x51000200",
      "prepare": [
        {"state": 1, "resume": "event"},
        {"state": 1, "resume": "timeout"},
        {"state": 1},
        {"state": 258, "resume": "signal"},
        {"state": 258, "interrupted": true}
      ]
    },
    "delays": [
      {"op":"schedule_timeout","state":1,"timeout":5,"ticks":2,"elapsed_ns":20},
      {"op":"schedule_timeout","state":1,"timeout":3,"ticks":4,"elapsed_ns":40},
      {"op":"schedule_timeout","state":258,"timeout":3,"ticks":1,"elapsed_ns":10}
    ]
  }
}
```

只有定时器确实到期且剩余节拍为零时才用 `"resume":"timeout"`。任务恢复运行，等待项保留在队列中，等待下一次准备或清理。是否刚好在截止时满足条件由来宾代码判断，包括条件成立时返回 1 的情况。计时器唤醒次数记在 `wait_event.timeout_wakes`。等待项链接、任务状态和节拍计数一起更新。

### 管理等待队列

把 `X64-wait-O2.ko` 或 `AArch64-wait-O2.ko` 绑定为 `demo`。两个参数是样例预期的优先位和是否单设优先独占入口。它会检查入队顺序、回调和私有数据、独占冲突以及移除后复用。成功时返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_wait_round_trip",
    "arguments": [16, 1],
    "spinlock_layout": "qspinlock",
    "gki": "android17-6.18"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

使用 `I386-wait-O2.ko` 时，把示例里的 `gki` 字段换成 `"waitqueue_abi":{"priority_flag":16,"wake_returns_count":true,"separate_exclusive":true}`。i386 的分支差异需要显式指定。

给[配置脚本](../../scripts/prepare_linux_kernel.py)加上 `--wait-queue`，可从配套内核的 BTF 核对两种队列头、等待项、链表和锁类型。三种架构都可与 `--sk-buff`、`--skb-queue` 一起查询结构布局。独立模块的 `__init_waitqueue_head` 和 `__init_swait_queue_head` 都将队列头起始处的四字节 qspinlock 清零，再建立自环。i386 队列头占 12 字节，链表偏移 4。LP64 队列头占 24 字节，链表偏移 8。简单等待队列还可用于下文的完成量。调试锁和 RT 锁不适用。

[普通等待项](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/wait.c#L7-L66)起始处为 32 位标志。i386 等待项占 20 字节，两个链表指针从偏移 12 开始。LP64 等待项占 40 字节，指针从偏移 24 开始。首次插入时链接可以全零或指向自身，也可以复用 `remove_wait_queue` 移除的节点。移除时保留标志，写入 [Linux 链表的失效标记](https://github.com/torvalds/linux/blob/v6.12/include/linux/poison.h#L15-L22)。[i386](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Kconfig#L1540-L1543) 对应的值为 `0x100` 和 `0x122`。更新前先核对节点归属、双向链接和所有写入目标。锁忙或链表异常会停止执行。

- `add_wait_queue` 清除独占位，插到队首连续的优先等待项之后。`add_wait_queue_exclusive` 设置独占位并追加到队尾。
- `add_wait_queue_priority` 的行为由[所选分支](android-gki-kernels.md#等待队列助手)决定。[分设入口的版本](https://github.com/torvalds/linux/blob/v6.18/kernel/sched/wait.c#L36-L62)中，`add_wait_queue_priority_exclusive` 同时设置优先和独占两位。若队首已有优先等待项，返回 `-EBUSY`，保留设置后的标志，链接不变。
- `__wake_up`、`__wake_up_sync` 和 `__wake_up_sync_key` 仅处理空队列。队列非空时需要执行回调和调度，当前会明确停止。助手保留调用者的中断掩码。

优先入队、判定有歧义的队首标志和确定 `__wake_up` 返回类型时，需提供 `gki` 或 `waitqueue_abi`，两者只能选一个。例如[上游 Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/kernel/sched/wait.c#L136-L156)可用 `"waitqueue_abi":{"priority_flag":32,"wake_returns_count":false,"separate_exclusive":false}`。Android 6.1 分支的唤醒函数会返回计数。优先位可选 0（无此功能）、16 或 32。单设优先独占入口时要求优先位为 16，唤醒函数返回计数。报告会列出所选 ABI。仅凭 BTF 的结构布局不能推导这些约定。

### 发送和领取完成通知

把 `X64-completion-O2.ko` 或 `AArch64-completion-O2.ko` 绑定为 `demo`。示例连续发送两次通知，核对带超时的等待、中断屏蔽、广播和计数饱和，成功返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_completion_round_trip",
    "spinlock_layout": "qspinlock",
    "gki": "android16-6.12"
  },
  "run": {"limits": {"instructions": 10000}}
}
```

使用 `I386-completion-O2.ko` 时省略 `gki`。独立模块可用[配置脚本](../../scripts/prepare_linux_kernel.py)的 `--completion` 从 BTF 核对 `struct completion`。起始处是四字节 `done` 计数器。i386 的完成量占 16 字节，`swait_queue_head` 位于偏移 4。LP64 的完成量占 32 字节，队列头位于偏移 8。先将 `done` 清零，再调用 `__init_swait_queue_head` 初始化队列头，也可以由模块内联完成。

- `complete` 将计数加一，最多加到 `UINT_MAX`。`complete_all` 直接设为 `UINT_MAX`，此后每次等待都能成功且计数保持不变。发送通知要求等待链表为空。
- `completion_done` 只查询，`try_wait_for_completion` 尝试领取一次。计数为零时两者都返回假。
- 有可用通知时，`wait_for_completion` 和 `_io` 无返回值，`_interruptible`、`_killable` 和 `_state` 返回 0。所支持的 GKI 分支从 6.1 开始提供 `wait_for_completion_state`。四种 `_timeout` 入口返回完整的超时参数，参数为零则返回 1，不推进来宾时间。
- 等待成功后打开来宾中断。发送、查询和非阻塞尝试保留原中断屏蔽状态。没有通知时默认停止。在 `spinlock_layout` 为 `qspinlock` 时，可将 `driver_policy.completion_timeouts` 设为 `"expire"`，为 `wait_for_completion_timeout` 和 `wait_for_completion_io_timeout` 提供超时结果。要求超时值小于来宾 `LONG_MAX`（i386 为 `0x7fffffff`）且等待链表为空。此时返回 0，并增加 `expired_completions`，不修改完成量、不推进来宾时钟，也不调度其他任务。

计数和返回约定见 [Linux 完成量实现](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/completion.c)。

### 核对内核链表相邻节点

i386、x86-64 和 arm64 驱动可以调用 [Linux 6.1 的链表检查函数](https://github.com/torvalds/linux/blob/v6.1/lib/list_debug.c) `__list_add_valid`、`__list_del_entry_valid`，也支持[新版的 `_or_report` 入口](https://github.com/torvalds/linux/blob/v6.12/lib/list_debug.c)。初始化空链表时，在 `struct list_head` 的两个指针字段 `next`、`prev` 都写入链表头自身的地址。`next` 位于偏移 0，`prev` 在 i386 上位于偏移 4，在 LP64 上位于偏移 8。

插入前检查相邻节点是否互相指向，以及新节点是否与其中之一重合。删除前检查前后节点是否都指回待删除节点。检查通过返回 1，分别按读取两个或四个指针计入 `helper_bytes`，即 i386 的 8 或 16 字节、LP64 的 16 或 32 字节。所有指针更新由驱动指令完成。检查只访问相邻节点。遇到空指针、未对齐、不可读或不一致的链接，执行会停在检查函数处，不模拟内核告警或崩溃处理。

### 执行模块中的自旋锁操作

独立模块采用四字节小端[排队自旋锁](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/qspinlock.h)时，可将 `spinlock_layout` 设为 `"qspinlock"`。把 `I386-spinlock-O2.ko`、`X64-spinlock-O2.ko` 或 `AArch64-spinlock-O2.ko` 绑定为 `demo`。本例嵌套两次保存和恢复中断掩码。成功时返回 `0x2A`，报告记录两次加锁、两次解锁，助手共读写 `0x1A` 字节。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_spinlock",
    "spinlock_layout": "qspinlock",
    "arguments": [0, 0]
  },
  "run": {
    "instruction_quantum": 1,
    "limits": {"instructions": 10000}
  }
}
```

[这些操作](https://github.com/torvalds/linux/blob/v6.12/include/linux/spinlock_api_smp.h)直接使用来宾内存。`_raw_spin_lock` 将空闲锁从 0 改成 1，`_raw_spin_unlock` 只清除最低字节。遇到非零锁值，`_raw_spin_trylock` 返回 0。阻塞式加锁遇到竞争、解锁未持有的锁或释放带有等待者的锁时，执行停止。

`_raw_spin_lock_irqsave` 和 `_raw_spin_unlock_irqrestore` 配对保存和恢复[来宾中断掩码](#保存与恢复中断掩码)。`_raw_spin_lock_irq` 和 `_raw_spin_unlock_irq` 分别无条件屏蔽和开启中断。i386 的 [`regparm(3)`](https://github.com/torvalds/linux/blob/v6.12/arch/x86/Makefile#L105-L116) 用 EAX 传入锁地址。保存时用 EAX 返回标志位，恢复时用 EDX 传入标志位。受检 CPU 执行掩码指令并计入指令预算。调用必须从入口首字节开始。

该模型限单个同步调用者。只有配置 `softirqs.lock_offset` 的 `_bh` 调用调整抢占计数。不支持等待者调度、lockdep、RT 或调试版布局。配置 `kernel_id` 时应省略此字段，使用所链接的内核实现。

### 执行排队读写锁操作

把 `I386-rwlock-O2.ko`、`X64-rwlock-O2.ko` 或 `AArch64-rwlock-O2.ko` 绑定为 `demo`。来宾连续取两次读锁，确认写锁无法进入，释放两次读锁后再检查写锁独占，最后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel", "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "rwlock_layout": "qrwlock",
    "symbol": "guest_rwlock", "arguments": [0]
  },
  "run": {"instruction_quantum": 1}
}
```

独立模块直接调用[读写锁助手](https://github.com/torvalds/linux/blob/v6.12/include/linux/rwlock_api_smp.h)时，使用 `rwlock_layout`。在 LP64 上可通过 `--driver-layouts` 核对内核 BTF 中的 `rwlock_t`、计数器和等待锁。i386 加上 `--module-btf` 可用模块类型核对相同字段。i386 使用同一种[排队读写锁](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/qrwlock_types.h#L11-L29)，大小为 8 字节，按 4 字节对齐。普通自旋锁和可睡眠的 `rw_semaphore` 各有自己的布局。

- `_raw_read_lock`、`_raw_read_trylock`、`_raw_read_unlock` 按[内核计数规则](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/qrwlock.h#L24-L114)每次增减 512。写锁占用低字节，值为 `0xff`。读写冲突时，尝试加锁返回零，两个字都保持原值。
- i386、x86-64 和 arm64 的 `_irq`、`_irqsave` 与 `_irqrestore` 还会改变或保存和恢复来宾中断掩码。改用无参数的 `guest_rwlock_irq` 可以检查嵌套恢复。
- 此模型只有一个同步调用者。需要阻塞、解锁类型不符、读计数溢出、有写者等待或等待锁非空时均停止。只有配置 `softirqs.lock_offset` 的 `_bh` 调用调整抢占计数。不支持等待者调度、RT 和调试锁布局。

### 执行模块中的互斥锁操作

对于已经初始化的普通非 RT、非调试互斥锁，独立模块可以用 `mutex_owner` 指定唯一调用者。锁起始处的[所有者字段](https://github.com/torvalds/linux/blob/v6.1/include/linux/mutex.h#L59-L65)在 i386 占 4 字节，在 x86-64 和 arm64 占 8 字节。该值是非零、8 字节对齐的来宾任务地址。若 arm64 配置了 `current_task`，使用 `"mutex_owner":"current_task"` 或该区块的实际地址。配置 `kernel_id` 时由内核提供实现，不能再指定该字段。

将 `NeverDLinuxKernelFixtures` 中的 `X64-mutex-O2.ko` 或 `AArch64-mutex-O2.ko` 绑定为 `demo` 后，下例检查加锁、所有者、尝试加锁失败及相邻字节，成功返回 `0x2A`。换成 `I386-mutex-O2.ko` 时，把参数和 `mutex_owner` 都改为 `"0xabc00100"`。此时任务地址必须能用 32 位表示，[最低三位留给锁状态](https://github.com/torvalds/linux/blob/v6.1/kernel/locking/mutex.c#L59-L76)。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_mutex",
    "mutex_owner": "0xffff8000abc00100",
    "arguments": ["0xffff8000abc00100"]
  }
}
```

`mutex_lock` 把调用者身份写入原来为零的所有者字段，`mutex_unlock` 检查身份后清零。内联读取和后续调用看到相同的来宾内存。`mutex_trylock` 遇到已占用的锁返回 0，不修改内存。`mutex_lock_interruptible` 和 `mutex_lock_killable` 仅支持立即成功的路径。`mutex_is_locked` 屏蔽低三位标志。尝试修改含等待或交接标志的锁、需要阻塞、错误解锁、销毁以及依赖调度器或锁调试的操作均会停止。

### 初始化模块的互斥锁

独立模块调用 [`__mutex_init`](https://github.com/torvalds/linux/blob/v6.12/kernel/locking/mutex.c) 或 [`mutex_init_generic`](https://github.com/torvalds/linux/blob/v7.0/kernel/locking/mutex.c) 时，先核对目标内核，再指定 `mutex_layout`。这些布局都要求非 RT、非调试的互斥锁，原始自旋锁占 4 字节，并启用 `CONFIG_MUTEX_SPIN_ON_OWNER`。初始化会清零所有者、等待锁和乐观自旋队列，让等待链表的两个指针都指向链表头。两个指针在 i386 的偏移为 12 和 16，在 x86-64 和 arm64 的偏移为 16 和 24。

| `mutex_layout` | 来宾写入范围 | `helper_bytes` |
|---|---|---|
| `ilp32-osq` | 初始化 4 字节对齐的 i386 互斥锁 | 20 |
| `lp64-osq` | 初始化前 32 字节，保留后面的字段 | 32 |
| `lp64-osq-clear-oem` | 另将偏移 32 和 40 的两个 64 位 Android OEM 字段清零 | 48 |

选项文件指定了 `mutex_layout` 时，`--driver-layouts` 会检查初始化函数的直接调用，并通过 BTF 核对互斥锁、等待锁、乐观自旋队列和链表指针。加 `--module-btf` 可使用模块自带的类型信息。

仅在启用 `CONFIG_ANDROID_VENDOR_OEM_DATA` 且初始化函数确实清零这两个字段时选 `lp64-osq-clear-oem`。对照 [Android 15 6.6](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/locking/mutex.c) 和 [Android 16 6.12](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/locking/mutex.c) 的实现可见，仅凭 `struct mutex` 大小无法区分这两种行为。未声明布局或目标范围不可写时，调用在写入前停止。仅初始化无需 `mutex_owner`，后续加锁时再指定。绑定了 `kernel_id` 的模块使用内核自身的实现。

延用上节任一模块，下例检查 OEM 字段、链表指针和相邻保护值。成功返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_mutex_init",
    "mutex_layout": "lp64-osq-clear-oem",
    "arguments": [5, 0]
  }
}
```

### 读取设备树数值

独立驱动可以通过下列命令读取一份真实节点配置。

```sh
python3 scripts/linux_device_tree.py /images/board.dtb \
  --node /spi@7000d400/cros-ec@0/keyboard-controller --device 0x5a00 > node.json
```

将输出的 `device_tree` 字段放入 `environment`。请使用镜像中真实存在的节点和驱动收到的来宾指针。输入格式和[进程属性](#读取指定的设备树属性)相同。`--device`、`--of-node`、`--fwnode` 分别声明 `struct device *`、`struct device_node *`、`struct fwnode_handle *`，同一节点可同时声明三种身份。这些地址只用于属性辅助函数，内联结构访问仍需实际来宾内存。

也可通过 `--dtb`、`--node` 和至少一个句柄直接向独立模块配置追加节点。已有的 `--options` 条目会保留，同一类型的重复句柄会被拒绝。这些选项只绑定属性，不设置函数参数，也不分配设备。

```sh
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel /images/boot.img --dtb /images/vendor_boot.img --dtb-index 1 \
  --dtbo /images/dtbo.img --dtbo-index 2 --node /soc/sensor@48 \
  --device 0x5a00 --options base.json /images/modules/sensor.ko > execution.json
```

每种句柄都必须符合来宾的指针宽度，避开零值和 Linux 错误指针区间。i386 的第四和第五个参数从栈读取，字符串指针各占 4 字节。数值属性保留声明的单元宽度，包括 64 位单元。

将 `I386-of-O2.ko`、`X64-of-O2.ko` 或 `AArch64-of-O2.ko` 绑定为 `demo`。下面的函数检查空标志并读取大端增益值，三种架构都返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sensor",
    "arguments": ["0x5a00"],
    "device_tree": [
      {"device":"0x5a00","properties":{"enabled":"","gain":"0000002a"}}
    ]
  }
}
```

`device_tree` 接受 1 到 256 个节点，与 `kernel_id` 互斥。每个节点的 `properties` 是完整的属性集合，使用原始十六进制字节。`""` 表示长度为零的属性。所有节点合计最多 4096 个属性，解码后最多 1 MiB。脚本会按照 [Linux 展开设备树的规则](https://github.com/torvalds/linux/blob/v6.12/drivers/of/fdt.c)补齐缺失的 `name`。节点内未列出的属性视为缺失。找不到对应类型的句柄时停止调用。报告列出节点、句柄、属性和字节数。

[设备和固件节点接口](https://github.com/torvalds/linux/blob/v6.12/drivers/base/property.c)可查询存在性、布尔值及 8、16、32、64 位数组。输出指针为空时查询元素个数，否则按来宾字节序复制指定的前几个元素并返回零。[Open Firmware 接口](https://github.com/torvalds/linux/blob/v6.12/drivers/of/property.c)还支持元素计数、32 和 64 位索引及四种宽度的变长数组。上限为零时只复制下限指定的个数。上限为正时检查整个字节长度，返回复制的完整元素数。

缺失的数值属性和无法整除的计数返回 `-EINVAL`。长度不足或超过最大值返回 `-EOVERFLOW`，保留目标缓冲区。空属性仍算存在。暂未模拟次级固件节点、ACPI、`struct property` 指针和实时设备发现。

[`of_get_property`](https://github.com/torvalds/linux/blob/v6.12/drivers/of/base.c) 返回只读来宾指针。若调用者提供长度指针，就写入实际字节数，包括空标志属性的零长度。属性缺失时返回空指针，长度保持不变。设备、固件节点和 OF 接口在一次执行中共享同一份内容。报告的 `bytes` 统计属性原始字节，`mapped_bytes` 统计含对齐填充和整页取整的来宾存储，后者计入 `memory_limit`。

三个接口的 `read_string` 成功时写入首个字符串指针并返回零。设备和固件节点的 `read_string_array` 以及支持起始下标的 `of_property_read_string_helper` 返回写入数量，输出为空指针时返回剩余数量。允许空字符串。达到请求数量后停止。遇到未终止的字符串时，已经写入的指针仍有效。例如 `"colors":"7265640000626c756500"` 依次存放 `red`、空串和 `blue`，第三个指针比属性首地址多 5 字节。

三个接口的 `match_string` 都返回首个区分大小写的匹配下标。OF 可以提前命中，设备和固件节点接口先检查整个字符串列表。缺失属性返回 `-EINVAL`，未匹配或没有剩余字符串返回 `-ENODATA`，未找到终止符返回 `-EILSEQ`。零字节标志的处理见 [GKI 差异](android-gki-kernels.md)。

### 查询可选模块符号

在 `modrequest-O2.ko` 中，来宾查询 `optional_read`、请求模块，再查询一次。两次查询都未找到符号，模块请求返回 −2，来宾核对结果后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_optional_symbol",
    "arguments": [0],
    "driver_policy": {"missing_symbols": ["optional_read"]},
    "module_requests": [
      {"name": "symbol:optional_read", "wait": true, "result": -2}
    ]
  }
}
```

`driver_policy.missing_symbols` 可声明 1 到 64 个不同的符号名，每个最多 255 字节。只有清单内的 [`__symbol_get`](https://github.com/torvalds/linux/blob/v6.1/kernel/module/main.c#L1133-L1149) 查询才返回空指针。不加载模块、不增加引用计数，也不查询宿主。遇到未声明的名字会停止执行。`symbol_misses` 按名称计数，来宾发起的模块请求由单独的 `module_requests` 记录提供结果。

### 回放模块请求

独立模块可通过 [`__request_module`](https://github.com/torvalds/linux/blob/v6.12/kernel/module/kmod.c#L108-L168) 请求格式化名称。[`request_module` 和 `request_module_nowait`](https://github.com/torvalds/linux/blob/v6.12/include/linux/kmod.h#L22-L24) 的 `wait` 分别为 `true` 和 `false`。将对应架构的 `I386-modrequest-O2.ko`、`X64-modrequest-O2.ko` 或 `AArch64-modrequest-O2.ko` 绑定为 `demo`。例子返回 `0x2A`，报告保留三次请求，包括重复的名称。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_requests",
    "module_requests": [
      {"name":"nhc_udp","wait":false,"result":-2},
      {"name":"demo-7-net-0f-4294967297-13","wait":true,"result":256},
      {"name":"nhc_udp","wait":false,"result":0}
    ]
  }
}
```

按调用次序提供 1 到 256 条记录。`name` 不能为空或含 NUL。根据 [`MODULE_NAME_LEN`](https://github.com/torvalds/linux/blob/v6.12/include/linux/module.h#L31) 和[指针宽度](https://github.com/torvalds/linux/blob/v6.12/include/linux/moduleparam.h#L19)，扣除结尾的 NUL 后，i386 最多 59 字节，x86-64 与 arm64 最多 55 字节。`result` 可为零或 −4095 至 −1 的错误码。同步请求还可返回最高 65535 的正等待状态，例中的 256 对应退出码 1。格式不支持、记录耗尽、名称或等待方式不一致时停止，未匹配的记录不会被消耗。用 `module_requests.consumed` 和 `module_requests.records` 检查已匹配的调用。整个过程不会调用宿主的模块加载器，也不会改变来宾已链接的依赖。

### 回放 I/O 端口读写

在 i386、x86-64 和 arm64 上运行 `*-port-O2.ko` 的 `guest_port`，可验证同样的六次读写。示例返回 42。x86 路径检查标量 `IN` 和 `OUT` 指令，arm64 路径检查对应的 `logic_*` 导入函数。所有操作都在访客内完成，不访问主机端口。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_port",
    "arguments": [768],
    "port_io": [
      {"op": "outb", "port": 46, "value": 32},
      {"op": "inb",  "port": 47, "value": "0xE9"},
      {"op": "outw", "port": 768, "value": "0xABCD"},
      {"op": "inw",  "port": 768, "value": "0x1234"},
      {"op": "outl", "port": 128, "value": "0xA5A5B6B6"},
      {"op": "inl",  "port": 768, "value": "0xFEDCBA98"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

`port_io` 按顺序列出 1 到 4096 次读写。操作和端口必须匹配，整个读写范围都要落在 0 到 65535 内。`value` 是 8、16 或 32 位无符号值，读时作为返回值，写时用于比对。遇到不匹配、缺少记录或记录耗尽时，执行在消费该项之前停止。比较 `port_io.consumed` 和 `port_io.transactions` 可以检查剩余记录。

### 申请 I/O 端口区间

`*-region-O2.ko` 中的 `guest_region` 申请并释放两个复用端口。第二个参数选择 64 位 `resource_size_t`，对 i386 也生效。成功时返回 42，活动记录数归零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_region",
    "arguments": [0, 1],
    "import_kinds": {"ioport_resource": "opaque"},
    "driver_registrations": [
      {"io_region": "sensor", "start": 46, "length": 2, "flags": "0x400000",
       "address_bits": 64, "region": "0x4A000000"}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

将 `ioport_resource` 声明为不透明导入。申请时逐项核对名称、起始端口、长度和标志。标志支持 0 和表示复用的 `0x400000`。`region` 可填写访客句柄，填零表示区间忙。已成功申请且尚未释放的区间不能重叠。释放时父资源和区间都必须一致。要在 i386 上使用 32 位 `resource_size_t`，把 `address_bits` 设为 32，第二个参数改为零。所有记录及同时提供的 `io_mappings` 必须使用相同的地址宽度。

### 复制平台设备的 I/O 资源和数据

`*-region-O2.ko` 的 `guest_platform_ports` 在访客栈上构造两个资源和四字节平台数据。示例添加设备再注销，返回 42。使用 i386 时将 `resource_size` 改为 32。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_platform_ports",
    "arguments": [0, 0],
    "import_kinds": {"ioport_resource": "opaque"},
    "driver_policy": {"acpi_resource_checks": "off"},
    "driver_registrations": [
      {"platform_device": "guest", "id": 7, "device": "0x4B000000",
       "resource_size": 64, "data_hex": "0001ff03",
       "io_resources": [
         {"start": 768, "length": 8, "name": "ctrl"},
         {"start": 776, "length": 2}
       ]}
    ]
  },
  "run": {"limits": {"instructions": 10000}}
}
```

仅在访客关闭 ACPI 资源检查时，将 `driver_policy.acpi_resource_checks` 设为 `"off"`，此时冲突检查直接返回。仅凭 `acpi_resources_are_enforced` 返回假无法断定访客忽略冲突。

`io_resources` 包含 1 到 64 个纯 `IORESOURCE_IO` 区间。有名称时精确匹配，省略表示空指针。按访客 `struct resource` 的实际字节数选择 `resource_size`，i386 支持 32 或 40，64 位目标支持 64 或 96。驱动复制平台数据时，用 `data_hex` 给出 1 到 4096 字节的准确内容。验证清理路径时，可以把 `resource_errno` 或 `data_errno` 设为 12 以模拟复制失败，也可以用 `add_errno` 模拟注册失败。查看 `driver_registrations.records` 中各步骤的状态可以区分失败和未执行。

### 映射 PCI 内存 BAR

使用 [`io_mappings`](#读取访客-io-映射) 提供只读的 PCI 内存 BAR 快照。`op` 填模块调用的 [PCI 映射函数](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/iomap.c#L28-L144)全名。需要提供来宾 `device` 指针、`bar`（0 至 5）、以字节计的 `bar_start` 和 `bar_size` 以及 `maxlen` 参数。范围接口另需 `offset`。i386 的资源地址和长度遵循 `address_bits`，但设备指针、偏移和最大长度按 [32 位 ABI 参数](https://github.com/torvalds/linux/blob/v6.12/include/asm-generic/pci_iomap.h#L10-L19)传递。

有效地址为 `bar_start + offset`。有效长度取偏移后的剩余长度，`maxlen` 非零时还受其限制。起始地址为零或偏移达到或超过总长度时必须填 `fail=true`。成功请求在 `bytes_hex` 里提供完整的来宾页。报告的 `physical` 和 `size` 是本次选中的子范围。释放时用原设备和精确返回指针调用 `pci_iounmap`。PCI 和普通映射共用 16 MiB 配额，活动映射不得占用重叠的物理页。

将 `pci_config-O2.ko` 绑定为 `core`。示例中成功映射并释放三次，另有一次映射失败。最后一次请求尽管最大长度较大，BAR 只剩 4 字节。预期入口返回 `0x2A`。

```python
page = bytearray(4096)
page[35:39] = bytes.fromhex("23010276")
bar = dict(device=7, bar_start="0x112340000", bar_size=39, bytes_hex=page.hex())
requests = [
    dict(bar, op="pci_iomap_range", bar=2, offset=35, maxlen=4),
    dict(bar, op="pci_iomap", bar=2, maxlen=0),
    dict(op="pci_iomap_wc", device=7, bar=3, bar_start=0, bar_size=0,
         maxlen=8, fail=True),
    dict(bar, op="pci_iomap_wc_range", bar=4, offset=35, maxlen=1024),
]
environment = dict(kind="linux-kernel", module_id="core", cpu=dict(backend="unicorn"),
                   symbol="guest_pci_map", arguments=[7, 0], kernel_page_size=4096,
                   io_mappings=dict(address_bits=64, requests=requests))
```

仅支持内存 BAR。保留调用方选择的映射接口名称，不模拟缓存属性、延迟写入或宿主硬件。

### 映射整个 PCI 内存 BAR

[`pci_ioremap_bar` 和 `pci_ioremap_wc_bar`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L211-L242) 也使用 `io_mappings` 表。提供 `device`、`bar`、`bar_start` 和 `bar_size`，省略 `offset` 和 `maxlen`。函数只接收设备和 BAR 编号。资源起始地址允许为零。即使 i386 使用 64 位资源地址，长度也必须能放入一个来宾无符号机器字。

成功请求表示已分配的内存资源，在 `bytes_hex` 中提供完整的来宾页。资源不可用或映射失败时填写 `fail=true`，省略字节。释放时把精确返回指针传给 `iounmap`。写合并接口同样提供只读快照，来宾不会操作宿主设备。

### 读取访客 I/O 映射

将 `X64-firmware-O2.ko` 或 `AArch64-firmware-O2.ko` 绑定为 `demo`。使用
`I386-firmware-O2.ko` 的这个入口时，把 `address_bits` 改为 32。
下面的示例模拟映射失败，驱动检查空指针后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_io_memory",
    "arguments": [1],
    "kernel_page_size": 4096,
    "io_mappings": {
      "address_bits": 64,
      "requests": [
        {"op": "ioremap", "physical": "0x12340023", "size": 4, "fail": true}
      ]
    }
  },
  "run": {"limits": {"instructions": 10000}}
}
```

要验证成功读取的路径，先将上述 JSON 读入 `config`，再提供这四个字节所在的完整页。
返回地址保留页内偏移 `0x23`。示例驱动核对签名、读取数据、释放映射并返回 `0x2A`。

```python
page = bytearray(4096)
page[0x23:0x27] = bytes.fromhex("3700f12a")
env = config["environment"]
env["arguments"] = [0]
request = env["io_mappings"]["requests"][0]
del request["fail"]
request["bytes_hex"] = page.hex()
```

独立模块最多按顺序回放 64 次 `ioremap`、`ioremap_cache`、`ioremap_uc`、
`ioremap_wc`、`ioremap_wt`、`ioremap_np`、`ioremap_prot` 和 arm64 的
`__ioremap_prot`。后两种调用需要精确的 `prot` 参数。i386 必须按模块实际的
`resource_size_t` 宽度声明 32 或 64 位。x86-64 和 arm64 默认 64 位。x86
页大小为 4 KiB。arm64（含 Android GKI）须将 `kernel_page_size` 设为
4096、16384 或 65536。

每次调用核对 `op`、物理地址标识和请求字节数。返回空指针时仅指定 `fail: true`，
成功时提供所有覆盖页的 `bytes_hex`，包括范围前后的页内字节。单次请求上限为
16 MiB，所有页的数据总量也须在 16 MiB 和访客内存预算以内。映射是访客私有的
只读快照，不访问宿主设备，不模拟缓存属性、写入或设备副作用。仍在使用的物理页
不能重叠。`iounmap` 要求传入最初返回的地址。再次映射同一范围时会分配新地址，
读取旧地址会失败。`check_signature` 逐字节核对，首次不匹配即停止，读取的字节
计入辅助函数预算。

可在 `io_mappings.records` 中查看 `pending`、`failed`、`active` 或 `released`。
上述成功读取后，`consumed` 和 `released` 均为 `0x1`，`active` 为 `0x0`。

### 回放固件请求

驱动实际请求的名称可能与 `.modinfo` 声明不同。把 `I386-firmware-O2.ko`、`X64-firmware-O2.ko` 或 `AArch64-firmware-O2.ko` 绑定为 `demo`，再使用以下配置。示例在释放第一份固件后继续读取第二份，返回 `0x2A`。报告中四个请求均已消耗，两份固件已释放，没有活动对象。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_firmware",
    "firmware": [
      {"op":"request_firmware","device":"0x5a00","name":"board/radio.bin","bytes_hex":"008012ff"},
      {"op":"firmware_request_nowarn","device":"0x5a00","name":"board/missing","errno":2},
      {"op":"request_firmware_direct","device":"0x5a00","name":"board/extra.bin","bytes_hex":"2a"},
      {"op":"firmware_request_platform","device":0,"name":"platform.bin","errno":5}
    ]
  }
}
```

`firmware` 用于未指定 `kernel_id` 的模块。下面的[驱动缓冲区](#把固件读入驱动缓冲区)也可以使用同一列表。此处按顺序填写四种[同步请求](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c)中的一种。`device` 是来宾设备指针，空指针填零。名称是至多 4095 字节的非空 UTF-8 文本。操作、名称或设备不匹配时停止，不消耗当前记录。每条记录只选一种结果。

* `bytes_hex` 提供非空的已解码字节。成功时写入只读 [固件对象](https://github.com/torvalds/linux/blob/v6.12/include/linux/firmware.h) 指针并返回零。`size` 为实际字节数，`data` 指向只读来宾内存，加载器私有指针为空。这三个字段各占一个来宾字，i386 共 12 字节，LP64 共 24 字节。
* `errno` 取 1 到 4095 的正整数。模拟器清空输出指针，返回对应的负错误码。

`release_firmware` 不消耗请求记录。它会解除活动描述符和数据的映射。即使未提供 `firmware` 列表，[释放空指针](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L1092-L1099)也无影响。重复释放或传入其他非空指针会停止执行。嵌套调用共享请求进度和对象生命周期。报告包含 `requests`、`consumed`、`active`、`released` 和 `reserved_bytes`。每个成功请求预留一页 4 KiB 的描述符和整页取整的数据空间，计入 `memory_limit`。允许 1 到 256 条记录，数据合计至多 16 MiB，且受输入大小限制。

来宾只会收到显式提供的字节。执行时不搜索宿主或平台固件，不解压、不调用用户态回退程序，也不模拟共享缓存、后台工作线程和硬件传输。

### 从目录准备固件

要让[回调示例](#交付固件回调)读取本机文件，把示例配置存为 `request.json`，将请求的 `"bytes_hex":"00ff2a"` 改为 `"from_file":"raw"`。把这三个字节写入 `firmware/radio.bin`。选择与独立模块匹配的内核。以下测试模块对应 `X64-linked.elf`。

```sh
python3 scripts/prepare_linux_kernel.py --kernel X64-linked.elf \
  --firmware-dir firmware --options request.json X64-fwasync-O2.ko > execution.json
```

准备脚本把文件内容转为 `bytes_hex`。执行时只需输出的配置与模块。每条记录指定一个来源，可以与其他行的内联内容和显式失败结果混用。

| `from_file` | 当请求名为 `radio.bin` 时，指定目录下的相对路径 |
| --- | --- |
| `raw` | `radio.bin` |
| `xz` | `radio.bin.xz` |
| `zstd` | `radio.bin.zst` |

宿主需要支持相对目录描述符打开文件和 `O_NOFOLLOW`。只能用相对路径指向普通文件。脚本拒绝符号链接、空文件、缺失文件、越出目录的路径及压缩流后的多余内容，不尝试其他后缀。Zstd 需要 Python 3.14 或 `backports.zstd`。压缩输入合计最多 32 MiB，包含十六进制数据的执行 JSON 不得超过 2 MiB。

[分段读取](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L862-L873)只接受 `raw`。从 `offset` 起最多读取 `size` 字节，可在文件末尾提前结束。整份读入缓冲区时，解压后的文件必须全部放得下。要模拟缺少固件，改用 `errno` 或异步回调的 `missing`，不要填写 `from_file`。

### 交付固件回调

将 `I386-fwasync-O2.ko`、`X64-fwasync-O2.ko` 或 `AArch64-fwasync-O2.ko` 绑定为 `demo`。模块先提交[固件请求](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L1112-L1124)。等待时，`fw_received` 读取最后一个字节，释放固件并通知 `fw_done`。驱动恢复执行，返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_static_async",
    "spinlock_layout": "qspinlock",
    "firmware": [
      {"op":"request_firmware_nowait","name":"radio.bin","device":"0x5a00",
       "uevent":true,"gfp":"0xdc0","callback":"fw_received",
       "delivery":"on_wait","completion_symbol":"fw_done","bytes_hex":"00ff2a"}
    ]
  }
}
```

把 `request_firmware_nowait` 放在同一个 `firmware` 列表中。来宾传入的模块指针必须指向主模块的 `__this_module`。模拟器核对布尔值 `uevent`、名称、非零设备、32 位 `gfp` 标志及本地回调函数地址。可用 `context` 核对第六个参数。回调始终收到原始上下文指针。

- `errno` 为正数表示提交失败，此时不填 `delivery` 和返回数据，不调用回调。
- 提交成功时，`bytes_hex` 提供只读固件，`"missing":true` 表示回调收到空固件指针。两种情况提交函数都返回零。
- `"delivery":"before_return"` 表示提交函数返回前执行回调。`"delivery":"on_wait"` 则等到驱动通过 `wait_for_completion` 系列函数等待对应对象时交付。此时要求 `spinlock_layout` 为 `qspinlock`，用 `completion` 指定地址，或用 `completion_symbol` 指定模块中的数据符号。回调结束后按原参数继续等待，保留原超时值。

同一时刻只允许一个待交付的回调。回调共用调用者的栈、CPU 和执行预算，按指定顺序回放，不启动工作线程，不支持回调内嵌套提交异步请求。可以在一次会话的不同调用之间保留待交付请求。通过 `firmware` 报告中的 `async_requests`、`pending`、`callbacks`、`missing` 和 `rejected` 核对进度。

### 把固件读入驱动缓冲区

将 `I386-fwbuf-O2.ko`、`X64-fwbuf-O2.ko` 或 `AArch64-fwbuf-O2.ko` 绑定为 `demo`。样例中两次[缓冲区请求](https://github.com/torvalds/linux/blob/v6.12/drivers/base/firmware_loader/main.c#L1044-L1087)写入的范围有重叠。驱动可以从两个描述符看到同一组字节。释放描述符后，缓冲区仍由驱动持有。第三次申请返回 `-ENOENT`。样例返回 `0x2A`，地址 `0x60000000` 处留下 `a500812a80a5a5a5`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend":"unicorn"},
    "symbol": "guest_fwbuf",
    "arguments": ["0x60000000"],
    "heap": {"size":4096,"fill":165},
    "firmware": [
      {"op":"request_firmware_into_buf","device":"0x5a00","name":"eeprom",
       "size":7,"bytes_hex":"0081ff"},
      {"op":"request_partial_firmware_into_buf","device":"0x5a00","name":"rom",
       "size":4,"offset":"0x12345678","bytes_hex":"0a80"},
      {"op":"request_firmware_into_buf","device":"0x5a00","name":"absent",
       "size":8,"errno":2}
    ]
  }
}
```

两种接口共用 `firmware` 请求顺序和总数据上限。`size` 填驱动传入的缓冲区容量，范围从 1 字节到 16 MiB。只有 `request_partial_firmware_into_buf` 要求 `offset`，其宽度等于来宾字长。`bytes_hex` 填从该文件偏移开始的返回内容。模拟器核对偏移后直接复制这些字节。若返回内容短于容量，保留缓冲区其余字节。

成功时整个容量范围必须可写，不能和保存输出指针的槽位重叠。只读描述符、输出指针和内容一次性写入。描述符的 `size` 是实际返回字节数，`data` 指向驱动的缓冲区。每次成功只额外预留 4 KiB 描述符页，`release_firmware` 仅解除该页的映射。记录加载失败时填 `errno`，输出指针清零，缓冲区不变。`firmware.buffer_requests` 是已配置的缓冲区请求数，`copied_bytes` 是已复制的累计字节数。

### 回放驱动寄存器访问

独立模块的 `regmap` 接受 1 到 4096 条按顺序排列的[同步寄存器访问](https://github.com/torvalds/linux/blob/v6.12/drivers/base/regmap/regmap.c)记录。每条指定操作 `op`、符合来宾指针宽度、非零且不在错误指针范围内的句柄 `map` 和 32 位无符号寄存器号 `reg`。它不访问宿主设备。不能同时指定 `kernel_id`。依赖模块已提供的函数仍在来宾中执行。

例如，把 `NeverDLinuxKernelFixtures` 中的 `I386-regmap-O2.ko`、`X64-regmap-O2.ko` 或 `AArch64-regmap-O2.ko` 作为模块 `demo`，执行以下配置。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "heap": {"size": 4096, "fill": 165},
    "symbol": "guest_read",
    "arguments": [8, 1, "0x60000000"],
    "regmap": [{"op": "read", "map": 8, "reg": 1, "value": 42}]
  }
}
```

`run` 后从 `0x60000000` 读取 8 字节，结果为 `2a000000a5a5a5a5`。只有前四个字节发生变化。报告中的 `regmap.transactions` 和 `regmap.consumed` 分别为十六进制的记录总数和已消费数。主调用与嵌套调用共享顺序。参数不匹配、记录用尽或缓冲区不可访问时停止，不消费下一条。

- `read` 成功时以小端序写入 32 位无符号 `value`。失败时用 `errno` 取代 `value`，输出保持不变。`write` 总是核对 `value`。
- `update_bits_base` 核对 `mask`、`value`、`force`（默认关闭）。成功时必须声明 `changed`，强制写成功时为真。失败时省略该字段。若传入变化标志指针，写入一个布尔字节，失败时为零。暂不支持异步更新。
- 上述操作默认返回零。`errno` 可取 1 到 4095，来宾收到对应的负数。
- `bulk_read` 和 `bulk_write` 的 `bytes_hex` 使用来宾字节序，`width` 可取 1、2、4，计数按完整寄存器计算。`raw_read` 和 `raw_write` 使用传输字节序，计数按字节计算。这四种操作需要 1 到 65536 字节的完整成功观测，同时遵守执行 JSON 和服务传输上限。后续读取需另行声明。

### 回放 PCI 配置读写

在 i386、x86-64 或 arm64 的独立模块上按调用顺序提供 1 至 4096 条 `pci_config` 记录。省略 `kernel_id`。下面用 `pci_config-O2.ko` 的 `guest_pci_read` 读取双字，预期返回 0，并将 `78 56 34 12` 写入来宾缓冲区。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_read",
    "arguments": [7, "0x60000100"],
    "heap": {"size": 4096, "fill": 165},
    "pci_config": [
      {"op": "pci_read_config_dword", "device": 7, "offset": 4, "status": 0, "value": "0x12345678"}
    ]
  }
}
```

- `op` 使用[设备接口](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/access.c#L526-L578)的完整名称，如 `pci_read_config_byte` 或 `pci_write_config_word`。读写均支持 `byte`、`word` 和 `dword`。`device` 匹配第一个参数。[总线接口](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/access.c#L22-L74)如 `pci_bus_read_config_dword` 使用 `bus` 和 `devfn`（0 至 255）。设备和总线地址须为非零来宾指针，避开错误指针区间。
- `offset` 是 0 至 4095 的字节偏移。`status` 填 [PCI BIOS 状态码](https://github.com/torvalds/linux/blob/v6.12/include/linux/pci.h#L717-L723)，支持 `0`、`0x81`、`0x83`、`0x86`、`0x87`、`0x88` 和 `0x89`。写入时 `value` 是预期参数，读取成功时是输出，均须符合访问宽度的无符号范围。
- 未对齐时指定 `0x87`。未对齐的读取省略 `value`，保留原目标内容。其他失败的读取默认写入全 1。可显式指定 `value` 复现[旧版总线行为](https://github.com/torvalds/linux/blob/v5.15/drivers/pci/access.c#L32-L45)。

报告 `pci_config` 包含 `transactions`、`consumed`、`reads`、`writes` 和 `errors`。调用不匹配或目标不可写时，在消费该行前停止。每次读取以对应的记录为准，写入不会修改后续记录。整个过程不访问宿主 PCI 设备。

### 协商驱动 DMA 掩码

独立的 i386、x86-64 或 arm64 模块可使用 `dma_masks`。将 `I386-pci_config-O2.ko`、`X64-pci_config-O2.ko` 或 `AArch64-pci_config-O2.ko` 绑定为 `demo`。示例会检查两个掩码，包括两次被拒绝的请求和一个空的流式掩码指针，成功返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dma_masks",
    "heap": {"size": 4096, "fill": 0},
    "arguments": ["0x60000100", 64, 0],
    "dma_masks": {
      "layout": {"dma_mask": 8, "coherent_dma_mask": 16, "address_bits": 64},
      "transactions": [
        {"op":"dma_set_mask","device":"0x60000100","mask":"0xffffffffffffffff","supported":true},
        {"op":"dma_set_coherent_mask","device":"0x60000100","mask":"0x1ffffffff","supported":true},
        {"op":"dma_set_mask","device":"0x60000100","mask":"0x7fffffff","supported":false},
        {"op":"dma_set_coherent_mask","device":"0x60000100","mask":"0x7fffffff","supported":false},
        {"op":"dma_set_mask","device":"0x60000100","mask":65535,"supported":true},
        {"op":"dma_set_mask","device":"0x60000100","mask":"0x10000ffff","supported":true}
      ]
    }
  }
}
```

`transactions` 按调用顺序提供 1 至 4,096 项。每项 `op` 核对 `device` 指针和原始 64 位 `mask`。`supported` 表示设备能否接受转换为 `dma_addr_t` 后的值。按 [Linux 辅助函数](https://github.com/torvalds/linux/blob/v6.12/kernel/dma/mapping.c#L800-L832) 的行为，`dma_set_mask` 通过 `dma_mask` 指针写入，`dma_set_coherent_mask` 直接更新 `coherent_dma_mask`。即使 DMA 地址宽度为 32 位，两个目标仍各占八字节，也可以指向同一位置。设备拒绝请求或流式掩码指针为空时，调用返回 `-EIO` 并保留原值。调用不匹配时停止，不消耗该条记录。

真实驱动需要给出两字段在 `struct device` 中的字节偏移及 `address_bits`。地址宽度为 64 位，i386 还允许 32 位。使用 `--driver-layouts` 时可省略 `layout`，从匹配的 BTF 读取字段，并通过 `scatterlist.dma_address` 确定地址宽度。

对于[跟踪同步状态的内核](https://github.com/torvalds/linux/blob/v6.12/kernel/dma/mapping.c#L409-L428)，直接 DMA 模式可提供 `dma_skip_sync_bit` 和可选的 `dma_coherent_bit`，均为相对于 `struct device` 起点的位偏移。流式掩码设置成功后，前者取一致性标志的值。架构[默认保持一致性](https://github.com/torvalds/linux/blob/v6.12/include/linux/dma-map-ops.h#L213-L228)时置位。如果设备包含操作表指针，另给出 `dma_ops` 的字节偏移，指针非空时停止本次更新。这些字段也能从 BTF 推导。省略同步标志时只更新掩码。

报告给出 `transactions`、`consumed` 和 `errors`。该模型只处理掩码协商，不执行 DMA 传输、IOMMU 映射、缓存同步或宿主硬件操作。

### 在网络设备注册前切换链路状态

独立驱动可以列出注册前使用的 `net_device` 客户机地址。[Linux 辅助函数](https://github.com/torvalds/linux/blob/v6.12/net/sched/sch_generic.c#L550-L596) `netif_carrier_on` 和 `netif_carrier_off` 分别清除或设置 [`__LINK_STATE_NOCARRIER`](https://github.com/torvalds/linux/blob/v6.12/include/linux/netdevice.h#L298-L305)，与驱动内联的 `netif_carrier_ok` 读取同一个客户机字。此时 `netif_carrier_event` 不改变设备。将上面的一个 PCI 测试模块绑定为 `demo`，该示例返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_carrier",
    "heap": {"size": 4096, "fill": 165},
    "arguments": ["0x60000100", 0],
    "netif_carrier": {
      "devices": ["0x60000100"],
      "layout": {"state": 16, "reg_state": 32}
    }
  }
}
```

示例偏移仅适用于测试模块。运行真实驱动时可以省略 `layout`，结合匹配的 BTF 使用 `--driver-layouts`，也可以给出本机字长字段 `state` 和注册字节 `reg_state` 的字节偏移。注册字节也可以占枚举字段开头的八位。遇到未列出的设备或非 `NETREG_UNINITIALIZED` 状态时，执行在写入前停止。报告用 `up` 和 `down` 记录实际变化，用 `unchanged` 记录重复请求，用 `events` 记录事件调用。该模型不调度链路监视任务，不更新已注册设备的计数器，也不启动看门狗。

### 持有已初始化设备的引用

独立模块可以列出已经初始化的客户机设备地址。[`get_device` 和 `put_device`](https://github.com/torvalds/linux/blob/v6.12/drivers/base/core.c#L3543-L3557) 读写驱动内联代码使用的同一个 32 位引用计数。将上面的一个 PCI 测试模块绑定为 `demo`，该示例返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_device_refs",
    "heap": {"size": 4096, "fill": 165},
    "arguments": ["0x60000100", 0],
    "device_refs": {"devices": ["0x60000100"], "refcount": 16}
  }
}
```

`devices` 接受 1 至 4,096 个互不相同且按指针宽度对齐的非零地址。`refcount` 是 `kobj.kref.refcount.refs.counter` 相对 `struct device` 的字节偏移。可指定 4 的倍数，也可由 `--driver-layouts` 从 BTF 推导。设备必须已有正数且未饱和的引用计数。空指针调用不改变状态。获取成功时返回设备并递增计数。归还时递减计数，若将触发[最后一次释放](https://github.com/torvalds/linux/blob/v6.12/include/linux/kref.h#L59-L68)则提前停止。计数溢出或设备未列出时也在写入前停止。报告提供 `gets`、`puts` 和 `null_calls`。此模型只含一个客户机执行线程，不运行设备销毁回调。

### 分配和释放一致性 DMA 缓冲区

i386、x86-64 和 arm64 独立模块可以同时使用 `dma_buffers` 和 `heap`。将上面的任一 PCI 测试模块绑定为 `demo`。示例检查缓冲区清零、申请失败、释放后复用和总线地址宽度，成功时返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_dma_buffers",
    "heap": {"size": 131072, "fill": 165},
    "kernel_page_size": 4096,
    "arguments": ["0x20010000", 64, 0],
    "dma_buffers": {
      "address_bits": 64,
      "allocations": [
        {"device":"0x20010000","size":71,"gfp":"0xcc0","handle":"0x123400000000"},
        {"device":"0x20010000","size":39,"gfp":"0xcc0","handle":null},
        {"device":"0x20010000","size":4097,"gfp":"0xcc0","handle":"0x123400000000"}
      ]
    }
  }
}
```

为 [`dma_alloc_attrs` 和 `dma_free_attrs`](https://github.com/torvalds/linux/blob/v6.12/kernel/dma/mapping.c#L545-L601) 提供 1 至 4,096 条顺序排列的 `allocations`。每次分配核对客户机 `device`、请求字节数 `size` 和 32 位 `gfp` 标志。两种调用的属性参数都必须为零。句柄为 `null` 时返回空指针，并保留输出槽原值。数值为零的 `handle` 是有效总线地址。

将 `address_bits` 设为 64。i386 内核若使用窄 `dma_addr_t`，则设为 32。同时提供 `dma_masks` 时两者的宽度必须一致。`--driver-layouts` 可从内核 BTF 推断宽度。总线地址按覆盖请求的最小二次幂对齐，最小为一个客户机页。arm64 需要提供 `kernel_page_size`。同一设备上尚未释放的区间不能重叠。成功记录需要足够的客户机堆和服务字节预算来清零分配块并写入句柄。

[释放](https://github.com/torvalds/linux/blob/v6.12/Documentation/core-api/dma-api.rst#L27-L66)时必须匹配原设备、字节数、客户机指针和总线地址。报告列出已消费请求数 `consumed`、预期失败数 `failed`、已释放缓冲区数 `freed` 和仍在使用的分配数 `live`。模型不向设备传输数据，不配置 IOMMU，不映射物理内存，也不模拟缓存行为。

### 预留 PCI BAR

独立的 i386、x86-64、arm64 模块可用 `pci_regions` 声明 1 至 64 个互不相同的非零来宾设备指针。每项描述该设备的六个标准 BAR。`memory` 和 `io` 是互不重叠的位掩码，至少提供一个，显式填零表示没有这类资源。`busy` 可标出其中在本次执行期间一直由其他使用者占用的资源。

将 `pci_config-O2.ko` 绑定为 `core`，以下示例返回 `0x2A`。设备 7 首次申请全部 BAR 时遇到被占用的 BAR 5。由于这次申请完整回滚，紧接着单独申请 BAR 0 可以成功。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_regions",
    "arguments": [7, 8, 0],
    "pci_regions": [
      {"device": 7, "memory": 37, "io": 2, "busy": 32},
      {"device": 8, "memory": 5}
    ]
  }
}
```

- [`pci_select_bars`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L5935-L5949) 可以按 [`IORESOURCE_MEM` 和 `IORESOURCE_IO`](https://github.com/torvalds/linux/blob/v6.12/include/linux/ioport.h#L35-L36) 分别或同时选择。清单不包括 ROM 和桥接窗口。
- [`pci_request_region`](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L3720-L3770) 选择编号 0 至 5 的单个 BAR。`pci_request_regions` 选择全部六个。`pci_request_selected_regions` 取调用者掩码的低六位。两个批量接口都支持 `_exclusive` 版本，仅内存 BAR 会标为独占。遇到冲突返回 `-EBUSY`，本次不获得任何资源。
- [释放](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L3772-L3858)时调用 `pci_release_region`、`pci_release_regions` 或 `pci_release_selected_regions`。空 BAR 会被跳过。释放未持有的资源时，调用在修改状态前停止。

`pci_regions.devices` 中的 `owned` 和 `exclusive` 表示已持有和独占的掩码。`pci_regions` 还报告 `requests`、`releases` 和 `conflicts`。每台设备分别计数持有状态，资源名按不透明参数处理。预留不会占用宿主资源、映射内存或授予端口访问权限。

### 跟踪 PCI 设备启用计数与总线主控位

在 i386、x86-64 或 arm64 的独立模块中配置 `pci_device`。每条记录匹配一次调用及一个按 4 字节对齐的来宾 `struct pci_dev *`。将 `pci_config-O2.ko` 绑定为 `core`，以下示例会初始化一个小型测试对象，最终返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_enable",
    "heap": {"size": 4096, "fill": 0},
    "arguments": ["0x60000100", 0],
    "pci_device": {
      "layout": {"enable_cnt": 4, "is_busmaster_bit": 77},
      "transactions": [
        {"op": "pci_enable_device_mem", "device": "0x60000100", "count": 0, "errno": 16},
        {"op": "pci_enable_device", "device": "0x60000100", "count": 0},
        {"op": "pci_set_master", "device": "0x60000100", "count": 1},
        {"op": "pci_enable_device_mem", "device": "0x60000100", "count": 1},
        {"op": "pci_disable_device", "device": "0x60000100", "count": 2},
        {"op": "pci_clear_master", "device": "0x60000100", "count": 1},
        {"op": "pci_set_master", "device": "0x60000100", "count": 1},
        {"op": "pci_disable_device", "device": "0x60000100", "count": 1}
      ]
    }
  }
}
```

真实模块需要指定 `enable_cnt` 的**字节**偏移和 `is_busmaster` 相对于 `pci_dev` 起点的**位**偏移。计数是按 4 字节对齐的 32 位原子整数。两个字段不得重叠，且应位于前 64 KiB 内。用 `--driver-layouts` 时可以省略 `layout`，由脚本从 BTF 推导。脚本会核对各函数的直接导入并拒绝冲突的偏移。

- 入口执行前初始化设备内存。可选的 `count` 核对本次调用前的引用计数。内联代码和导入函数读取同一份数据。
- [启用设备](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L2002-L2062)的 `pci_enable_device` 和 `pci_enable_device_mem` 递增计数。只在首次启用时可给出 1 至 4095 的 `errno`，函数返回其负值，两个字段都保持原值。
- [关闭设备](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L2128-L2139)递减计数，最后一次关闭才清除主控位。[设置或清除主控位](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L4017-L4089)保留计数和相邻标志。

`pci_device` 报告包含 `transactions`、`consumed` 和 `errors`。预设的启用失败仍会消费记录。调用不匹配、计数溢出或未启用就关闭时，执行会在修改设备前停止。仅模拟驱动可见的这两个字段，不执行桥接、电源、DMA 或宿主配置操作。

### 查找 PCI 能力

将 [PCI 能力查找](https://github.com/torvalds/linux/blob/v6.12/drivers/pci/pci.c#L431-L576)与配置读写按调用顺序放在同一份 `pci_config` 中。将 `pci_config-O2.ko` 绑定为 `core`，下面的入口完成七次查找和一次字节读取后返回 `0x2A`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "core",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_pci_lookup",
    "arguments": [7, 8],
    "pci_config": [
      {"op":"pci_find_capability","device":7,"cap":9,"value":64},
      {"op":"pci_read_config_byte","device":7,"offset":67,"value":8,"status":0},
      {"op":"pci_find_next_capability","device":7,"start":64,"cap":9,"value":252},
      {"op":"pci_find_next_capability","device":7,"start":252,"cap":9,"value":0},
      {"op":"pci_bus_find_capability","bus":8,"devfn":0,"cap":255,"value":128},
      {"op":"pci_find_ext_capability","device":7,"cap":65535,"value":256},
      {"op":"pci_find_next_ext_capability","device":7,"start":256,"cap":65535,"value":4092},
      {"op":"pci_find_next_ext_capability","device":7,"start":0,"cap":1,"value":0}
    ]
  }
}
```

- `pci_find_capability` 和 `pci_find_next_capability` 使用 `device` 和 8 位能力编号 `cap`。`pci_bus_find_capability` 用 `bus` 和 `devfn` 指定目标。
- `value` 是观察到的能力位置，零表示未找到。常规位置为 64 至 252 之间的 4 字节对齐偏移。`pci_find_ext_capability` 和 `pci_find_next_ext_capability` 使用 16 位编号，偏移从 256 到 4092，同样按 4 字节对齐。
- 仅两个带 `next` 的函数要求用 `start` 指定上一个位置。`pci_find_next_ext_capability` 也允许用零开始查找。非零返回位置必须与 `start` 不同。省略 `status` 和 `offset`。

每次匹配调用都会使 `consumed` 和 `lookups` 各加一，未找到能力时也计数。环境直接回放查找结果，不会遍历来宾配置空间。

### 回放 USB 控制传输

把 `I386-usb_control-O2.ko`、`X64-usb_control-O2.ko` 或 `AArch64-usb_control-O2.ko` 作为模块 `demo`。示例请求四个字节，收到两个。驱动确认后两个字节和缓冲区两侧的字节都未被改动，随后返回 42。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_usb_control",
    "arguments": [1],
    "usb_control": [
      {"op": "msg", "device": "0x45000000", "pipe": "0x80018280",
       "request": 133, "request_type": 193, "value": "0xabcd",
       "index": "0xfedc", "length": 4, "timeout_ms": 3001, "bytes_hex": "802a"}
    ]
  }
}
```

独立模块可以提供 1 到 4096 条有序记录，不能同时指定 `kernel_id`。每条记录都核对来宾设备指针、8 位请求码和请求类型、16 位值、索引和请求长度，以及非负的毫秒超时。`request_type` 的第 7 位为 1 表示来宾接收数据。`bytes_hex` 按传输顺序填写。

| `op` | 额外输入 | 返回行为 |
|---|---|---|
| `msg` | [Linux 控制管道](https://github.com/torvalds/linux/blob/v6.12/include/linux/usb.h#L1840-L1880) `pipe` | [`usb_control_msg`](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/message.c#L128-L153) 返回实际字节数。短读只修改收到的前缀。 |
| `send` | 0 到 15 的 `endpoint` 和 32 位 `memflags` | [`usb_control_msg_send`](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/message.c#L188-L210) 核对发送内容，成功时返回零。 |
| `recv` | 0 到 15 的 `endpoint` 和 32 位 `memflags` | [`usb_control_msg_recv`](https://github.com/torvalds/linux/blob/v6.12/drivers/usb/core/message.c#L251-L282) 仅复制完整回复，成功时返回零。短读返回 `-EREMOTEIO` 并保留原缓冲区。 |

要比较两种短读路径，把参数改为 10，`op` 改为 `recv`，用 `"endpoint":3,"memflags":"0x1800"` 替换 `pipe` 字段，保留同样的两个字节。启用观察记录时，向 `recv` 传空指针或零长度会在消费记录前返回 `-EINVAL`。

写入时须提供完整请求内容，设备报错时也会核对。无数据写作 `""`。成功的 `msg` 写入可用 `transferred` 指定较短的实际传输长度。读取结果不得超过请求长度。失败时用正数 `errno`（1 到 4095），读取失败时省略 `bytes_hex`。匹配的设备错误仍会推进 `usb_control.consumed`。参数不符或传输所需缓冲区不可访问时，保留当前记录。只回放来宾接口，不接触宿主 USB，也不模拟控制器、异步完成或设备特有延迟。

### 回放 I²C 消息传输

将 `I386-i2c-O2.ko`、`X64-i2c-O2.ko` 或 `AArch64-i2c-O2.ko` 作为模块 `demo`。本例请求读取两条消息，适配器只完成第一条。执行 `run` 后，`return_value` 和 `i2c.consumed` 都为 `0x1`。`i2c_result` 开头两个字节为 `4a 51`，第二条消息对应的缓冲区保持原样。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_i2c_pair",
    "arguments": ["0x80001000", 0],
    "i2c": [
      {"op": "transfer", "adapter": "0x80001000", "completed": 1,
       "messages": [
         {"address": 32, "flags": 1, "length": 2, "bytes_hex": "4a51"},
         {"address": 33, "flags": 1, "length": 2}
       ]}
    ]
  }
}
```

模块环境中不设置 `kernel_id`，用 `i2c` 按顺序记录 1 到 4096 次调用。[`i2c_transfer` 和 `__i2c_transfer`](https://github.com/torvalds/linux/blob/v6.12/drivers/i2c/i2c-core-base.c#L2059-L2196) 分别对应 `op` 为 `transfer` 和 `transfer_unlocked` 的记录。提供 `adapter` 和 1 到 64 条[消息](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/i2c.h#L41-L83)。对于 `i2c_transfer_buffer_flags`，使用 `op` 为 `buffer_flags` 的记录，直接提供 `client`、`flags`、`length` 及适用的 `bytes_hex`。这里匹配调用参数里的标志位，客户端随后添加的地址标志无需填入。单条消息成功时返回请求的字节数。`client` 和 `adapter` 均为来宾指针标识，必须符合其位宽且不能是空指针或错误指针。

- `address` 用未左移的 7 位地址。10 位地址需设置标志 `0x10`。`flags` 的最低位为 1 表示读，核对全部标志位。`length` 是初始字节数，范围为 0 到 65535。所有写入和已完成的读取均提供完整的 `bytes_hex`，零字节写作 `""`。设置 `0x400` 的读取初始长度为 1，带校验字节时为 2。返回内容依次为计数（1 到 32）、相应数量的数据和可选校验字节，消息的长度字段会随之更新。
- `completed` 表示从第一条开始连续完成的消息数，默认全部完成。设备报错时改用正数 `errno`（1 到 4095）。未完成的读取省略返回数据。匹配的设备错误也会推进记录。
- 环境先核对整个调用，再一并写入读取结果。先写后读可复用同一缓冲区。如果多个读取目标相互重叠、目标覆盖消息描述符、写入依赖先前的读取、所需内存不可访问或参数不符，执行会停止，当前记录保持未消费。不会访问宿主总线或调用设备回调。

### 回放 SMBus 传输

把 `NeverDLinuxKernelFixtures` 生成的 `I386-smbus-O2.ko`、`X64-smbus-O2.ko` 或 `AArch64-smbus-O2.ko` 作为模块 `demo`。驱动从命令寄存器 2 读到 `0x2a00` 后交换两个字节。执行 `run`，报告中的 `return_value` 应为 `0x2A`，`smbus.consumed` 应为 `0x1`。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_sensor",
    "arguments": ["0x80001000", 2],
    "smbus": [
      {"op": "read_word_data", "client": "0x80001000", "command": 2, "value": "0x2a00"}
    ]
  }
}
```

`smbus` 按顺序记录 1 到 4096 次 [Linux SMBus 接口调用](https://github.com/torvalds/linux/blob/v6.12/drivers/i2c/i2c-core-smbus.c)。`client` 是来宾中的设备指针标识，不能为零或错误指针。i386 上的最大允许值为 `0xfffff000`。`op` 是函数名去掉 `i2c_smbus_` 后的部分。

- `read_byte` 和 `write_byte` 使用 8 位无符号 `value`，不带 `command`。
- `byte_data` 和 `word_data` 的读写都需要 8 位 `command`。`value` 按 CPU 字节序提供，宽度分别为 8 位和 16 位。
- `block_data` 和 `i2c_block_data` 使用 `command` 和按传输顺序排列的 `bytes_hex`。块长按内核接口限制在 [32 字节](https://github.com/torvalds/linux/blob/v6.12/include/uapi/linux/i2c.h)以内。`read_i2c_block_data` 还需给出限制后的请求长度 `length`。短读只覆盖实际返回的字节。

用正数 `errno`（1 到 4095）模拟设备报错。读失败时省略结果数据，保留请求长度。写失败时仍要核对输出数据。匹配成功或返回预期错误都消耗一条记录。参数不匹配或来宾缓冲区不可访问时停止，当前记录仍保留。`smbus.transactions` 和 `smbus.consumed` 分别报告总数和已消耗数。`smbus` 与 `regmap` 独立计数。绑定 `kernel_id` 时由来宾内核提供实现，不能同时配置 `smbus`。回放不访问实体设备。

### 内核时间和计数器

独立模块可以用 `jiffies` 提供 64 位无符号计数器。`jiffies_64` 和 `get_jiffies_64()` 读取完整值，`jiffies` 在 i386 上读取低 32 位，在 x86-64 和 arm64 上读取全部 64 位。只读页地址见 `jiffies_address`，与 `kernel_id` 互斥。将 `I386-time-O2.ko`、`X64-time-O2.ko` 或 `AArch64-time-O2.ko` 登记为 `demo`，用下例检查计数器和五个时钟，预期返回零。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "module_id": "demo",
    "cpu": {"backend": "unicorn"},
    "symbol": "guest_clocks",
    "jiffies": "0xFFFFFFFFFFFFFFFE",
    "tick_hz": 300,
    "monotonic_ns": 0,
    "realtime_ns": 2000000037,
    "boottime_ns": 42,
    "tai_ns": 301,
    "raw_ns": 3222222222
  }
}
```

五个时钟均取非负的有符号 64 位纳秒数。`ktime_get` 读单调时钟。`ktime_get_with_offset` 的 0、1、2 分别读实时时钟、开机时钟和 TAI。相应的快速纳秒接口和 `timespec64` 接口共享同一组观测，只有匹配等待记录后才推进时间，`ns_to_timespec64` 会规范化负时间戳。

单调、实时、开机和 TAI 时钟的 `_seconds` 形式舍去小数部分。`__ktime_get_real_seconds` 与 `ktime_get_real_seconds` 取同一份观测。i386 的 64 位标量结果通过 EDX:EAX 返回。[timespec64](https://github.com/torvalds/linux/blob/v6.12/include/linux/time64.h) 在 i386 上占 12 字节，在 x86-64 和 arm64 上占 16 字节。i386 的 `ns_to_timespec64` 用 EAX 传结果地址、ECX:EDX 传带符号纳秒值。本例在 i386 上写入六个结构，在两种 64 位架构上写入三个，其余三个通过寄存器返回。

单独运行模块时，日历导入无需提供时钟样本或 `tick_hz`。`mktime64` 接受六个无符号字段，年用完整年份，月从 1 开始。`time64_to_tm` 接受有符号的 64 位 Unix 秒数、有符号的秒偏移和输出指针。[`struct tm`](https://github.com/torvalds/linux/blob/v6.12/include/linux/time.h) 在 i386 上占 32 字节，在 LP64 上占 40 字节。年用来宾 `long` 表示相对 1900 年的年数，月份和年内天数从 0 开始。LP64 的年份字段前有 4 字节填充，写入时会保留。

[RTC 接口](https://github.com/torvalds/linux/blob/v6.12/drivers/rtc/lib.c)的 `rtc_time` 有九个 32 位字段。`rtc_time64_to_tm` 写入从 1 开始的年内天数，并把夏令时字段清零。`rtc_year_days` 返回从 0 开始的年内天数。它和 `rtc_month_days` 都使用从 0 开始的月份和完整年份。`rtc_valid_tm` 对 1970 年以前或字段无效的日期返回 `-EINVAL`。`rtc_tm_to_time64` 直接换算，不调用校验函数。两者都不读取星期、年内天数和夏令时。

单独运行模块时，`rtc_time64_to_tm` 采用 [Linux 6.12 稳定分支](https://github.com/gregkh/linux/blob/linux-6.12.y/drivers/rtc/lib.c)中对负余数与星期进行归一化的实现。旧构建对 1970 年以前的时间可能返回不同字段。极大时间戳的计算也随内核版本而异。要复现某份构建的具体结果，可以直接调用该内核镜像里的函数。

i386 按来宾字宽处理节拍和饱和边界，非整数比例采用内核生成的 32 位乘数。300 Hz 时，i386 用的比值略大于 10/3，三个节拍向上取整得到 11 毫秒，x86-64 和 arm64 得到 10 毫秒。时间换算使用 `tick_hz`，即 12 至 12287 之间的 `CONFIG_HZ`。`__msecs_to_jiffies` 和 `__usecs_to_jiffies` 取低 32 位，`nsecs_to_jiffies` 和 `nsecs_to_jiffies64` 取完整 64 位。`jiffies_to_msecs` 向上取整，`jiffies_to_usecs` 向下取整。`jiffies_to_clock_t` 和 `clock_t_to_jiffies` 使用 USER_HZ 100。缺少对应观测时调用停止。

### 回放驱动等待

独立模块可在两次寄存器访问之间回放 `delays` 记录。每条记录分别给出调用参数和实测经过的纳秒数，宿主线程不会休眠。该字段与 `kernel_id` 互斥。

i386 的[范围上下界](https://github.com/torvalds/linux/blob/v6.12/include/linux/delay.h)和忙等待参数必须能用 32 位无符号整数表示。`ticks` 和 `elapsed_ns` 保留 64 位，`jiffies` 读取 `jiffies_64` 的低 32 位。毫秒换算的最大超时按来宾字长计算。在 x86-64 和 arm64 上，下面的示例还可以指定 `"gki":"android16-6.12"`。

将 `I386-delay-O2.ko`、`X64-delay-O2.ko` 或 `AArch64-delay-O2.ko` 绑定为 `demo`。示例调用七次后返回 `0x2A`。计数器从 `0xFFFFFFFFFFFFFFFE` 回绕到 2，单调时钟变为 16,124,018 纳秒。

```json
{
  "environment": {
    "kind": "linux-kernel",
    "cpu": {"backend": "unicorn"},
    "module_id": "demo",
    "symbol": "guest_delays",
    "jiffies": "0xFFFFFFFFFFFFFFFE",
    "tick_hz": 250,
    "monotonic_ns": 11, "realtime_ns": 22, "boottime_ns": 33,
    "tai_ns": 44, "raw_ns": 55,
    "delays": [
      {"op":"msleep","msecs":10,"elapsed_ns":12000000,"ticks":3},
      {"op":"usleep_range","min_us":2000,"max_us":3000,"elapsed_ns":4000000,"ticks":1},
      {"op":"usleep_range_state","min_us":50,"max_us":60,"state":2,"elapsed_ns":50000,"ticks":0},
      {"op":"usleep_range_state","min_us":70,"max_us":90,"state":1026,"elapsed_ns":70000,"ticks":0},
      {"op":"__udelay","usecs":3,"elapsed_ns":3000,"ticks":0},
      {"op":"__ndelay","nsecs":7,"elapsed_ns":7,"ticks":0},
      {"op":"__const_udelay","xloops":4295,"elapsed_ns":1000,"ticks":0}
    ]
  }
}
```

数组接受 1 到 4096 条记录。`op` 必须与实际导入的函数名相同。`msleep` 使用 0 到 2,147,483,647 之间的 `msecs`。范围等待要求 `min_us` 不超过 `max_us`。范围等待中只有 `usleep_range_state` 需要 `state`，可选 2（不可中断）或 1026（空闲）。`elapsed_ns` 必须覆盖 `msleep` 请求的毫秒数或范围等待的最短微秒数。重新调度可能使实测时间超过范围上界。忙等待需要记录实际参数 `usecs`、`nsecs` 或 `xloops`，无法从循环计数推算耗时。

匹配成功后，每个已声明的时钟都增加 `elapsed_ns`，假定期间时钟同速、没有挂起和校时。任意一步会使时钟溢出的序列都会在执行前被拒绝。提供 `jiffies` 时，每步都须声明 `ticks`，否则省略。这个增量会更新来宾可读的 64 位无符号计数器。正数 `msleep` 至少需要一个节拍。提供 `tick_hz` 时会按毫秒换算下限，[所选 GKI](android-gki-kernels.md#模块参数) 可能额外要求一个节拍。

`msleep_interruptible` 可以提前返回。环境中提供 `tick_hz` 和 `jiffies`，记录中除了实际经过的时间和节拍，还要填写剩余的 `remaining_ticks`。返回值按来宾的 `jiffies_to_msecs(remaining_ticks)` 换算。由于舍入，它可能大于最初请求的毫秒数。调用时已有信号可能完全跳过等待。正常到期时填零个剩余节拍。

在 `delay-O2.ko` 中，下面的调用返回 12 毫秒。在 250 Hz 下，10 毫秒向上取整为三个节拍，额外增加一个节拍后超时值为四，实际已过一个节拍。

```json
{
  "environment": {
    "symbol": "guest_interruptible",
    "tick_hz": 250, "jiffies": 7, "msleep_extra_tick": true,
    "delays": [
      {"op":"msleep_interruptible","msecs":10,"elapsed_ns":4000000,"ticks":1,"remaining_ticks":3}
    ]
  }
}
```

对 [Linux 6.1](https://github.com/torvalds/linux/blob/v6.1/kernel/time/timer.c#L1957-L1977) 等额外增加一个节拍的普通内核，设置 `msleep_extra_tick` 为 true。默认值为 false，与 [Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timer.c#L2602-L2622) 一致。指定 `gki` 后需省略 `msleep_extra_tick`。两个毫秒等待函数共用同一规则。剩余节拍不能大于初始超时值，`ticks` 要覆盖已消耗的节拍。

[定时等待包装函数](https://github.com/torvalds/linux/blob/v5.10/kernel/time/timer.c#L1690-L1800) `schedule_timeout_interruptible`、`schedule_timeout_uninterruptible`、`schedule_timeout_killable` 和 `schedule_timeout_idle` 接受以节拍计的来宾有符号 `long`。环境中须提供 `jiffies`，记录中分别填写请求的 `timeout` 和两个计数器的实际增量。例如，下面这条记录向驱动返回剩余的两个节拍。

```json
{"op":"schedule_timeout_interruptible","timeout":5,"elapsed_ns":12000000,"ticks":3}
```

剩余时间为 `max(timeout - ticks, 0)`，跨越 `jiffies` 回绕时也按增量计算。有限等待的两个节拍数都须在来宾有符号 `long` 的非负范围内。超时值为 `LONG_MAX`（i386 有 31 个数值位，x86-64 和 arm64 有 63 个）表示无限等待，允许任意 64 位无符号节拍增量，返回值始终为 `LONG_MAX`。这些调用回放观测到的唤醒结果，不发送信号或切换任务。

直接调用 `schedule_timeout` 时，驱动会自行设置任务状态。[定时等待队列](#回放定时等待队列) 使用 `wait_event`。独立模块在队列之外使用 `schedule_task` 绑定一个调用者。此例将任务放在来宾堆开头，驱动调用前已写入 `TASK_INTERRUPTIBLE`。

```json
{
  "environment": {
    "heap": {"size": 4096, "fill": 0},
    "schedule_task": {"task": "0x60000000", "state_offset": 24, "state_size": 4},
    "jiffies": 42,
    "delays": [
      {"op":"schedule_timeout","state":1,"timeout":5,"elapsed_ns":12000000,"ticks":3}
    ]
  }
}
```

`task` 须指向驱动实际读取的当前任务。arm64 配置 `current_task` 块后，用 `"task":"current_task"` 核对 `SP_EL0`，已设置的 `mutex_owner` 也要指向同一个任务。示例偏移仅适用于对应构建。`scripts/prepare_linux_kernel.py --task-state` 从 `task_struct` 的 BTF 推导并校验偏移和宽度，加 `--module-btf` 可以使用模块类型。手动配置时提供 `state_offset` 和字节宽度 `state_size`。新版 `__state` 默认为 4 字节，旧版 `long state` 需要与来宾字长一致。

`state` 支持 0（运行）、1、2、3、258（可终止）、1026（空闲）、8193 或 8450（可冻结）。状态不匹配或字段只读会在推进时钟之前停止。成功时状态随节拍更新一起恢复为 `TASK_RUNNING`（零）。`schedule_task` 不能与 `wait_event` 或 `kernel_thread` 同时使用。

嵌套调用共享同一游标。可以逐次查询 `delays.consumed`、各个时钟和 `jiffies`。遇到参数不符或记录用尽会停止，不推进时间或游标。调度器和异步设备完成仍未模拟。

### 模块参数转换

独立模块可调用 `kstrtoull`、`kstrtoint` 等有符号或无符号整数转换函数。支持自动识别进制和显式指定 2 至 16 进制。成功时只写入 1、2、4 或 8 字节，语法错误和越界分别返回 `-EINVAL`、`-ERANGE`，输出保持原样。

`kstrtobool` 按前缀识别 `y/n`、`1/0` 和 `on/of`，忽略大小写。涉及版本差异时，在模块的 `environment` 中明确填写分支，例如 `"gki":"android16-6.12"`。本项目覆盖的 GKI 中，6.1 起支持 `t/f`，6.18 还支持 `e/d`。此选择只决定未绑定调用的模拟规则，已绑定的函数始终执行所提供的来宾代码。

本地修改过的内核可能与固定发布版不同。也可以直接用 `"kstrtobool":"basic"` 选择基本集合，用 `"kstrtobool":"true-false"` 增加 `t/f`，或用 `"kstrtobool":"enable-disable"` 同时增加 `t/f` 和 `e/d`。此字段和 `gki` 只能选择一个，执行报告会记录选择。

### 从发行版目录生成模块清单

在仓库根目录执行以下命令。替换镜像和文件路径，多个来源目录可以重复指定 `--module-dir`。脚本按模块文件名建立索引，只为主目标和需要的依赖读取头信息。同名文件冲突或缺少依赖时会报错。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/boot.img --module-dir /images/modules \
  /images/modules/example.ko > modules.json
printf '%s\n' '{"environment":{"kind":"linux-kernel","cpu":{"backend":"unicorn"},"module_id":"linux.target","kernel_id":"linux.core","resolve_dependencies":true}}' > execution.json
build/bin/neverd execution execution.json --modules=modules.json
```

以上请求只准备链接。收到创建成功的响应后，输入 `{"id":"check","op":"inspect"}` 查看 `environment_report`，再输入 `{"id":"end","op":"quit"}` 退出。省略 `--kernel` 时也应从请求里去掉 `kernel_id`。脚本不会遍历未指定的宿主目录。

### 暂存模块时核对符号

生成清单时可以把 `--check-symbols` 和 `--kernel` 一起使用。请使用同一版本的脚本和 CLI。下面从 `vendor_dlkm_a` 选取驱动，核对内核和包内依赖提供的符号。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/boot.img --check-symbols --package /images/super.img \
  --partition vendor_dlkm_a --partition system_dlkm_a \
  --stage-dir ./checked-drivers example.ko > modules.json
```

脚本只读取入选模块，逐个在内核和该模块自身 `depends` 能到达的依赖中查找导入。即使没有重定位，也会检查 `module_layout` 等[版本要求](https://github.com/torvalds/linux/blob/v6.18/kernel/module/version.c)。每个声明的 CRC 都要一致。找不到的[弱导入](https://github.com/torvalds/linux/blob/v6.18/kernel/module/main.c#L1455-L1469)单独计数。

[符号命名空间](https://docs.kernel.org/core-api/symbol-namespaces.html)按严格方式检查。即使某个内核允许省略声明，这里也要求 `import_ns` 精确匹配。遇到 `module:` 限制时，使用者的模块名必须匹配导出方列出的名称或以星号结尾的模式。只有模块名允许连字符与下划线互换。

成功时标准输出仍为清单，标准错误按使用者和符号统计核对数量。失败时脚本指出不匹配项，清理本次新建的暂存目录，不向标准输出写出清单。检查只读取元数据，不执行代码。重定位、指令支持、许可证和其他内核加载策略需要另行核对。

### 用匹配的内核准备独立模块环境

如果驱动要使用独立模块助手，可以从同一次构建的内核读取配置和类型。下例中的模块需要操作数据包缓冲区，内核中含有 BTF。第一条命令生成模块清单，第二条生成执行配置。内核只提供元数据，不会加入来宾模块清单。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --module-dir /images/modules /images/modules/example.ko > modules.json
python3 scripts/prepare_linux_kernel.py --neverd build/bin/neverd \
  --kernel /images/boot.img --sk-buff /images/modules/example.ko > execution.json
```

[prepare_linux_kernel.py](../../scripts/prepare_linux_kernel.py) 默认使用 `linux.target`，也可通过 `--module-id` 指定清单 ID。用 `--options` 传入现有执行 JSON，可以保留后端、外部声明、依赖选择、参数和预算。脚本核对架构。如果提取到 UTS 发行版本，还会与模块 `vermagic` 比较。这些检查无法证明两份文件来自同一次构建。

脚本从 `CONFIG_HZ` 读取 `tick_hz`，缺少证据时不填写。x86-64 的 `kernel_page_size` 为 4096，arm64 则核对 Image 标志和内核配置。`--gki-from-image` 要求 UTS 中存在 Android 分支。`--sk-buff` 调用 `types --no-debug` 读取内核 BTF 中的结构布局，避免相邻的调试文件改变结果。其他驱动可省略此选项。已有设置冲突或配置包含 `kernel_id` 时会报错。外部函数、设备和数据包内容仍由使用者提供。

### 读取 Linux initramfs 和 Android 启动内存盘

使用 `--list-bootconfig` 查看原始 initramfs、Android boot 或 init_boot 内存盘以及 UKI 中保存的 [Linux 启动配置](https://docs.kernel.org/admin-guide/bootconfig.html)。对于 [vendor_boot v4](https://source.android.com/docs/core/architecture/bootloader/implementing-bootconfig)，该命令读取单独的配置区。只有 UKI 查询需要 NeverD 可执行文件。

```sh
python3 scripts/prepare_linux_modules.py --package /images/vendor_boot.img --list-bootconfig
python3 scripts/prepare_linux_modules.py --package /images/initrd.img --list-bootconfig
```

没有配置时 `bootconfig` 为 null。`offset`、`size` 标明配置数据在输入文件中的位置和长度。`text` 去掉了末尾的空字节，数量记录在 `trailing_nuls` 中。非 UTF-8 内容用 `text_hex` 返回。带 Linux 尾部的配置还会给出校验和 `checksum` 和魔数后面的对齐字节数 `padding`。

模块搜索也会核对配置长度（最多 32 KiB）和字节和，验证通过才跳过这段尾部。魔数后允许最多三个空字节。厂商配置区可以只含文本。工具不解释配置语言，也不会补写引导程序的选项。`--list-ramdisks` 会在存在厂商配置区时列出其位置和大小。

如果 UKI 内有一个 `.initrd` 节且没有 `.profile` 节，`linux_boot` 会提供从原文件开始计算的 `initrd_offset`、不含 PE 对齐填充的 `initrd_size` 和整个文件的 `input_sha256`。同一个文件可以同时用作内核和驱动包。根据镜像里的模块目录和文件名调整参数。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/linux.efi --package /images/linux.efi \
  --package-root usr/lib/modules --stage-dir early-drivers virtio_blk.ko > modules.json
```

工具核对整个文件的 SHA-256，只索引所选节的私有副本。UKI 包上限为 1 GiB，内存盘仍受下文的大小限制。工具不选择多配置镜像的启动项，也不合并额外的 EFI 组件或内存盘。

`--package` 可直接读取 Linux `newc` 或 `crc` CPIO、Android `boot` v0 至 v4、`init_boot` v4、`vendor_boot` v3 至 v4。在 `init_boot` 里只读取内存盘，另用 `--kernel` 指定内核镜像。默认模块根目录是 `lib/modules`，可用 `--package-root usr/lib/modules` 调整。

```sh
python3 scripts/prepare_linux_modules.py --package /images/vendor_boot.img --list-ramdisks

python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/boot.img --package /images/vendor_boot.img \
  --ramdisk-index 0 --ramdisk-index 2 \
  --stage-dir early-drivers hci_uart.ko > modules.json
```

对于 [vendor_boot v4](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions)，`--list-ramdisks` 输出片段在表中的编号、名称、类型、厂商定义的板卡标识、文件偏移和长度。查看清单时无需启动 NeverD，也不会写出模块。根据目标板和启动模式选择从零开始的编号。示例选择 0 和 2，允许一个片段内的驱动使用另一个片段提供的依赖。使用时请替换编号和模块名。

多个片段至少要选一个。读取器检查整张表的范围，分别解压所选片段，只在这些片段里查找模块。未选取的 recovery 片段不参与查找。重复编号或同名候选无法确定时会报错。v3 只有一个内存盘，不接受编号。

支持 [Linux 初始内存盘](https://docs.kernel.org/driver-api/early-userspace/buffer-format.html)开头的零填充、早期未压缩 CPIO 与后续压缩归档的组合。gzip、bzip2、旧式 LZMA 和 XZ 使用标准库，Zstd 需要 Python 3.14 或 `backports.zstd`，旧式 LZ4 需要 Python `lz4` 包且须位于片段末尾。所选片段合计最多占 512 MiB，解压后合计最多 512 MiB，最多包含 128 个压缩成员与 65,536 个 CPIO 条目。只提取普通单链接文件，遇到校验不符或截断时停止。

### 从 Android ZIP 中选择镜像

先列出本地构建包中的 `.img` 文件。[Android target-files 构建](https://android.googlesource.com/platform/build/+/refs/heads/main/core/Makefile#6748)
可将镜像放在 `IMAGES/` 目录里。按清单中的完整名称选择，保留目录前缀。

```sh
python3 scripts/prepare_linux_modules.py --package target-files.zip --list-images
python3 scripts/prepare_linux_modules.py --package target-files.zip \
  --image IMAGES/vendor_boot.img --list-ramdisks
python3 scripts/prepare_linux_modules.py --package target-files.zip \
  --image IMAGES/system_dlkm.img --list-loads
python3 scripts/prepare_linux_modules.py --package target-files.zip \
  --image IMAGES/system_dlkm.img --kernel-image IMAGES/boot.img \
  --load-index 0 --stage-dir selected-modules --check-symbols
```

对于普通镜像，`--list-images` 读取 ZIP 目录，返回名称、原始大小、压缩大小、压缩方法和记录的 CRC32。
列清单时只选一个镜像。生成模块目录时，第一个 `--image` 提供目标模块，后续镜像和
`--provider-package` 一样从 `lib/modules` 提供依赖。选择 `super.img` 中的模块时仍需指定
`--partition`，`vendor_boot` 仍可用 `--ramdisk-index` 指定片段。

`--kernel-image` 会将内核保存在输出目录的 `linux.core.img`。内核与内存盘可取自同一个成员，
也可用 `--kernel` 指定外部内核。依赖或符号校验失败时，已写入的内核和模块一起回滚。

仅展开选中的普通文件，支持存储和 Deflate，解压时核对 CRC32，不将包内名称用作宿主路径。
ZIP 目录读取上限为 16 MiB，最多列出 256 个镜像，所选镜像解压后合计不超过 1 GiB。
保留的内核与模块共用原有的 512 MiB 上限。此处不验证签名，不支持嵌套 ZIP。

### 从 Android 完整 OTA 中选择分区

支持 [update_engine 第 2 版载荷](https://android.googlesource.com/platform/system/update_engine/+/refs/heads/main/update_metadata.proto)。
先运行 `--list-images`。直接读取 `payload.bin` 时，镜像名为 `<分区名>.img`。
如果 OTA ZIP 根目录以存储方式包含 `payload.bin`，清单会加上 `payload.bin/` 前缀。选择时保留完整名称。

```sh
python3 scripts/prepare_linux_modules.py --package payload.bin --list-images
python3 scripts/prepare_linux_modules.py --package payload.bin \
  --image system_dlkm.img --list-loads
python3 scripts/prepare_linux_modules.py --package ota.zip --list-images
python3 scripts/prepare_linux_modules.py --package ota.zip \
  --image payload.bin/system_dlkm.img --kernel-image payload.bin/boot.img \
  --stage-dir ota-modules --load-index 0 --check-symbols
```

清单显示分区大小、块大小、次版本、操作数量和记录的 SHA-256。列出时仅读元数据。
选择镜像要求次版本为零的完整载荷、分区散列和无重叠的完整目标区间。读取器按操作中的区间顺序处理
`REPLACE`、`REPLACE_BZ`、`REPLACE_XZ` 和 `ZERO`，核对已声明的操作散列及最终分区散列。
增量更新、`DISCARD`、需要旧分区内容的操作和缺块的分区会被拒绝。

读取器直接定位到选中的数据，未核验整个 OTA ZIP 成员的 CRC，也不认证签名。
清单上限为 16 MiB 和 65,536 条操作。每个选中分区最多包含 262,144 个目标区间。
沿用前文的镜像大小和暂存额度。处理过程只写本地临时文件和指定的输出目录，不运行更新器或安装脚本。

### 查看 Android 的 modules.load 清单

先查看启动内存盘或 DLKM 包里的 [Android 加载清单](https://source.android.com/docs/core/architecture/kernel/kernel-module-support)。这一步无需暂存模块。

```sh
python3 scripts/prepare_linux_modules.py --package system_dlkm.img --list-loads
python3 scripts/prepare_linux_modules.py --package vendor_boot.img \
  --ramdisk-index 1 --list-loads --load-list modules.load.recovery
```

`load_lists` 列出 `--package-root`（默认 `lib/modules`）下的普通文件 `modules.load` 和 `modules.load.*`。`path` 为相对路径。`requests` 里的 `index` 从 0 开始，`line` 从 1 开始，`entry` 保留原始条目，`name` 为规范化名称。`matches` 给出该目录树中的匹配文件数，0 表示缺失，大于 1 表示重名。空文件与未找到清单分别表示。每行写一个名称或路径，忽略空行和注释，保留重复请求。

可以按序号选择一个模块，生成单目标执行清单。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --package system_dlkm.img --load-index 0 --stage-dir ./first-module \
  --kernel ./Image --check-symbols > modules.json
```

默认要求唯一的 `modules.load`。需要其他文件时，用 `--load-list` 指定上面列出的完整相对路径。查看 `super` 镜像时用 `--partition` 选择一个主分区。准备模块时还可用其他分区提供依赖。

工具沿用 [Android libmodprobe](https://github.com/aosp-mirror/platform_system_core/blob/main/libmodprobe/libmodprobe.cpp#L38-L56) 的基本文件名匹配规则，还能识别支持的压缩后缀。清单中的路径不会用于打开宿主文件。主包只在清单所在目录及其子目录查找模块，显式提供的依赖来源仍然有效。暂存时会复核模块名并跟踪 `.modinfo` 依赖。请求顺序可能与初始化顺序不同。该入口不应用软依赖、屏蔽清单、模块参数或别名，也不会向宿主内核加载模块。

### 免挂载读取 Android DLKM

用 `--package` 指定本地分区镜像或构建归档，用 `--stage-dir` 指定尚不存在的目录。最后一个参数是目标模块的文件名。脚本只把目标及其依赖写入新目录。使用清单期间请保留该目录。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/Image --package /images/system_dlkm.erofs.img \
  --stage-dir selected-modules zram.ko > modules.json
```

驱动的依赖可以分布在多个分区。例如下面的命令从 `vendor_dlkm` 选取目标模块，并到 `system_dlkm` 查找它需要的 GKI 模块。请把 `sensor.ko` 换成实际文件名。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /images/Image --package /images/vendor_dlkm.img \
  --provider-package /images/system_dlkm.img \
  --stage-dir selected-drivers sensor.ko > modules.json
```

目标文件只在 `--package` 指定的包中查找。若已有本地 `.ko`，可以省略 `--package`，把最后一个参数换成文件路径。可重复指定 `--provider-package`，每个依赖包都从 `lib/modules` 读取。`--package-root` 和 `--ramdisk-index` 只作用于目标包。所有输入包合计最多四个，共用 512 MiB 的暂存上限。多个来源提供同名依赖时会报错并清理本次写出的文件。

默认从 `lib/modules` 读取。可直接传入 `system_dlkm_staging_archive.tar.gz`，或加上 `--package-root flatten/lib/modules` 选用扁平目录。读取 `unstripped_modules.tar.gz` 时加上 `--package-root unstripped`。tar 和 tar.gz 只需 Python 标准库。ext4 分区需在 PATH 中提供 `debugfs`，EROFS 分区需提供支持 `--ls`、`--cat` 的 `dump.erofs`。

这两种文件系统均支持原始分区和 [Android sparse v1 稀疏分区](https://android.googlesource.com/platform/system/core/+/main/libsparse/sparse_format.h)。脚本会在私有临时文件中展开数据块和填充块，把跳过的区域视为零，并核验镜像声明的 CRC32。输入上限为 1 GiB，展开后上限为 512 MiB，最多包含 65,536 个块记录。若使用 `super` 容器，可直接[选择逻辑分区](#从-android-super-镜像读取-dlkm-分区)。

脚本不会挂载镜像、跟随模块符号链接或覆盖已有目录。也可以用 `--module-dir` 补充外部依赖，同名候选会报错。解压后的 tar 和暂存的模块总量分别限制在 512 MiB 以内。最多枚举 65,536 个条目、4,096 个文件系统目录，每个目录的列表上限为 4 MiB。

## Linux 与 Android 用户态

两种架构共用[进程模型](process-emulation.md)中的 Linux 服务。可按[已发布的 GKI 分支](android-gki-kernels.md)选择系统调用语义，例如 `{"linux_kernel":{"gki":"android16-6.12"}}`。选择分支不会加载内核文件，也不会改变 Bionic 的 API 版本。

`getrlimit` 和 `prlimit64` 可以读取来宾栈大小及文件描述符上限。`sched_get_priority_min` 和 `sched_get_priority_max` 可查询调度策略的优先级范围，其中 `SCHED_EXT` 的支持取决于[所选分支](android-gki-kernels.md)。`sched_yield` 允许就绪的来宾线程接替运行。这些操作不改变宿主配置。

[按偏移读写文件](process-emulation.md#显式内存文件)支持 `pread64`、`pwrite64`、向量读写和零标志的 v2 调用。显式偏移不改变共享游标。v2 的偏移 `-1` 使用共享游标。

其他服务覆盖事件计数器、定时器、管道、文件描述符复制和标志、私有 futex 等待、掩码唤醒、队列转移和原子更新。GKI 6.1 起支持多地址等待 `futex_waitv`，6.12 起新增独立的 `futex_wait`、`futex_wake` 和 `futex_requeue`。参见[分支差异](../android-gki-kernels.md#counter-sizes-descriptor-identity-and-private-waits)。阻塞操作保留原来的打开文件对象，描述符编号被复用后也不会改为访问新对象。Android 原生库支持两个架构的普通重定位、Android 压缩重定位和 RELR。JNI、Java 和 DEX 入口仍限于 arm64。寄存器、线程局部存储、变参和观测格式见 [Android 原生库指南](../android-native-emulation.md)。

Linux 和 Bionic 的 `readv`、`writev` 共用 LP64 参数表导入规则。阻塞时保留原来的打开文件和参数表，唤醒后再检查实际用到的缓冲区。离线 TCP 支持短读，UDP 保留报文边界。5.10 至 6.6 的 GKI 先导入参数表再检查文件模式，6.12 和 6.18 先检查模式。旧版 `timerfd` 用两个 4 字节缓冲区接收计数会返回 `EINVAL`，6.12 和 6.18 可以把一个 8 字节计数分散写入这两个缓冲区。

两套原生 ABI 的 `snprintf` 和 `vsnprintf` 支持 `%f`、`%F` 形式的双精度定点输出，分别消耗通用和向量寄存器，寄存器用完后按各自的调用约定从栈中取值。暂不支持长双精度、科学计数法和区域相关格式。

### 离线列出 KUnit 套件和用例

```sh
python3 scripts/list_linux_kunit.py --library build/bin/libneverd.so \
  --kernel /gki/kernel-6.12-gz /gki/kunit-example-test.ko
```

模块使用拆分 BTF 时提供配套内核。模块自带完整 BTF 时可以省略 `--kernel`，即使指定了内核也直接从模块读取布局。保留模块的局部符号和重定位表。共享库可以关闭 CPU 模拟。脚本从 [KUnit 注册表](https://github.com/torvalds/linux/blob/v6.18/include/kunit/test.h)读取普通套件和初始化套件，用 BTF 确定 `kunit_suite` 与 `kunit_case` 字段布局，再按 i386 REL、x86-64 或 arm64 RELA 解析指针。

JSON 中的 `arch` 表示架构。`suites` 按注册顺序列出所在节、名称、对象符号、用例数组和回调。每个用例包含名称、`run_case` 和已设置的参数回调。若存在外部回调，`imports` 列出它们的名称，链接时仍需提供对应实现。没有注册表的模块返回空的 `suites`。指针无法解析、符号不唯一或数组不完整时，命令报错退出，不输出部分清单。列举过程不会运行模块。

### 用真实 GKI 模块验证 KUnit 调用

准备同一构建的内核、`kunit.ko` 和 `kunit-example-test.ko`。示例模块需要保留 `example_gen_params` 和 `example_params_array` 两个局部符号。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12-gz --module-dir /gki \
  /gki/kunit-example-test.ko > kunit-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules kunit-modules.json --arch aarch64 --release 6.12
```

x86-64 构建使用 `--arch x86_64`。默认用 Unicorn，宿主支持时也可指定 `--backend kvm`。`--release` 按 6.6、6.12 或 6.18 选择参数生成器的接口和预期数据。脚本逐个核对元素指针、内容、说明缓冲区和末尾空指针。6.18 还会验证传入的测试上下文中记录的数组地址、长度和元素宽度。测试停在已加载阶段，不执行模块初始化或完整的 KUnit 测试套件。

### 核对已注册的 KUnit 参数数组

从 `list_linux_kunit.py` 的输出中选择用例。例如，下面的命令读取 ext4 inode 测试中的时间戳边界参数。

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12-gz --module-dir /gki --check-symbols \
  /gki/ext4-inode-test.ko > ext4-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules ext4-modules.json --case inode_test_xtimestamp_decoding
```

脚本从模块读取架构，按 BTF 选择生成器的参数形式。用例重名时加 `--suite ext4_inode_test`。需要限定数组对象时加 `--array test_data`。来宾在链接完成后暂停，只调用用例登记的本地生成器，不执行模块初始化或 `run_case`。

结果包含数组符号、元素大小、数量、每个元素的字节偏移和说明。说明不是 UTF-8 时使用 `description_hex`。对于[两参数接口](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/include/kunit/test.h)，脚本根据前两次返回值和对象大小推导步长。对于[三参数接口](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/kunit/test.h)，脚本将来宾 `struct kunit` 里的数组描述与链接后的对象核对。两种接口都会检查每个元素的地址和末尾空指针。只支持非空静态数组，用例不能依赖参数初始化或清理回调。默认最多 256 个参数，可以用 `--max-params` 调整。

### 单独调用无需初始化和清理的 KUnit 用例

`--run-case` 在链接好的 Linux 来宾中调用登记的本地测试函数。可以复用上面的 ext4 清单。

```sh
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules ext4-modules.json --run-case inode_test_xtimestamp_decoding \
  --suite ext4_inode_test --array test_data
```

普通用例调用一次。对于静态参数数组，工具先核对生成器的完整输出，再对每个元素调用一次测试函数。BTF 决定结构布局、资源链表字段和 `enum kunit_status` 的取值。[旧版循环](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c#L582-L623)从下标 0 开始。带[父上下文](https://github.com/torvalds/linux/blob/v6.18/lib/kunit/test.c#L661-L701)和三参数生成器时从 1 开始。每次调用重新建立测试缓冲区和空资源链表，日志指针为空。已链接的模块数据在多次调用之间保留。

`results` 逐项给出下标、返回时的状态和可选说明。说明不是 UTF-8 时使用 `comment_hex`。出现 `KUNIT_FAILURE` 时输出 JSON 并以状态码 1 退出。`KUNIT_SKIPPED` 会保留在结果中。若来宾异常停止、状态未知、父对象被修改、资源链表未清空或上下文有意外改动，命令会报错并且不输出部分结果。

默认只接受没有初始化或清理回调的普通套件。需要四字节的 `spinlock_t` 和受支持的 `struct kunit` 字段。此模式跳过模块初始化，没有 KUnit 调度、日志流和断言恢复，默认不设置当前用例指针。默认要求测试正文返回时资源链表已清空。返回状态仅说明隔离调用的结果。完整测试请使用内核的 KUnit 运行器。

### 调用 KUnit 的用例级初始化与退出回调

套件为每个用例登记了模块内的 `init` 或 `exit` 时，在 `--run-case` 后加 `--with-fixture`。各阶段使用相同的来宾地址，沿用同一份 `struct kunit` 和其中的 `priv`。参数数组的每个元素有独立的测试上下文。按照[内核回调顺序](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c#L354-L393)，`init` 返回非零时把用例标为失败，跳过正文，仍执行已登记的 `exit` 和指定的资源清理。来宾发生故障时停止调用。暂不支持套件级回调、参数回调、导入的初始化或退出函数，以及仅在内核初始化阶段运行的套件。

`fixture` 列出已登记的回调。每项结果用 `body_ran` 表示是否调用了正文。如果有 `init`，`init_result` 给出其 32 位有符号返回值。`calls` 只统计实际执行的正文。

以 x86-64 GKI 6.12 的[资源测试](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/kunit-test.c#L498-L518)为例，将下面的配置保存为 `resource-heap.json`。测试模块自行分配初始化所需的内存，因此它和 `kunit.ko` 都要绑定堆服务。复用前请核对当前构建的缓存槽位和导入名称。

```json
{
  "size": 65536,
  "fill": 165,
  "linked_imports": {
    "kunit": ["__kmalloc_noprof", "__kmalloc_cache_noprof", "kfree"],
    "linux.target": ["__kmalloc_cache_noprof", "kfree"]
  },
  "kmalloc_caches": [
    {"offset": 8, "size": 96},
    {"offset": 48, "size": 64},
    {"offset": 72, "size": 512}
  ]
}
```

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12 --module-dir /gki --check-symbols \
  /gki/kunit-test.ko > resource-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules resource-modules.json --run-case kunit_resource_test_init_resources \
  --with-fixture --cleanup-resources resource-heap.json
```

### 设置当前 KUnit 用例

部分[资源回调](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/kunit-test.c#L469-L497)会读取 `current->kunit_test`。指定 `--current-test` 时，脚本核对测试模块与内核的 BTF。每次调用初始化、正文、退出和清理函数时，脚本先用 `inspect` 取得第一个缓冲区的来宾地址，再把它写入当前任务的对应字段。参数生成器单独执行。可复用上面的清单和堆配置。

```sh
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules resource-modules.json --run-case kunit_resource_test_action_ordering \
  --with-fixture --current-test --cleanup-resources resource-heap.json
```

arm64 使用 `SP_EL0` 指向的任务块。x86 需要匹配的每 CPU 变量 `current_task`，或以该指针开头的 `pcpu_hot` 结构。脚本会验证 CPU 0 的指针指向 `init_task`。结果中的 `current_test` 记录指针来源、任务大小和字段偏移。该字段初始必须为空。函数返回后，若[来宾清理函数](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c#L840-L870)尚未清空该字段，脚本会将其清零。若当前任务改变或该字段被替换为其他非零指针，验证会停止。此选项不改变调度状态、静态键和日志存储。

### 在来宾中释放 KUnit 资源

使用来宾堆存放 KUnit 资源时，可在 `--run-case` 后加 `--cleanup-resources`。文件只包含[堆配置](#让指定模块使用来宾堆)。目录中须有 ID 为 `kunit` 的配套模块 `kunit.ko`。脚本会核对其 `kunit_cleanup` 导出，以及它与测试模块共用的 BTF 布局。

以 arm64 GKI 6.12 的 IIO 格式化测试为例，将下列配置存为 `heap.json`。测试会分配输出缓冲区并登记清理动作。复用前按实际构建核对分配器名称和缓存槽位。GKI 6.6 构建可能使用 `__kmalloc` 和 `kmalloc_trace`，对应示例中的两个 `_noprof` 函数。

```json
{
  "size": 65536,
  "fill": 165,
  "linked_imports": {"kunit": ["__kmalloc_noprof", "__kmalloc_cache_noprof", "kfree"]},
  "kmalloc_caches": [{"offset": 8, "size": 96}]
}
```

```sh
python3 scripts/prepare_linux_modules.py --neverd build/bin/neverd \
  --kernel /gki/kernel-6.12-gz --module-dir /gki --check-symbols \
  /gki/iio-test-format.ko > iio-modules.json
python3 scripts/verify_linux_kunit.py --library build/bin/libneverd.so \
  --modules iio-modules.json --run-case iio_test_iio_format_value_fixedpoint \
  --suite iio-format --cleanup-resources heap.json
```

工具逐项核对堆中资源的前后指针，保持来宾地址和正文返回的缓冲区内容，调用配套模块的 [`kunit_cleanup`](https://github.com/torvalds/linux/blob/v6.12/lib/kunit/test.c)。每条结果附带 `cleanup`。本例正文返回时有一个资源和两个在用块，清理结束时已释放两个块，分配失败次数为零。计数包含本次用例及清理操作。若清理改变用例结果、链表损坏或清理后仍有在用块，验证会停止。每个参数都从空堆开始。

## 用本地内核复验

同时指定 `--backend` 和 `--edge-cases`，脚本会额外调用来宾的 `int_sqrt` 19 次，逐项与 Python 的 `math.isqrt` 核对。用例覆盖零、完全平方数及其相邻值、符号位两侧和无符号最大值。i386 按 32 位字长验证，x86-64 和 arm64 按 64 位验证。`sqrt_cases` 只统计这些额外调用。

同时指定 `--backend` 和 `--memory-ops`，脚本会调用镜像中的 `memset`、`memcpy`、`memmove` 和 `memcmp`。四个符号都必须能解析。检查覆盖零长度、未对齐地址、大块清零、两个方向的重叠移动和无符号字节比较。脚本核对整个缓冲区及两端未写入区域，检查返回指针和比较结果的符号。`memory_ops` 按函数给出调用次数。

为 i386、x86-64 或 arm64 镜像同时指定 `--backend` 和 `--snprintf`，需要能解析[两个格式化函数](https://github.com/torvalds/linux/blob/v6.12/lib/vsprintf.c#L2772-L2823)。`formatted_output` 分别统计 28 次 `snprintf` 和 28 次 `scnprintf` 调用。前者返回完整输出所需的字节数，后者返回实际写入的字节数，均不含结束符。检查覆盖零容量、截断、动态宽度和精度、整数提升与 64 位参数，并逐次核对整个目标缓冲区及两个输入缓冲区。i386 使用 `linux_kernel_i386_cdecl`。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --snprintf /images/kernel
```

配合 `--backend` 使用 `--dma-masks`，可在初始清零、采用直接 DMA 的来宾设备上调用 `dma_set_mask` 和 `dma_set_coherent_mask`。脚本对 32 至 64 位范围内十种掩码宽度进行 30 次调用。检查项包括两个掩码及其相邻字节、可选的同步标志，以及流式指针为空时的 `-EIO`。所选内核需要支持这些直接 DMA 地址范围。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --dma-masks /images/kernel
```

脚本默认从 BTF 读取 `device` 和 `scatterlist`。缺少这些信息时，给 `--dma-layout` 传入匹配的[掩码布局](#协商驱动-dma-掩码) JSON 对象。例如 `'{"dma_mask":348,"coherent_dma_mask":352,"address_bits":64}'` 适用于验证所用的 Debian 6.1 i386 PAE 构建。其他内核需要核实偏移。结果包含入口地址、地址宽度、布局来源、可选的同步位和调用次数。

同时使用 `--device-refs` 和 `--backend`，可直接验证内核镜像中的 `get_device` 与 `put_device`。脚本先分别传入空指针，再验证 16 个正引用计数。每次获取都要返回原设备指针，释放后整个设备缓冲区必须恢复原值。所有测试都会保留最后一个引用。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --device-refs /images/kernel
```

脚本从 BTF 定位嵌套引用计数和[初始化标志](https://github.com/torvalds/linux/blob/v6.12/lib/kobject.c#L596-L698)。缺少 BTF 时可以提供 `--device-ref-offsets REFCOUNT INITIALIZED_BIT`。两项都以 `struct device` 起点为基准，第一项按字节计，第二项按位计。验证所用的 Debian 6.1 i386 PAE 内核采用 `--device-ref-offsets 28 256`。输出包含两个偏移、布局来源、入口地址和调用次数。

对提供 `dev_driver_string` 的 i386、x86-64 或 arm64 内核，同时使用 `--device-names` 与 `--backend`。驱动、总线和设备类各有三种状态，分别为对象不存在、对象的名称指针为空、对象提供名称。脚本检查全部 27 种组合是否返回对应的来宾指针，或在三个对象都缺失时返回空字符串。每次调用后还会逐字节比较来宾缓冲区。

```sh
python3 scripts/verify_linux_kernel.py --neverd /path/to/neverd \
  --backend unicorn --device-names /images/kernel
```

`device_names` 报告调用次数、布局来源和 `struct device` 中的偏移。默认用镜像内的 BTF 核对四个结构体。没有 BTF 时，追加 `--device-offsets DRIVER BUS CLASS` 并传入同一构建的三个互不相同且按指针宽度对齐的字节偏移。相关字段和样例对象总共应能放入 64 KiB。

同时指定 `--backend` 和 `--bitmap-logic` 可验证上文的六种位图运算和四种比较，要求镜像中十个符号均可解析。脚本检查零位、整字、末尾不足一字以及 32,769 位等输入，逐字节比较各输入、目标和保护区，覆盖同址写入。谓词只核对旧版 `int` 和新版 `bool` ABI 共用的低字节。`bitmap_logic.calls` 给出调用次数（120），`bitmap_logic.word_bits` 给出客户机字长（32 或 64 位）。

同时指定 `--backend` 和 `--byte-search`，脚本会调用镜像中的 `memchr`、`memchr_inv` 和 `memscan`，能解析 `bcmp` 时还会验证二进制相等性。检查覆盖首个匹配或不同字节、零长度、未命中时的指针、未对齐缓冲区和内嵌零字节之后的差异。每次调用都核对整个输入区保持不变。

`byte_search.entries` 和 `byte_search.calls` 分别给出地址和调用次数。`byte_search.memscan_low_byte` 表示 `memscan` 比较前是否把第二个参数缩为一个字节。脚本先用大于 255 的正值探测，再用 32 位负值交叉核对，无须提前指定 GKI 版本。

同时指定 `--backend` 和 `--seq-file`，脚本会调用镜像中的 [`seq_file` 写入函数](https://github.com/torvalds/linux/blob/v6.1/fs/seq_file.c)。镜像必须能解析 `seq_putc` 和 `seq_write`，还需能解析 `seq_puts` 或 [`__seq_puts`](https://github.com/torvalds/linux/blob/v6.12/include/linux/seq_file.h#L110-L121) 中的至少一个。两个字符串入口都存在时会分别测试。脚本逐字节比对结构前缀、输入、输出和两侧的保护字节，覆盖空缓冲区、已满、恰好写满以及空间不足的情况。字符可占用最后一个字节。二进制写入必须多留一个字节，否则返回 −1 并标记溢出，不复制数据。`seq_file` 结果按函数列出调用次数。同一组输入也用于 i386、x86-64、arm64 模块导入测试。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --seq-file /images/kernel
```

同时指定 `--backend` 和 `--decimal`，脚本会在 i386、x86-64 或 arm64 镜像中按名称调用 `num_to_str`。24 个无符号 64 位输入覆盖十进制每八位分组和 32 位边界附近的数值。每个输入搭配六种容量和字段宽度组合，逐字节核对前导空格、数字、两侧保护区和返回长度，并检查末尾未写入 NUL。容量不足时必须返回零且缓冲区保持原样。`decimal.num_to_str` 统计全部 144 次调用。缺少该符号时检查失败。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --decimal /images/kernel
```

同时指定 `--backend` 和 `--tty-baud`，脚本会调用镜像中的 [`tty_termios_encode_baud_rate`](https://github.com/torvalds/linux/blob/v6.12/drivers/tty/tty_baudrate.c)。镜像必须能解析这个符号。结果中的 `tty_baud` 分别统计从 B0 到 B4000000 的 31 种标准速率和 15 个边界用例，覆盖收发速率不同、输出速率为零、近似匹配、BOTHER 精确匹配和 32 位无符号整数边界。每次调用都核对 [44 字节 `ktermios`](https://github.com/torvalds/linux/blob/v6.12/include/uapi/asm-generic/termbits.h) 的控制标志、输入和输出速率，并检查其余字段和两侧的保护字节是否保持原值。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --tty-baud /images/kernel
```

同时指定 `--backend` 和 `--calendar`，脚本会调用镜像中的 [`mktime64`](https://github.com/torvalds/linux/blob/v6.12/kernel/time/time.c) 和 [`time64_to_tm`](https://github.com/torvalds/linux/blob/v6.12/kernel/time/timeconv.c)。两个符号都必须能解析。16 个时间点包括 1970 年前的日期、闰年、2038 年和 2106 年的 32 位边界。每个时间点使用三种偏移，逐字段核对[来宾结构](https://github.com/torvalds/linux/blob/v6.12/include/linux/time.h)及其前后的字节。i386 的 `struct tm` 年份字段为 32 位，x86-64 和 arm64 为 64 位。

`calendar` 对象按符号列出实测调用次数。对 1970 年及以后的日期，还会检查镜像可解析的 [RTC 函数](https://github.com/torvalds/linux/blob/v6.12/drivers/rtc/lib.c)。`rtc_time` 的年内天数从 1 开始。若能解析 `rtc_valid_tm`，则另测七组无效日期或时间。校验使用固定输入和独立的日期计算。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --calendar /images/kernel
```

同时指定 `--backend` 和 `--bit-counts`，脚本会调用来宾的 `__sw_hweight32`，并检查镜像里能解析到的 8、16 和 64 位版本。输入覆盖零、逐个置位和多种密集位模式。i386 用 `eax` 和 `edx` 分别传递 64 位输入的低半和高半。结果的 `bit_counts` 按函数名列出检查次数。再加 `--decompile` 可以核对普通、LLVM 和快速模式是否都生成单参数、有返回值的 `__sw_hweight32` 定义。

给执行命令加上 `--ticks` 后，脚本会调用镜像本身的 `clock_t_to_jiffies(100)` 测量每秒节拍数。若该名称无法解析，则将 499999 和 500001 微秒各自换算的节拍数相加再减一。`ticks.source` 记录所用函数。脚本核对可用的 `CONFIG_HZ`，再使用 `__msecs_to_jiffies` 和 `__usecs_to_jiffies` 检查舍入与饱和边界。高于 1000 Hz 时还需要 `jiffies_to_msecs`。结果中的 `ticks.tick_hz` 可用于同一内核所编译模块的 `environment.tick_hz`。若能解析 [`jiffies64_to_nsecs`](https://github.com/torvalds/linux/blob/v6.12/kernel/time/time.c)，脚本还会核对 7 组转换，包括超出 32 位的输入，结果记入 `ticks.nsec_cases`。若每个节拍对应整数纳秒，最后一组检查 64 位无符号回绕。其他频率下会限制输入，确保除法前的乘积不会溢出。

同时指定 `--backend` 和 `--interruptible-sleep` 后，脚本会先做 `--ticks` 检查，再调用镜像中的 `msleep_interruptible`。脚本用零毫秒请求判断内核是否多加一个节拍，并按同一规则核对其余输入。共 21 个请求，最大为 `INT_MAX`。仅当每个节拍对应整数毫秒时，才允许镜像缺少 `jiffies_to_msecs`。没有指定 `gki` 时，可把输出中的 `interruptible_sleep.msleep_extra_tick` 用在独立模块配置中。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd \
  --backend unicorn --interruptible-sleep /images/kernel
```

检查要求 `thread_info` 位于任务结构开头。arm64 使用通过 `SP_EL0` 指定的来宾任务，x86 要求 `current_task` 或 `pcpu_hot` 的首个字指向镜像中的 `init_task`。结果中的 `task_source` 记录所用来源。脚本临时设置来宾 `thread_info.flags` 的一位，让函数立即返回，并在恢复 `int_sqrt` 执行前还原原字节。这项检查核对立即中断时的取整行为，不推进调度器，也不向宿主发送信号。

用 `--backend unicorn --rcu-read` 检查启用抢占式 RCU 的内核。脚本按睡眠检查相同的方式定位当前任务，要求初始嵌套计数和 `rcu_read_unlock_special` 都为零，然后调用镜像内的 `__rcu_read_lock` 和 `__rcu_read_unlock`，分别嵌套至 1、2、3、6 层再退出。每次调用后检查深度和待处理标记。结果中的 `rcu_read` 给出两个函数地址、24 次调用的计数、任务来源、布局来源和字段偏移。检查只覆盖单任务的快速路径。

脚本默认从所选镜像的 `task_struct` BTF 取偏移。镜像无 BTF 时，可用 `--rcu-read --rcu-offsets NESTING SPECIAL` 显式指定同一构建中 `rcu_read_lock_nesting` 和 `rcu_read_unlock_special` 的字节偏移。这会跳过 BTF 查询，批量指定镜像时请确保所有镜像的偏移一致。

对导出 `int_sqrt` 的镜像，可一次指定多个文件。脚本把每个文件单独复制到空目录，核对头信息和导出表，每个文件输出一行 JSON。任一文件验证失败时返回非零退出码。

```sh
python3 scripts/verify_linux_kernel.py --neverd build/bin/neverd --decompile --backend unicorn Image boot.img vmlinuz
```

`--decompile` 会比较按导出名和地址生成的 `int_sqrt` 控制流图，在 `cfg_blocks` 中报告基本块数，并检查普通、LLVM 和 Fast 输出是否都有单参数的 `int_sqrt` 定义和值返回语句。`decompile_bytes`、`llvm_bytes` 和 `fast-decompile_bytes` 分别记录输出字节数。这些源码检查不能证明算术结果等价。`--backend` 在来宾中调用 `int_sqrt(1764)` 并校验结果为 42。i386 使用 `--backend unicorn`。只做静态检查时省略 `--backend`。

执行 arm64 镜像时，`shadow_call_stack` 报告是否启用影子调用栈。内嵌配置有 `CONFIG_SHADOW_CALL_STACK=y` 时，脚本提供独立影子栈并检查 X18 在返回时是否恢复。其他内核可能把 X18 当作临时寄存器。若已知目标启用了影子栈但镜像缺少这项配置，可在 `--backend` 后加上 `--shadow-call-stack`。显式禁用影子栈的镜像和其他架构会拒绝此选项。

使用 `--mount-options --backend unicorn` 时，脚本在来宾内存里建立独立的选项表，调用镜像中的 `match_token` 和 `match_int`。两个符号都要能按名称解析。检查包括三个子串的起止地址、匹配到一半时留下的范围、默认标记，以及子串边界外多出的数字。`mount_options.match_int` 记录有符号返回码。对比 `bytes_23` 和 `bytes_24` 可以看到第 24 字节是否使转换返回 `-ERANGE`（`-34`）。如果五次都返回 `-ENOMEM`（`-12`），脚本会核对输出区保持原样。这只说明隔离调用无法完成分配，不能据此判断设备启动后的可用内存。

若目标镜像能按名称解析 `kstrtoull`、`kstrtoint`、`kstrtobool`，可在 `--backend unicorn` 后加上 `--parameters`。脚本会调用真实函数，核对返回码及输出缓冲区内的全部 16 个字节。`parameters.boolean_inputs` 分别报告目标是否接受 `true`、`false`、`enable`、`disable`。arm64 探针使用 16 KiB 全零任务区。

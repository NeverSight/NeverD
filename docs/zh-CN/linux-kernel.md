[English](../linux-kernel.md) · [文档索引](README.md)

# Linux 和 Android 内核镜像与模块

可以离线读取 i386、x86-64 和 arm64 的内核与模块。下面的命令也适用于关闭仿真功能的构建。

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
- x86 的 bzImage 需有 Linux setup 头、加载到高地址的标志，以及 2.08 或更新的启动协议。装载器按协议提取内部 ELF，并根据装载段和可执行节把物理入口换算为虚拟地址。
- [统一内核镜像 UKI](https://uapi-group.org/specifications/specs/unified_kernel_image/) 需要唯一的、由文件提供的 `.linux` 节。装载器检查节范围和内核架构，支持独立或嵌套的 [arm64 EFI zboot](https://github.com/torvalds/linux/blob/v7.0/drivers/firmware/efi/libstub/zboot-header.S)。`linux_boot` 按实际层次给出 `unified_kernel_image` 和 `efi_zboot`。载荷偏移从原文件开头计算。装载器不运行固件、不验证签名、不挂载 initrd。
- arm64 支持平坦的 Image 和带 EFI 入口的 Image。原始镜像地址、从 kallsyms 恢复的链接地址与设备启动后的实际地址需分开看。`headers --json` 在验证 Image 头后给出 `linux_arm64_image`，包括整数形式的 `text_offset`、`image_size`、`flags` 和解读后的 `endianness`、`near_dram_base`。仅在明确声明页大小时返回 `page_size`，值为 4096、16384 或 65536 字节。Android 启动头里的对齐值只描述外层容器。
- 支持 gzip、bzip2、Linux 旧式 LZ4、Zstandard、XZ 和旧式 LZMA。[arm64 的 Image.bz2](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/boot/Makefile) 直接使用压缩流。[x86 的 bzImage](https://github.com/torvalds/linux/blob/v6.12/arch/x86/boot/compressed/Makefile) 采用 bzip2 时，还会核对 Kbuild 追加的解压长度。bzip2 要求可链接进共享库的静态库，配置时加 `-DCMAKE_DISABLE_FIND_PACKAGE_BZip2=ON` 可禁用。Zstandard、XZ 和旧式 LZMA 依赖构建时可用的库。仅使用 LLVM 的 Zstandard 解码路径需要已知解压长度。独立的压缩文件必须能识别为 arm64 Image 或带 Linux 模块元数据的可重定位 ELF。解压结果最多 512 MiB，解码器工作内存上限为 128 MiB。

JSON 的 `linux_boot` 或 `linux_module` 给出压缩类型、存储载荷在原文件中的偏移和长度、解压后字节数及 SHA-256。原文件的 SHA-256 继续标识输入。分析和按虚拟地址读取使用内部镜像，不能按解压后的偏移直接修改外层文件。

对于内含 ELF 的 x86 启动镜像和压缩内核模块，调试信息查找使用内层 ELF 的 DWARF、构建标识和 `.gnu_debuglink`。采用内嵌 DWARF 前，NeverD 会分别核对外层文件和解码后字节与加载时记录的摘要。分离调试文件可提供名称与行号，不能单独证明镜像内对象的范围。加上 `--no-debug` 可以跳过调试信息查找。

压缩的 ELF 模块要有可写的模块描述符，以及 `.modinfo` 中非空且以零结尾的 `vermagic`。单条记录含结束符最多 64 KiB。所有记录共用 4 MiB 预算，允许一个驱动声明大量设备别名。

用 `headers --modinfo` 列出模块的设备别名、固件、许可证、参数类型与说明、导入的命名空间和软依赖等声明。输出保留重复键、空值及原始顺序。加入 `--json` 可读出 `records` 中每一项的 `key`、`value` 和解压后 ELF 内的 `file_offset`。非 UTF-8 记录或缺少有效键值分隔的记录以 `raw_hex` 保存，不含末尾的零字节。C 接口为 `neverd_linux_modinfo_json`，Python 接口为 `Session.linux_modinfo`。详细查询最多返回 65,536 条记录。查询不会加载固件或修改运行参数。

原始和压缩模块的 `linux_module` 都会列出 `vermagic`、`alias_count` 和 `firmware_count`。若模块声明了 `name`、`description`、`srcversion` 和 `depends`，也会显示对应字段。`depends: []` 表示明确声明没有依赖，字段缺失表示没有声明。可以据此选择依赖模块，运行时只打开显式提供的镜像。

对于没有 EFI 导出目录的 arm64 Image，`exports`、`modules lookup` 和 `--func` 会核对内核导出表和 kallsyms 中的代码标签。名称和地址都要一致，首条指令需位于文件提供的可执行字节中，且不能越过下一个符号。查询排除只读数据和备用指令存储区，不更改自动发现的函数列表。单独反编译一个只有自动名称的函数时，普通和 Fast 输出会采用唯一可核实的代码导出名。若同一地址有多个导出名，则仍按地址命名。

即使 `funcs` 没有列出入口，`cfg --func` 也能按已核实的导出名或准确起始地址生成控制流图。仅凭函数内部的地址无法创建新图。`disasm`（包括单条指令 IR 和寄存器流）、`hex --addr`、`xrefs --addr` 也接受该导出名。

部分 Linux 6.1 及更新的内核只保留文本符号。确认内核版本和只读区间后，装载器会查找两段按名称排序的 PREL32 导出表、逐项对应的 CRC 以及连续的字符串池。两段都要有独立文本标签印证。如果证据不足、有多组候选，或镜像明确给出的边界损坏，就不据此绑定符号。

### 读取内核导出表中的代码和数据

```sh
neverd headers --kernel-exports --no-debug --json "$KERNEL"
```

结果包含 `arch` 和 `exports` 数组。每条记录给出 `name`、十六进制 `addr`，镜像有版本表时还会给出无符号的 `crc`。SDK 可用 `Session.linux_kernel_exports` 或 `neverd_linux_kernel_exports_json` 读取同一张表。

[Linux 导出表](https://github.com/torvalds/linux/blob/v6.12/include/linux/export.h)同时包含代码、`tty_std_termios` 等普通数据和每 CPU 数据。请按当前镜像解释地址。每 CPU 偏移还需要对应的 CPU 基址。对 arm64 的裸内核，普通 `exports` 视图仍保留原有的代码检查。

镜像缺少足够的表边界信息时，查询会报错。对声明了[符号版本](https://github.com/torvalds/linux/blob/v6.12/Documentation/kbuild/modules.rst)的模块，使用导出数据前先与 `headers --module-imports` 的名称和 CRC 逐项核对。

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

### 读取模块的拆分 BTF

如果 virtio 编译为模块，`struct virtio_driver` 可能只出现在模块类型表中。把 `KERNEL` 指向编译模块时[提供基表](https://github.com/torvalds/linux/blob/v6.1/scripts/Makefile.modfinal#L40-L46)的同一份内核。可以使用带 BTF 的 arm64 Image 或已链接的 vmlinux。`MODULE` 指向配套模块。第一条命令查询类型，第二条根据 `driver.json` 中的注册记录准备来宾布局。

```sh
neverd types --no-debug --btf-base="$KERNEL" --layout --json \
  --type=virtio_driver "$MODULE"
```

压缩模块也可以读取。查询会合并两张表的类型编号和字符串偏移。仅使用基础内核字符串的模块可以有[长度为零的字符串区](https://github.com/torvalds/linux/blob/v6.18/kernel/bpf/btf.c#L5089-L5096)。NeverD 会核对架构、`vermagic` 与内核 UTS 发行号，以及双方都有的导出符号版本。发行号相同的两次构建仍可能有不同的基表，请保留原始配对。含 `.BTF.base` 的[精简基表](https://github.com/torvalds/linux/blob/v6.12/kernel/bpf/btf.c#L5872)需要类型重定位，当前会明确拒绝。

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

一次可指定最多 256 个不同的 `--node` 路径。可选择不超过 32 MiB 的文本索引，或最多 64 个 `--module` 文件。直接读模块时还会列出各文件声明的固件。匹配时将连字符视为下划线，支持 `*` 和 `?` 通配符，拒绝方括号表达式及转义。不会查询其他总线别名、内建驱动或宿主配置。

第三条命令要求选中的节点可用且模块名唯一，并在解析依赖前用文件实际的 `.modinfo` 复核。也可以把 `--module-dir` 换成 `--package` 和新的 `--stage-dir`，从包内选择主模块。索引过期、候选缺失或重复时停止。

### 选择 Android 厂商内存盘片段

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

输入可用版本 17、兼容版本 16 的[扁平设备树](https://devicetree-specification.readthedocs.io/en/stable/flattened-format.html)、[拼接的 DTB 或 Android DT 表](https://source.android.com/docs/core/architecture/bootloader/dtb-images)，也可使用 [boot v2](https://source.android.com/docs/core/architecture/bootloader/boot-image-header) 或 [vendor_boot v3/v4](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions) 的 DTB 区域。DT 表 v0/v1 允许多个条目共享完全相同的范围。v1 还支持 zlib 和 gzip。单棵树在解压前后均限 16 MiB，每个容器最多 256 棵。多棵树需要显式选择从零开始的 `--dtb-index`。这个索引与内存盘分片无关。工具不会扫描内核尾部或应用覆盖层。

`--dt-property` 每次只加入一个明确的文件路径。按程序打开的 [Linux 设备树路径](https://github.com/torvalds/linux/blob/v6.12/Documentation/ABI/testing/sysfs-firmware-ofw) 指定。仅读取属性原始字节，保留大端数值、字符串列表中的 NUL 和空属性。未重建 procfs 符号链接或完整的 sysfs 目录。`security-` 前缀、缺失的属性、路径冲突和已明确禁用的接口都会报错。若启动加载器会修改属性，请提供修改后的树。文件内容不用于推断 CPU 数量或授予设备访问权。

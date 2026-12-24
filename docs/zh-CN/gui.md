**语言**：[English](../gui.md) | [简体中文](gui.md) | [繁體中文](../zh-TW/gui.md) | [日本語](../ja/gui.md) | [한국어](../ko/gui.md) | [Français](../fr/gui.md) | [Deutsch](../de/gui.md) | [Español](../es/gui.md) | [Italiano](../it/gui.md) | [Русский](../ru/gui.md) | [العربية](../ar/gui.md)

[← 文档索引](README.md)

# NeverD 桌面工作台

> 本页概述[英文指南](../gui.md)；完整的快捷键表、对话框行为和各种边界情况请见英文版。

桌面工作台是一个 Qt Widgets 应用，浏览和耗时分析分别由独立的 `neverd-worker` 进程完成。它以经典交互式反汇编器的布局启动，沿用该布局的窗口名称、菜单和默认快捷键，配色采用 Visual Studio Code 的 Dark+（默认）、Light+ 和高对比度主题。大多数图标是 Visual Studio Code 的图标 Codicons（CC BY 4.0，已在“关于 NeverD”中署名），按命令类别各涂一种契合主题的纯色；操作数格式为 JetBrains Mono NL 字形描边；控件铬、快速开始字形和徽标为 NeverD 的。工作进程通过公共 C ABI 链接与 CLI 相同的 `libneverd` 共享库，因此分析和反编译都留在库内，Qt 只负责呈现结果和协调请求。源码和图形请求使用一次性的只读工作进程，长时间的反编译不会拖慢函数列表或反汇编请求。GUI 既不链接 LLVM，也不链接 CLI，浏览二进制文件无需任何模型服务。

## 构建

Qt 是可选依赖，只有 `NEVERD_BUILD_GUI=ON` 时才会查找：

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

如需快速进行桌面开发，可针对已有的、版本匹配的共享引擎构建：

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| 用途 | 命令行 (CLI) | GUI |
| --- | --- | --- |
| 分析二进制文件 | `neverd` | `neverd-gui` |
| 处理 Harness 项目 | `neverd-harness` | `neverd-harness-gui` |

`bin/` 中提供四个快捷命令：`nd` 和 `nd-gui` 分别启动 NeverD 的命令行和图形界面，`ndh` 和 `ndh-gui` 对应 Harness 的两个入口。Windows 使用 `.cmd` 启动脚本，macOS 的图形界面使用 shell 启动脚本，其余快捷命令使用相对符号链接。配置时添加 `-DNEVERD_COMMAND_ALIASES=OFF` 可禁用这些快捷命令。

在 Windows 上，每个名称都带 `.exe`。在 macOS 上，请打开构建目录中的 `bin/neverd-gui.app` 或 `bin/neverd-harness-gui.app`；打包后的 `NeverD.app` 和 `NeverD Harness.app` 把工作进程放在应用包内，两个 CLI 命令位于 `bin/`。Windows 提供 ZIP，Linux 提供 tar.xz 压缩包，Debian 和 Ubuntu 另有可选的 `.deb`，Arch Linux 另有原生的 `.pkg.tar.zst`。在 Linux 上，运行 `build-gui/bin/neverd-gui FILE`，或使用已安装的桌面入口。

构建需要 C++20、CMake 3.24+、Qt 6.12+（Core、Gui、Widgets、Network、Svg、带 SQLite 驱动的 Sql、Concurrent 和 LinguistTools，外加 GuiPrivate 与 WidgetsPrivate 头文件），测试和 MCP 适配器还需要 Python 3.10+。首次配置时会按固定的 SHA-256 摘要下载 nlohmann/json 3.11.3 和 KDDockWidgets 2.4.1。桌面 CI 固定使用 Qt 6.12.0；所需的安全补丁见[打包指南](../../tools/neverd-gui/PACKAGING.md#qt-baseline)，发布时须附带编译私有头文件所用的那个 Qt 构建。在 Windows 上，请把 `NEVERD_ENGINE_LIBRARY` 设为运行时 DLL，把 `NEVERD_ENGINE_IMPLIB` 设为对应的导入库 `.lib`。也可以不依赖 Qt 单独构建工作进程：使用 `NEVERD_BUILD_WORKER=ON`，或单独配置 `tools/neverd-worker`。

## 打开文件

用 **文件 → 打开** 打开二进制文件或项目，也可以把单个文件拖到快速开始、工作台或浮动视图上；目录和网页 URL 不会被打开，源文件保持原位。**文件 → 新建实例** 会启动另一个带独立工作进程的工作台。已被另一个工作台打开的文件不会重复打开，因为写入锁限定每个文件只能由一个工作台持有。已打开程序时，**文件 → 打开**、最近文件和拖入的文件会像 IDA 默认那样在另一个工作台中打开，当前工作台及其未保存的编辑保持不动；在 **选项 → 常规** 中关闭 **在新实例中打开其他文件** 即可取消这一行为。

**快速开始**中的文件图标带有格式标签。除项目文件外，工作台根据文件头识别格式，未识别时显示 `BIN`。**文件**菜单和文件选择器中的图标只按扩展名提示文件类型。

选中标有**文件不存在**的记录，可通过右上角的**选择文件…**打开其他文件。按 Delete 可移除单条记录。

右键单击文件行、列表空白处、**最近的文件**标题或左侧的**最近**，选择**清空历史记录**。确认框默认选中**取消**，可按回车或 Esc 退出。确认清空后只移除最近打开的路径和时间，不删除磁盘文件，也不影响跳转历史。

**选项 → 常规 → 打开文件时自动应用内置签名** 默认关闭。开启后，下次打开文件时会从可执行文件旁的 `signature/` 目录[自动选择匹配的签名](signature-selection.md)，不读取当前工作目录或样本所在目录。输出窗口会显示匹配数；签名目录缺失或加载失败时会提示，但不影响文件打开。手动加载仍可使用。

**文件 → 加载文件 → 加载内置签名库** 会立即把同一个 `signature/` 目录应用到当前打开的文件，无需选择目录；函数列表的右键菜单（在行上或行下方空白处）也提供该命令。

缺少尾部 TLS 或证书数据的 PE 捕获文件仍可加载，并会报告不可用的元数据；无法使用的入口或导入元数据会报告在 **输出** 中，未知入口则在已映射的代码区域打开以便浏览，不会重建程序的 OEP。本地路径在所有平台上都使用 UTF-8，因此中文名称、空格和其他 Unicode 字符无需更改 Windows 系统代码页即可使用。

菜单和列表使用随附的 Noto 字体族，代码视图使用 JetBrains Mono NL。字号跟随桌面设置。简体中文、繁体中文、日语和韩语界面按所选语言显示字形和标点，日期和数字格式仍跟随系统。Windows 版默认至少使用 13 个逻辑像素，英文界面文字使用 Noto Sans SemiBold，代码使用 JetBrains Mono NL Bold。支持 FreeType 的 Windows 版默认采用灰阶抗锯齿。按住 Ctrl 滚动滚轮（macOS 上为 Command）可调整代码字号。**重置字号** 会保留已选字体和样式。用 `neverd-gui --default-code-font` 可单次试用内置代码字体，原有设置不变。要长期使用，请在 **选项 → 字体** 中恢复默认值并确认。

在代码视图中双击函数名，会在同一窗口中跟随它。后退和前进始终停留在当前代码窗口，并回到离开时的位置：每次跳转在历史中增加一个停靠点，跳转之后的点击和按键不会增加，工具栏按钮旁边的箭头会列出它能到达的停靠点。双击 goto 标签会移到它所标记的块，后退则回到 goto。

## 布局

没有文件时启动只显示快速开始，**启动时显示** 决定下次启动是否再次显示；**文件 → 快速开始** 随时可以调出它。每个最近文件都会显示其格式（ELF、PE、Mach-O、NeverD 数据库或普通二进制文件）、名称、所在文件夹和上次打开的时间。主窗口的位置、大小和最大化状态只在启动时恢复一次，F11 全屏只在本次运行内有效，**窗口 → 加载桌面布局** 还会一并恢复保存的窗口几何。默认桌面包含：

- 工作台自己绘制的标题栏：应用图标、菜单、显示当前文件名并打开命令面板（**Ctrl+Shift+P**）的命令中心，以及窗口按钮；
- 顶部的导航带：按库函数、普通函数、指令、数据、未探索字节和外部符号为整个地址空间着色，并标出当前位置；点击或拖动即可导航；
- 左侧的 **函数** 窗口，由工作进程分页提供，所以一百万个函数也只占用可见行的开销；
- 中央的 **NeverD 视图-A**，以 **十六进制视图-1**、**导入表** 和 **导出表** 为标签页；
- 底部的 **输出** 窗口，带有可输入表达式和工作台命令的命令行；
- 状态栏，含分析指示器（`AU: idle`、`AU: loading`、`AU: finding functions`、`AU: indexing references` 和 `AU: analysis finished`）、搜索方向和可用磁盘空间。

打开文件时，工作台不会被等待框阻塞：**NeverD 视图-A** 上方的卡片会显示文件名、引擎当前的步骤、已用秒数和一条细进度条，**输出** 会记录初始分析用了多长时间。每个窗口都是一个停靠窗格：拖动标签页即可拆分、堆叠或浮动，把浮动窗口的内部标题栏拖到停靠目标上即可放回。

**窗口 → 保存桌面布局** 记住当前排布。**重置桌面布局** 恢复默认，清除已关闭窗格的旧位置，并将键盘焦点交回反汇编。重置后，「字符串」与反汇编在同一组标签页中打开。光标在函数内时，直接按 **F5** 或 **Tab** 即可在右侧打开伪代码。首个 IR 窗格也在右侧打开。普通的关闭和重开仍会保留手动分栏，重置不会删除已命名的布局。

首次打开字符串、本地类型、路径查找器或分析查询时，新标签页与刚才使用的反汇编视图放在同一组。关掉反汇编后，工作台会优先复用现有的文档标签组，不会在输出区下方逐层堆叠。添加途经点时仍停留在原标签页。桌面环境允许时，跳转、交叉引用和查找窗口会出现在发起操作的窗格上方。

如果恢复桌面后「字符串」仍在反汇编下方，点工具栏的「字符串」或按 Shift+F12，第一次调用就会把它放回反汇编所在的标签组。保存桌面时关掉过这个标签也一样。用「窗口」菜单切换不会移动标签，仍可拖出分栏。

在反汇编中按 F5 或 Tab 可左右对照阅读。即使保存桌面时伪代码在下方，首次打开伪代码或 IR 时也会显示在反汇编右侧。后续代码文档在右侧以标签页切换。

插件任务也在同组标签页中打开。搜索结果则放在文档下方，方便逐项对照反汇编内容。

## 视图

从 **文件 → 检查对象文件…** 或 **视图 → 打开子视图** 打开[对象检查器](object-inspector.md)。它在开始程序分析前即可显示文件、成员和虚拟范围。通过编辑计划菜单预览并导出副本。

**反汇编** 是整个映像按地址排序的单一清单，采用经典格式：段头、带属性和栈变量的函数头、`proc`/`endp`、`loc_` 标签、数据项、对齐和交叉引用注释，以及经典的指令写法（`retn`、`[rbp+var_30]`）。箭头边栏会画出分支，点击标识符会高亮它的所有出现位置，**搜索 → 锁定高亮** 最多可同时保持八个单词高亮，每个用各自的颜色。在指令上按 **Shift+V** 可打开指令检视器：它说明这条指令的作用，并对原生指令列出其字节、有序的 LowIR 操作和与之对应的 MedIR 操作（见[指令导航指南](../gui-instruction-navigation.md#inspect-one-instruction)）。**图形视图**（Space）把当前函数分层排布，带有绿色和红色的条件边和图形概览。

打开文件时只显示反汇编。**F5** 为当前函数打开独立的伪代码窗口，**Tab** 切换到最近使用的代码窗口；在源码窗口内按 F5 会重建该函数的分析。两种视图的光标互相跟随，与 Hex-Rays 一样：在任一视图中移动，另一视图会选中对应的行且不增加历史记录，代码窗口菜单中的 **与反汇编同步** 可关闭这一行为。切换标签页时，已开始的反编译会在后台继续完成，**取消待处理的请求** 会明确停止工作。

伪代码以函数原本所用的语言呈现：符号表明是 C++、Rust 或 Go 的就用该语言，否则用 C；窗口菜单中的 **C** 会把所有函数都按 C 显示。`neverd decompile --language=rust`、`go` 或 `source` 可在 CLI 中输出相同的视图。**快速** 开关显示快速反编译路线生成的文本，便于快速阅读，精确度较低，Ctrl+F5 仍会写出完整的反编译结果。数字默认以十六进制显示，除非十进制才是它的自然读法；右键点击数字可选择进制，**H** 在十六进制和十进制之间切换。花括号块可以用行号旁的箭头折叠，也可以用 Ctrl+Shift+[ 和 Ctrl+Shift+] 折叠和展开，复制时始终包含被隐藏的代码。

原生 HighC 默认跳过可选的符号表达式化简；源码窗口的 **优化** 菜单可以启用它，**所有函数都符号化简** 会把它设为默认。经 LLVM 生成的 C 默认启用控制流恢复和 O2，另有 O0、O1、O3 和自定义的优化遍选择。对应的 CLI 选项是 `--llvm-opt=O2`、`--llvm-control-flow=true` 和 `--symbolic-simplify`。**LLVM IR** 视图显示把临时槽提升为 SSA 的提升后 IR，它是可独立阅读和汇编的单个模块，`neverd export --format ir --func` 会写出同一个模块。

默认按 ASCII、UTF-8、UTF-16LE 和 UTF-32LE 查找字符串，并在一次扫描中按常见代码页（windows-1252、GBK、Big5、Shift-JIS 和 EUC-KR）查找 C 字符串；**选项 → 字符串字面量** 用于选择编码、首选代码页和最小长度。**搜索 → 字符串引用**（Ctrl+Shift+F12，或命令行中的 `strref [text]`）会列出所有引用字符串的指令。**十六进制视图-1** 跟随反汇编光标，其右键菜单中的 **文本编码** 可用其他编码读取文本列。

按 G 打开 **跳转到任意位置**，保持输入框为空。右键点击任一跳转记录或列表空白处，选择 **清空跳转历史**。预览会清空，光标回到输入框。最近的文件和前进、后退记录不受影响。

手动缩窄列表中的地址或十六进制长度列时，末尾的数字会保留。带段名的地址从中间省略。复制时仍会得到完整的值。

**导入表**、**导出表**、**名称**、**字符串**、**段** 和 **书签** 是带快速过滤和可排序列的选择列表，正在运行的过滤可以取消并继续。**跳转到任意位置**（G）接受地址、名称或 `main+0x10` 这样的表达式，并预览按 Enter 会到达的位置。交叉引用（X、Ctrl+X、Ctrl+J）列出来自工作进程引用索引的调用（`p`）、跳转（`j`）、读（`r`）、写（`w`）和偏移（`o`）引用。**视图 → 打开子视图 → 类型库**（Shift+F11）列出把类型并入程序的系统库，项目会在 `libraries.json` 中保存这一选择。**视图 → 打开子视图 → 路径查找器** 用于查找函数之间的调用路径：Shift+F9 从光标所在函数开始一条路径，Ctrl+Shift+F9 添加下一个途经点。输出窗口的命令行默认按十六进制计算表达式，并可运行 `g`、`x`、`n`、`c`、`d`、`f`、`graph`、`hex`、`strref`、`analyze` 和 `save`；`help` 会列出它们。

## 链接

**编辑 → 复制链接** 会复制一个 `neverd://` 链接，指向当前聚焦视图所显示的位置（地址、函数或伪代码行、列表行或本地类型）。链接采用 IDA 的形式 `neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`，地址相对于映像基址，并带有输入文件 SHA-256 的前几位，使 NeverD 能拒绝指向其他构建的链接。**跳转 → 跳转到链接** 会跟随 `neverd://` 链接或 IDA 的 `ida://` 链接。`neverd-gui --list-instances` 列出正在运行的工作台，`neverd-gui neverd://…`（或 `--link URL`）把链接发送给已载入该程序的工作台，`neverd-gui --register-link-handler` 则让这类链接在任何位置点击都能这样打开。服务端位于用户的运行时目录中，会拒绝其他用户的连接。

## 键盘

命令默认键沿用 IDA 的传统方案，再加上反编译器的 F5、Tab 和 Ctrl+F5；**选项 → 快捷键** 列出每个命令及其按键。单键快捷键只在分析视图拥有键盘焦点时生效。

| 按键 | 操作 |
| --- | --- |
| G | 跳转到地址、名称或表达式 |
| Esc / Ctrl+Enter | 上一个 / 下一个位置 |
| Enter / Alt+Enter | 跟随操作数 / 在新视图中跟随 |
| Space | 切换图形视图和文本视图 |
| F5 / Tab | 打开伪代码 / 在反汇编与最近使用的代码窗口之间切换 |
| X / Ctrl+X / Ctrl+J | 操作数的引用 / 该项的引用 / 来自该项的引用 |
| N | 重命名光标下的名称或该地址 |
| P | 在该地址创建函数 |
| D / A / U | 把该项变为数据 / 字符串 / 字节 |
| T / Y | 把操作数显示为结构体偏移 / 设置类型 |
| ; 或 / | 输入或编辑当前地址的注释 |
| Alt+M / Ctrl+M | 标记位置 / 跳转到已标记的位置 |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | 搜索文本 / 字节，及重复搜索 |
| Ctrl+Shift+Up / Ctrl+Shift+Down | 上一个 / 下一个函数 |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | 函数、名称、段、字符串 |
| Ctrl+F | 列表中的快速过滤；在代码窗口中查找文本 |
| Ctrl+W | 保存项目 |
| Ctrl+Shift+P | 命令面板 |

标题栏中央在未打开文件时显示“命令面板”，打开后显示文件名。空间足够时，旁边会显示快捷键。在命令面板和快捷键列表中，可用 ↑、↓ 选择结果，用 **Page Up**、**Page Down** 翻页，无需离开搜索框。在**选项 → 快捷键**中，可拖动表头分隔线调整列宽。筛选或清除筛选时，列宽保持不变。

`;` 和 `/` 都会打开同一个注释编辑器。在对话框中，回车键按下默认按钮（通常是 **确定**），与 IDA 和 Windows 一致。**编辑 → 复制**（Ctrl+C）复制聚焦窗口中的选区；在没有选区的反汇编或代码窗口中，则复制光标下的单词。**编辑 → 导出数据**（Shift+E）把选中的项或十六进制视图字节导出为十六进制文本、C 字符串或 C 数组。`scripts/compare_gui_with_ida.py --ida <installation>` 会对照 IDA 安装检查快捷键表。

## 加载新文件

没有项目的二进制文件会先显示 **加载新文件**，与 IDA 一致。列表给出引擎能读取该文件的每种方式，例如 `ELF64 for x86-64 (Shared object) [elf]` 和 `Portable executable for AMD64 (PE) [pe]`，最后是 `Binary file`。NeverD 无法加载的行显示为灰色，原因写在提示中，并默认选中第一个可加载的行。**Binary file** 把任意文件当作某一种处理器的代码来读取，固件和内存转储需要这样做：NeverD 用 28 种指令集的统计模型从字节中判断处理器，说明字节显示了什么，无法确定时则把选择权交给你。**映像基址**、**文件偏移**、**加载大小** 和 **入口点** 均为十六进制，**平台**（默认为 **从代码中识别**）决定调用约定和 C 类型的大小。所选内容保存在 `load.json` 中；CLI 用 `--loader binary --processor aarch64 --load-base 0x80000`（另有 `--load-offset`、`--load-size`、`--load-entry` 和 `--platform`）传入，`neverd identify <input>` 会列出同样的行。**文件 → 加载文件 → 重新加载输入文件** 通过全新的工作进程再次读取输入，并保留已保存的注释。

调试信息会在文件加载前询问，只针对新打开的输入，项目会保存每次的回答：

- 在 CodeView 记录中指明了 PDB 的 PE 会询问 **加载 PDB 文件**。选择 **是** 会加载匹配的副本，或从搜索路径中第一个有该文件的符号服务器下载（`_NT_ALT_SYMBOL_PATH` 和 `_NT_SYMBOL_PATH`，默认是微软的公共服务器），只发送 PDB 的名称和构建标识；CLI 使用 `--symbol-path` 和 `--download-symbols`。
- 带 DWARF 的 ELF 或 Mach-O 映像会询问 **找到 DWARF 信息**。对话框会指出存放它的文件，查找顺序与 GDB 相同（`.dSYM`、build-ID 目录、`.gnu_debuglink` 和拆分的 `.debug` 文件）；CLI 用 `--no-dwarf` 拒绝它。
- 链接器 MAP 只在没有 PDB 或 DWARF 描述的映像上加载，加载前会询问 **找到 MAP 文件**；`--map`、`--no-map` 和 `--map-unchecked` 控制它。
- 带静态符号表的映像会先询问 **找到符号表**，因为任何人都可以往里写入误导性的名称；`--no-symtab` 会跳过符号表。

**文件 → 加载文件** 之后可以把 **PDB 文件**、**DWARF 文件** 或 **MAP 文件** 加载到已打开的映像中，**C 头文件**（Ctrl+F9）则用头文件中的声明打开本地类型编辑器。没有 CodeView 标识的 PE，可以在通过机器类型和节布局检查后，确认所选 PDB 用于分析，命令行中的 `--pdb <file> --pdb-unverified` 效果相同。

## 保存和共享项目

二进制文件的项目是紧挨着它的一个文件夹，以它命名：`ls` 的项目保存在 `ls.neverd/` 中。重命名、函数编辑、数据项、操作数格式、代码编辑、本地类型、书签、调试文件和类型库都会随操作即时写入，注释则先暂存，直到 **文件 → 保存**（Ctrl+W）。文件夹内每种编辑对应一个 JSON 表（`project.json`、`annotations.json`、`renames.json`、`functions.json`、`items.json`、`operands.json`、`code.json`、`types.json`、`load.json`、`bookmarks.json`、`debug.json` 和 `libraries.json`），另有自带的 `.gitignore` 和 `.gitattributes`，以及一个 `local/` 目录，存放每位用户自己的撤销历史、日志、桌面布局和写入锁，不纳入版本控制。表以排序后的键写出，行按地址排序，因此差异只显示编辑内容。`project.json` 记录二进制文件的名称、大小和 SHA-256，用另一个构建打开项目时会在输出窗口中提示。

团队通过 git 共享该文件夹，无需项目服务器。在每个克隆中运行一次 `neverd setup-git`：它会配置合并驱动 `neverd merge-project`，按行、按字段合并每张表，因此不同地址上的编辑不会冲突，只有双方以不同方式修改的同一行才会标记为冲突。工作台会监视该文件夹，并在打开期间加载 git 或其他工具所做的更改。脚本和 AI 代理可以直接编辑这些 JSON 文件；在没有工作台持有项目时，也可以使用 CLI（`neverd annotate`、`rename`、`function-edits`、`items`、`operands`、`bookmarks`），有工作台持有时则使用该工作台的 MCP 连接。

## 数据库

**文件 → 打包数据库** 把项目及其二进制文件写入一个 SQLite 文件（`ls` 对应 `ls.nddb`），并先保存暂存的注释；每次打包是一个事务，因此数据库不会处于写了一半的状态。直接打开 `.nddb` 文件即可在任何地方继续项目，甚至不需要原始二进制文件：输入会被解包到工作目录并核对其 SHA-256，**文件 → 保存** 会把编辑写回数据库，如果其中的项目在此期间发生了变化，会先询问。位于不可写文件夹（例如 `/usr/bin`）中的二进制文件同样可以打开，数据库、注释文件和写入锁保存在用户数据目录中。每个数据库都带有 SQLite 应用程序 ID `NDDB`，重命名后仍可打开，而其他应用程序的 SQLite 文件绝不会被读取或写入。

## 编辑、历史和分析

注释先暂存、显式保存，而重命名、函数编辑和数据项会立即提交。打开另一个文件、重启工作进程或带着未保存的编辑退出时，会提供保存、放弃和取消。注释、重命名、函数编辑和数据项命令都有与输入哈希绑定的有界撤销与重做历史，预写日志可恢复被中断的保存，每个可写输入由一个工作进程通过操作系统的建议锁独占持有。

- **编辑 → 函数 → 创建函数**（P）在光标处创建函数，**删除函数** 则不再把它当作函数；**编辑函数**（Alt+P）打开 IDA 的对话框，可设置名称、颜色和 **不返回**。这些编辑保存在 `functions.json` 中，`neverd function-edits <input>` 也会读写它。
- **编辑 → 重命名**（N）按反汇编清单和伪代码显示的方式为任意地址命名。名称不能含空格，也不能是 `sub_1234` 这样的自动名称。名称保存在 `renames.json` 中，`neverd rename <input> --addr <address> --to <name>` 会写入它们。
- **编辑 → 代码**（C）从所选字节开始，到一个基本块结束为止定义原生指令，**数据**（D）依次切换字节、字、双字和四字，**字符串**（A）把该处的字符串定义为一项，**取消定义**（U）把字节还原为字节显示。这些项保存在 `items.json` 中（`neverd items <input> --data <address> --size 4`）。
- **编辑 → 操作数类型** 可把操作数的数值显示为十六进制（Q）、十进制（H）、二进制（B）、字符（R）、偏移（O）、改变符号（`_`）或按位取反（`~`）。**结构体偏移**（T）按函数通过同一指针所做的访问对本地类型排序，并把成员应用到所有使用它的指令。
- **编辑 → 设置类型**（Y）为函数、参数、局部变量或全局变量指定取自程序本地类型的 C 声明，输入时即时检查。若无法读取声明，可选中并复制原因，按 Enter 关闭。选择结构体类型时，可拖动分隔条调整预览宽度，下次打开会沿用这个比例。伪代码菜单还提供 **拆分变量**、**映射到变量** 和 **取消变量映射**。每次更改是一步撤销，类型断言保存在 `code.json` 中。

打开文件绝不会启动全程序分析：反汇编清单、函数列表、引用和图形来自加载器和逐函数的工作，空闲的工作进程会补充检测器发现的函数，再并行构建引用索引。**选项 → 分析 → 全程序分析** 在需要时运行完整流水线，并把恢复出的 switch 跳转表加入清单。开启空闲时分析后，第一个分析工作进程还会在你首次访问之前预先渲染伪代码，从最小的函数开始，把紧凑文本保存在 `local/render-ahead`、清单事实保存在 `local/listing-facts` 中，这两个目录你可以随时删除。

## 调用点类型

HighC 会沿着本地副本、私有栈保存和分支汇合追踪记录指针，因此当各条路径对类型意见一致时，成员访问会保留字段名。对于 ELF 和 Mach-O 中常见的 Itanium 主虚表，带类型的接收者和经过验证的重定位槽可以确定所声明的虚方法：调用处会显示 `virtual` 注释，并新增 `vcall` 和 `vslot` 引用。这些引用描述的是静态类型的声明，并不证明运行时的重写目标。在 **伪代码** 或 **LLVM C** 中，把光标放在调用行上，选择 **设置调用类型**：输入完整的 C 声明，例如 `int log(const char *format, ...);`，并逐行列出实际的尾部参数类型。该原型会在两种 C 视图中应用于这次调用。此功能支持 x64 和 AArch64 上 PE、ELF 和 Mach-O 的标量与指针 C ABI；寄存器值、传出栈写入或可变参数浮点载体无法证明时，会拒绝该编辑，不会虚构参数。

## 语言、查询和 MCP

界面默认使用英文，并内置全部 11 种项目语言；**选项 → 语言** 无需重新加载分析即可立即切换，阿拉伯语会镜像窗口外框，而代码和地址仍保持从左到右。**选项 → 常规** 用于选择主题（Dark+、Light+、深色高对比度、浅色高对比度，或“系统”：跟随桌面的浅色或深色模式及其高对比度设置）。

**视图 → 打开子视图 → 分析查询** 运行内置的映像元数据、函数和字符串查询，**导入查询** 则从带版本的 JSON 文件添加只读的查询定义；它们不能运行脚本（清单模式见[工作进程协议](../../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests)）。CLI 提供相同的类别，每个都带 `--json`：

打开后焦点在查询列表，可直接用方向键选择。空间充足时，列表会自动加宽以显示操作名称；拖动分隔条可自行调整宽度。

| 查询操作 | CLI 示例 |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

如需复用某个查询，可把它的命令和选项保存到文本参数文件中，例如 `functions.args`：

```text
funcs
--json
```

对任意输入运行 `neverd @functions.args binary` 即可。**视图 → 打开子视图 → MCP 连接** 只在你要求时才启动连接：带显式参数列表的本地 stdio 程序，以及启用 TLS 验证、可选 bearer 凭据和自定义 CA 文件的 Streamable HTTP。这里的 MCP 是互操作客户端，不是模型提供方。NeverD 自己的原生 MCP 服务器 `neverd-mcp` 使用 MCP 2025-11-25 的换行 JSON-RPC，并在自己的进程中运行引擎：

```sh
neverd-mcp --file /absolute/path/to/binary
```

要共享已打开的 GUI 项目，请在 MCP 连接中启用会话共享，并用其凭据文件附加：

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

附加的客户端查询同一个工作进程和修订，不会启动另一个项目写入方，并在共享结束、GUI 关闭或项目变化时结束。详见 [MCP 说明](../../tools/neverd-mcp/README.md)。

## 打包与验收

`cmake --install build-gui --prefix dist` 会调用 Qt 的部署脚本，处理 Widgets、Svg 和 Sql 插件；可分发的包还必须带上匹配的引擎及其依赖。macOS 可以创建临时签名的开发包：

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

这是开发用应用，不是经过公证的发行版。公开发布前，请在每个目标平台上测试原生对话框、输入法、辅助功能、混合 DPI 屏幕和平台打包，因为离屏测试无法证明这些。`--startup-benchmark` 会写出从主入口到首次绘制反汇编清单的启动里程碑（见[基准测试工具](../../tools/neverd-gui/benchmarks/README.md)）。依赖和许可证输入见[打包指南](../../tools/neverd-gui/PACKAGING.md)，实测证据和尚未满足的发布标准见[验收记录](gui-qualification.md)。

## 交互式字节补丁

在分析视图或十六进制视图中按 **J** 打开补丁，再按第二个键选择操作：J（NOP）、A（汇编）、B（字节）、F（填充所选指令范围）、G（总是分支）、N（从不分支）、I（反转）、S（跳过调用）、K（跳过并返回值）、C（立即数）、W（重写函数）、R（还原）、P（已修改字节）和 E（导出）。**编辑 → 补丁** 和右键菜单中也有同样的操作。在反汇编和十六进制视图中，**JJ** 立即应用 NOP，**JG**、**JN**、**JI** 和 **JS** 在引擎验证后应用各自的单指令更改，Ctrl+Z 和 Ctrl+Shift+Z 撤销和重做。汇编编辑会以 Intel 或 AT&T 语法实时预览编码，较短的编码用 NOP 补齐；在十六进制视图中，**F2** 编辑当前字节。

已修改的清单行带有标记和底色，已修改的十六进制字节带下划线；**Ctrl+Alt+P** 打开 **已修改字节** 表，输出窗口会记录每次提交的更改。输入文件保持不变，覆盖层保存在 `patches.json` 中。**用 C 重写函数** 用 clang、NeverC 或 GCC 编译替换代码，生成新的二进制文件和一份回执。**生成已打补丁的二进制文件** 从不可变的输入重放覆盖层，写入新文件，拒绝已存在的目标，重新计算 PE 校验和，仅在明确要求时才移除代码签名。CLI 可预览、应用、还原和导出字节补丁：

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python 提供 `preview_byte_patch`、`apply_byte_patch`、`revert_byte_patch`、`byte_patches`、`save_byte_patches`、`load_byte_patches`、`assemble` 和 `export_byte_patches`。

## 外部进程插件

**插件 → 插件管理器** 导入进程清单，更改已保存的启用状态，重试激活，显示诊断信息并卸载注册项。命令和任务历史按插件名称和稳定 ID 分组，提供方运行在 GUI 之外，因此关闭任务窗格不会中断它们的任务运行时。见 [GUI 进程插件](gui-plugins.md)、[NPH](plugin-host.md) 和[独立 SDK 示例](process-plugin-sdk.md)。

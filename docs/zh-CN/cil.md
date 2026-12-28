**语言**：[English](../cil.md) | [简体中文](cil.md)

# .NET（CLI）程序集反编译

`neverd cil` 把 CLI 程序集（ECMA-335，即 .NET 的 DLL 或 EXE）中的方法反编译为 C。它们走与原生代码相同的流水线：读取元数据和 CIL，降级为 LowIR，再经过 MedIR、HighIR 和 HighC。

把托管 DLL 或 EXE 拖进[工作台](gui.md)，就能在主窗口并排查看方法列表、CIL 指令和恢复出的 C。文档接口 `neverd_vm_document_json_v1` 使用 `"cil"` 格式，以 MethodDef 令牌标识方法。PC 是方法体内的偏移，不是映像地址。读取时不执行代码，也不查找相邻程序集。用 `neverd_free_string` 释放报告。

```sh
python3 scripts/build.py build-release --target neverd
build-release/bin/neverd cil Library.dll --json
build-release/bin/neverd cil Library.dll -o Library.c
build-release/bin/neverd cil Library.dll --reference bin/Release/net10.0 \
    --reference /usr/share/dotnet/shared/Microsoft.NETCore.App/10.0.0 \
    -o Library.c
```

`--json` 输出无会话接口 `neverd_cil_recover_json_v1(path, options)` 的报告。
`options` 可为 `NULL` 或 `{"references":["dir1","dir2"]}`。成功时，
`source` 为生成的 C；`methods` 按元数据顺序列出名称、完整名称、令牌、入口和
`has_body`。没有方法体不同于无法还原；后者会注明 `refusal`。即使退出码为 0，
也要检查这些字段。调用方用 `neverd_free_string` 释放报告。

`--reference DIR`（可重复）指定一个目录，其中以 `Name.dll` 的形式存放输入所引用的程序集：它们说明其他程序集的枚举和类是什么样的（见[引用](#引用)）。

## 组成部分

| 部分 | 归属 | 职责 |
|---|---|---|
| 元数据读取器 | `lib/loader/CIL/CILMetadata.cpp` | 读取 CLI 头、元数据根及其各个流、全部表、各个堆，以及方法体和其中的异常子句 |
| 签名 | `lib/loader/CIL/CILSignature.cpp` | 读取方法、字段、局部变量和类型的签名，以及枚举的底层类型 |
| 引用 | `lib/loader/CIL/CILReferences.cpp` | 在调用者给出的程序集中，经由它们的转发项，找到引用所指的类型 |
| 代码读取器 | `lib/loader/CIL/CILCode.cpp` | 解码方法的 CIL：每条指令的操作数、执行前的栈高度和跳转目标 |
| 名字 | `lib/loader/CIL/CILNames.cpp` | 按 C# 的写法命名令牌、类型和方法，并列出方法的 CIL |
| 降级 | `lib/lift/CIL/CILLowering.cpp` | 为每个栈位置确定其种类，并把一个方法降级为 LowIR |
| 恢复 | `lib/pipeline/CILRecovery.cpp` | 构建程序集的映像，逐个降级方法，证明哪些方法不会返回，并输出 C |

读取器遇到格式错误的程序集会明确失败，消息会说明问题所在的位置和原因。它们的限制值定义在 `neverd/loader/Limits.h`。

## 读取器接受的内容

- 带 CLI 头（数据目录 14）的 PE 映像；其元数据根，以及优化（`#~`）或未优化（`#-`）的表流；`#Strings`、`#US`、`#GUID` 和 `#Blob` 堆；ECMA-335 II.22 中的全部表。
- 精简与完整两种方法体，以及小型和完整两种异常子句。
- 全部 CIL 指令和前缀，以及方法、字段、局部变量、类型规范和泛型实例化的签名。

## 降级能读取的内容

- int32、int64、native int、float32 和 float64 的整数与浮点运算：回绕运算、带检查的运算（`.ovf`）和除法。
- 移位、按位运算、取负、比较和全部跳转，包括 `switch`。
- 全部转换，包括不带检查和带检查的。
- 参数和局部变量，包括小整数类型和枚举，以及它们的地址（`ldarga`、`ldloca`）：被调用者可以经这个地址写入（C# 的 `ref` 和 `out` 参数）。
- 静态字段，以及类的实例字段（`ldfld`、`stfld`、`ldflda`），包括 volatile 访问：本程序集的类，以及引用说明了其布局的其他程序集的类。
- 按签名调用本程序集和其他程序集的方法：泛型类型实例的方法以实例的类型实参代替类型参数，泛型方法的实例以其自身的实参代替；虚调用；对类或值类型使用 `newobj`。
- 值类型（结构体）：本程序集的、由引用给出定义的其他程序集的，以及泛型值类型的实例（`Nullable<int>`）；可作局部变量、参数、返回值、类和其他值类型的字段、数组元素和栈上的值，并支持对它们或内建类型使用 `initobj`、`ldobj`、`stobj`、`cpobj` 和 `sizeof`。对值类型或内建类型使用 `box`、`unbox` 和 `unbox.any`。
- 类型检测（`isinst`、`castclass`）和方法地址（`ldftn`，用于构造委托）。
- 内建类型、枚举、值类型和引用的一维数组（`newarr`、`ldlen`、`ldelem`、`stelem`，以及元素不是引用时的 `ldelema`），以及经地址的读写（`ldind`、`stind`）。
- `ldstr`、`ldnull`、`throw`、`dup` 和 `pop`。

## C 的读法

名字：

- 方法名为 `Type__Method`，不带命名空间。嵌套类型写在外层类型之后（`Outer_Inner`），泛型类型去掉元数（`List`），`.ctor` 和 `.cctor` 写作 `ctor` 和 `cctor`。第一个之后的重载会加上参数类型（`Console__WriteLine_int`），仍冲突时再加编号。
- 静态字段名为 `Type__field`。`newobj` 用某个构造函数完成的分配写作 `Type__new`。
- 虚调用的分派写作 `Type__Method__virtual`，类型检测写作 `Type__isinst` 和 `Type__castclass`，数组的分配以元素类型命名，如 `Int32__newarr`；数组的数组写作 `Int32_array__newarr`。装箱写作 `Type__box`，拆箱写作 `Type__unbox`。
- 泛型类型的实例连同其类型实参一起命名：`Nullable_Int32__get_HasValue`、`List_String__Add`；泛型方法的实例也是如此，它是一个独立的函数，C 按名字调用它但不定义它（`L__Same_Int32`、`Array__Empty_String`）。

类型和值：

- bool、char、int8 到 int64 及其无符号形式分别是 `uint8_t`、`uint16_t` 和相应宽度与符号的 C 整数。float32 和 float64 是 `float` 和 `double`。枚举就是其底层整数；其他程序集的枚举须由引用给出其定义。对象引用是 `void *`。
- native int 和指针为 64 位，与 64 位运行时一致。
- 对象引用是对象第一个字段的地址。本程序集的类先排布基类的字段，再按程序集声明的顺序排布自己的字段，每个字段按其自然对齐；运行时为对象保存的信息（包括其类型）位于这个地址之前。
- 数组引用是其长度（一个 64 位整数）的地址，元素紧随其后，每个元素的宽度与其类型相同。
- 方法的参数依次为 `a0`、`a1` 等；实例方法的 `this` 在最前面。
- 值类型的值存放在方法的栈帧中：每个该类型的局部变量有自己的槽，每条产生这种值的指令（读取、调用的结果、`newobj`、`dup`）也有，宽度与类型相同。值类型的字段按顺序排布，每个字段位于能被其对齐整除的下一个偏移；泛型值类型的实例在其字段指代类型参数的位置排布类型实参。值类型的参数以调用者所持副本的地址（`void *`）传递，被调用者把它当作自己的值来读写；值类型的返回值写入调用者的存储，其地址作为第一个参数、位于 `this` 之前（`void Vt__Make(void *result, int32_t a0)`）。对值类型使用 `newobj` 时，先把它的槽清零，再以该地址为 `this` 调用构造函数。
- 方法取了地址的局部变量或参数，在整个调用期间都存放在方法的栈帧中，地址就指向那里；其余的是 C 局部变量。这个地址是 C 指针，所以被调用者可以像 C# 的 `ref` 和 `out` 那样经它写入。
- 整数运算回绕；比较、除法和转换采用其指令本身的有无符号。无序的浮点比较（`clt.un`、`bge.un` 等）在遇到 NaN 时成立。
- 字符串字面量（`ldstr`）是其 UTF-16 码元加一个终止零的地址，即 `u"..."` 字面量：在这里，运行时的字符串对象就是它的字符。

对于 CIL 未规定的行为，C 像运行时一样取一种确定的做法：

- 移位量大于或等于操作数宽度时，按掩码到该宽度后的移位量移位。
- 不带检查地把超出整数范围的浮点数转换为整数时饱和，NaN 得到 0；窄于 32 位的结果先转换为 int32 再截断，与 .NET 9 及以后在所有平台上的转换一致。
- 局部变量都从零开始，无论方法是否要求清零。

异常：

- 除以零会调用 `throw_DivideByZeroException()`；`INT_MIN / -1` 和 `INT_MIN % -1`、溢出的带检查运算、超出范围的带检查转换会调用 `throw_OverflowException()`，与运行时抛出的异常一致。对没有任何类型会重写的方法使用 `callvirt`、访问字段、访问数组以及经地址读写时，都会先检查对象、数组或地址，若为空则调用 `throw_NullReferenceException()`。数组下标超出数组范围时调用 `throw_IndexOutOfRangeException()`，`newarr` 的长度为负时调用 `throw_OverflowException()`。`throw` 调用 `throw_exception(object)`。
- 这些辅助函数不会返回：它们被声明为 `noreturn`，所有路径都会抛出异常的方法也会被标为 `_Noreturn`。它们的定义由运行时提供。
- 把引用存入数组之前会先调用 `check_array_store(array, object)`：数组的元素类型不能接受该对象的类型时，它抛出 ArrayTypeMismatchException，否则返回。

由运行时提供的功能，在 C 中是按名字调用的函数：

- `Type__new(arguments)` 分配一个对象，并运行参数类型对应的构造函数。
- `Type__Method__nonvirtual(object, arguments)` 是其他程序集的实例方法本身：非虚调用（`call`，例如基类调用）调用的是它，而不是对象所属类型对它的重写。这适用于定义它的程序集表明其为虚方法且所在类型未密封的方法，以及其程序集不在引用目录中的方法；对没有类型能重写的方法的非虚调用，调用的是 `Type__Method`，即 callvirt 也调用的替身，因此若运行时的 `Type__Method` 会检查空对象，它也会检查 `call` 本不检查的空对象。
- 受约束的调用（`constrained. Type callvirt Method`）取一个值的地址：对引用类型，在该地址所存的对象上调用方法；对实现了该方法的值类型，以该地址为 `this` 调用其实现，本程序集的方法直接调用，其他程序集的类型调用 `Type__Method(address, arguments)`（`Enumerator__Dispose`）；对未实现该方法的值类型（例如枚举的 `GetHashCode`），在 `Type__box(address)` 上调用该方法，这只可能发生在由 System.Object、System.ValueType 或 System.Enum 定义的方法上：值类型看似未实现其他方法时，该调用会被拒绝。类型的方法取自定义它的程序集，因此其他程序集的值类型需要其引用。
- 用 `callvirt` 调用其他程序集的方法，调用的是对象所属类型中的该方法，并会先检查对象是否为空。
- `Type__Method__virtual(object, arguments)` 先检查对象是否为空，再调用对象所属类型为本程序集的虚方法 `Type::Method` 提供的方法。
- 对象的类型是 `Type`、派生自它或实现了它时，`Type__isinst(object)` 返回该对象，否则返回空。对象为空或 `isinst` 成立时，`Type__castclass(object)` 返回该对象，否则抛出 InvalidCastException。
- `Element__newarr(length)` 分配一个元素全为零的数组。
- `Type__box(address)` 生成一个对象，其中保存该地址处值的副本。`Type__unbox(object)` 返回对象所保存的值的地址：对象为空时抛出 NullReferenceException，对象不是该类型时抛出 InvalidCastException；`unbox.any` 再复制这个值。
- 委托写作 `Delegate__new(object, method)`，其中 method 是 `ldftn` 给出的地址，即该 C 函数的地址；调用委托写作 `Delegate__Invoke__virtual`。
- 本程序集的静态字段是 C 全局变量，初值取自其初始数据（`FieldRVA`），否则为零；其他程序集的静态字段声明为 `extern`。volatile 读取具有 acquire 语义，volatile 写入具有 release 语义。
- 类型的初始化器 `Type__cctor` 是一个独立的函数，由运行时在该类型的静态字段首次被使用之前运行；C 代码本身不会调用它。

每个方法的 `neverd.entry` 注释给出载体为它分配的地址：其 MethodDef 行号左移 32 位。

## 引用

其他程序集定义的类型由那个程序集描述：输入通过 TypeRef 指向它，TypeRef 只给出名字和所在的程序集。使用 `--reference` 时，引用所指的程序集按给出的顺序从这些目录中以 `Name.dll` 读取；每个类型都在定义它的程序集中查找，必要时经由转发项（ExportedType）——像 `System.Runtime` 这样的程序集会为已移到其他程序集的类型列出转发项。于是：

- 其他程序集的枚举就是其底层整数，无论它出现在签名、局部变量、字段还是数组中；其他程序集的值类型按那个程序集的声明排布。
- 其他程序集的类按那个程序集声明的顺序排布字段（包括私有字段），输入中派生自它的类再在其后排布自己的字段；对其他程序集的类的字段（MemberRef 的 `ldfld`），取这个布局给出的偏移。

程序集只按简单名称匹配，不检查版本和公钥，因此这些目录应存放输入运行时实际使用的程序集。引用程序集（带有 `ReferenceAssemblyAttribute`，例如 SDK 的 `packs/*.Ref` 目录中的程序集）只保留类型的公共成员：其中的枚举仍会读取，但不采用其中类的布局；这类类的字段，以及派生自这类类的类的字段，都会被略去。

不使用 `--reference` 时，其他程序集的枚举、其他程序集中类的字段，以及派生自这些类的类的字段都会被略去。

## 被略去的方法

降级无法读取的方法会从 C 中略去，程序集的其余部分照常反编译。`neverd cil` 在输出单元的开头列出每个被略去的方法，包括其名字、令牌和原因：

```c
/* neverd.not-decompiled: L__Same (L::Same, token 0x0600003D): CIL lowering: a generic method is not lowered yet */
```

## 限制

以下内容尚未降级；用到它们的方法会被略去并注明原因：

- 没有给出定义它们的引用时：其他程序集的枚举和值类型、其他程序集中类的字段，以及基类由其他程序集定义的类的字段（C 不知道基类的字段在哪里结束）。引用程序集中的值类型。泛型类实例的字段，以及显式布局、指定对齐或大小的类和值类型。
- 值类型的静态字段。
- 多维数组，以及引用元素的 `ldelema`（它要检查数组的确切类型）。
- 泛型方法和泛型类型自身的方法（它们不知道类型参数的具体类型），以及对泛型方法实例的虚调用。
- 异常处理：`try`、`catch`、`finally`、`fault` 和过滤器，以及 `leave` 和 `endfinally`。
- 对引用类型使用 `box` 和 `unbox.any`、`ldtoken`、`ldvirtftn`、`calli`、`localloc`、`cpblk`、`initblk`、`ckfinite`、`break`，以及可变参数和类型化引用相关的指令。
- 可变参数和非托管调用约定，以及值类型对该方法有多个实现的受约束调用。
- 只能在 32 位进程中运行的程序集（`32BITREQUIRED`）中的 native int：这类方法会被略去，而不是按 64 位计算。
- CIL 超过 512 KiB 的方法。

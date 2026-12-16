**Languages**: [English](cil.md) | [简体中文](zh-CN/cil.md)

# .NET (CLI) assembly decompilation

`neverd-cil` decompiles the methods of a CLI assembly (ECMA-335: a .NET
DLL or EXE) to C. They go through the same pipeline as native code: their
metadata and CIL are read, lowered to LowIR, then go through MedIR, HighIR
and HighC.

```sh
cmake --build build-release --target neverd-cil
build-release/bin/neverd-cil Library.dll -o Library.c
```

## Components

| Part | Owner | Role |
|---|---|---|
| Metadata reader | `lib/loader/CIL/CILMetadata.cpp` | Reads the CLI header, the metadata root and its streams, every table, the heaps and method bodies with their exception clauses |
| Signatures | `lib/loader/CIL/CILSignature.cpp` | Reads method, field, local and type signatures, and an enum's underlying type |
| Code reader | `lib/loader/CIL/CILCode.cpp` | Decodes a method's CIL: each instruction with its operand, the stack height before it and its branch targets |
| Names | `lib/loader/CIL/CILNames.cpp` | Names tokens, types and methods as C# spells them, and lists a method's CIL |
| Lowering | `lib/lift/CIL/CILLowering.cpp` | Gives each stack position its kind and lowers one method to LowIR |
| Recovery | `lib/pipeline/CILRecovery.cpp` | Builds the assembly's image, lowers each method, proves which never return and writes the C |

The readers fail clearly on a malformed assembly. The message says where the
problem is and why. Their limits are in `neverd/loader/Limits.h`.

## What the readers accept

- A PE image with a CLI header (data directory 14), its metadata root with
  an optimized (`#~`) or unoptimized (`#-`) table stream, the `#Strings`,
  `#US`, `#GUID` and `#Blob` heaps, and every table of ECMA-335 II.22.
- Tiny and fat method bodies and their small and fat exception clauses.
- Every CIL instruction and prefix, and the signatures of methods, fields,
  locals, type specifications and generic instantiations.

## What the lowering reads

- Integer and floating arithmetic on int32, int64, native int, float32 and
  float64: wrapping, checked (`.ovf`) and dividing.
- Shifts, bitwise operations, negation, comparisons and every branch,
  `switch` included.
- Every conversion, unchecked and checked.
- Arguments and locals, small integers and this assembly's enums included.
- Static fields, volatile accesses included.
- Calls of this assembly's methods and of other assemblies' methods by their
  signatures; `callvirt` of a method no type overrides; `newobj` of a class.
- `ldstr`, `ldnull`, `throw`, `sizeof` of a built-in type, `dup`, `pop`.

## How the C reads

Names:

- A method is `Type__Method`, without its namespace. A nested type follows
  its enclosing type (`Outer_Inner`), a generic type drops its arity
  (`List`), and `.ctor` and `.cctor` are `ctor` and `cctor`. An overload
  after the first adds its parameters' types (`Console__WriteLine_int`),
  then a number.
- A static field is `Type__field`. The allocation `newobj` makes with a
  constructor is `Type__new`.

Types and values:

- bool, char, int8 to int64 and their unsigned forms are `uint8_t`,
  `uint16_t` and the C integer of their width and sign. float32 and float64
  are `float` and `double`. An enum this assembly defines is its underlying
  integer. Object references are `void *`.
- A native integer and a pointer are 64 bits, as on a 64-bit runtime.
- A method's parameters are `a0`, `a1`, and so on, after `this` for an
  instance method.
- Integer operations wrap; comparisons, divisions and conversions take the
  signedness of their instruction. An unordered float comparison
  (`clt.un`, `bge.un` and the rest) holds for NaN.
- A string literal (`ldstr`) is the address of its UTF-16 code units and a
  terminating zero, a `u"..."` literal: here a runtime string object is its
  characters.

What CIL leaves unspecified the C fixes one way, as a runtime does:

- A shift by the operand's width or more shifts by the count masked to it.
- An unchecked conversion of a float out of an integer's range saturates,
  and NaN gives 0; a result narrower than 32 bits is converted through
  int32 and narrowed, as .NET 9 and later convert on every platform.
- Locals start zero, whether or not the method asks for it.

Exceptions:

- A division by zero calls `throw_DivideByZeroException()`, and
  `INT_MIN / -1` and `INT_MIN % -1`, a checked operation that overflows and
  a checked conversion out of range call `throw_OverflowException()`, as the
  runtime raises them. A `callvirt` of a method no type overrides checks its
  object first and calls `throw_NullReferenceException()` on null. `throw`
  calls `throw_exception(object)`.
- These helpers do not return: they are declared `noreturn`, and a method
  every path of which throws is `_Noreturn` too. Their definitions are the
  runtime's.

What the runtime provides is a function the C calls by name:

- `Type__new(arguments)` allocates an object and runs the constructor of
  those arguments' types.
- A call of another assembly's method by `callvirt` is that method as the
  object's type has it, which checks the object for null first.
- A static field of this assembly is a C global at its initial data
  (`FieldRVA`), else zero; another assembly's is declared `extern`. A
  volatile read acquires and a volatile write releases.
- A type's initializer, `Type__cctor`, is a function of its own, which the
  runtime runs before the type's static fields are first used; the C does
  not call it.

Each method's `neverd.entry` comment gives the address the carrier gave it:
its MethodDef row shifted left by 32.

## Methods left out

A method the lowering cannot read is left out of the C. The rest of the
assembly is still decompiled. `neverd-cil` names each method it leaves out
at the head of the unit, with its name, its token and the reason:

```c
/* neverd.not-decompiled: L__Read (L::Read, token 0x06000028): CIL lowering: method 40 at IL_0001: ldfld is not lowered yet */
```

## Limitations

These are not lowered yet; a method that uses one is left out and named:

- Instance fields (`ldfld`, `stfld`, `ldflda`).
- Value types other than built-in ones and this assembly's enums: a struct
  as a parameter, local or result, another assembly's enum (its underlying
  type is that assembly's to state), addresses of locals and arguments, and
  loads and stores through pointers.
- Arrays (`newarr`, `ldlen`, `ldelem`, `stelem`, `ldelema`).
- Generic methods, generic type parameters and generic method instances.
- Exception handling: `try`, `catch`, `finally`, `fault` and filters, and
  `leave` and `endfinally`.
- Type tests and conversions (`isinst`, `castclass`, `box`, `unbox`),
  `ldtoken`, delegates and function pointers (`ldftn`, `ldvirtftn`,
  `calli`), `localloc`, `cpblk`, `initblk`, `ckfinite`, `break` and the
  vararg and typed-reference instructions.
- A virtual call of a method a derived type may override, a call of another
  assembly's instance method as itself (a base call), and vararg and
  unmanaged calling conventions.
- A native integer of an assembly that runs only in a 32-bit process
  (`32BITREQUIRED`): such a method is left out rather than computed with 64
  bits.
- A method of more than 512 KiB of CIL.

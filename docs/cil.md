**Languages**: [English](cil.md) | [简体中文](zh-CN/cil.md)

# .NET (CLI) assembly decompilation

`neverd cil` decompiles the methods of a CLI assembly (ECMA-335: a .NET
DLL or EXE) to C. They go through the same pipeline as native code: their
metadata and CIL are read, lowered to LowIR, then go through MedIR, HighIR
and HighC.

Dropping a managed DLL or EXE into the [workbench](gui.md) opens the
method list, CIL instructions and recovered C side by side. The document
reader `neverd_vm_document_json_v1` with format `"cil"` uses MethodDef
tokens as function IDs. PCs are relative to the method body, not image
addresses. It neither runs code nor searches for other assemblies. Release
the report with `neverd_free_string`.

```sh
python3 scripts/build.py build-release --target neverd
build-release/bin/neverd cil Library.dll --json
build-release/bin/neverd cil Library.dll -o Library.c
build-release/bin/neverd cil Library.dll --reference bin/Release/net10.0 \
    --reference /usr/share/dotnet/shared/Microsoft.NETCore.App/10.0.0 \
    -o Library.c
```

`--json` emits the session-free `neverd_cil_recover_json_v1(path, options)`
report. Pass `NULL` or `{"references":["dir1","dir2"]}` for options. On
success, `source` is generated C and `methods` lists `name`, `full_name`,
`token`, `entry` and `has_body` in metadata row order. A method without a body
is distinct from an omitted body with a `refusal`. Check for refusals even
on exit 0. C callers release the report with `neverd_free_string`.

`--reference DIR` (repeatable) names a directory of the assemblies the
input references, each as `Name.dll`: they say what another assembly's
enums and classes are (see [References](#references)).

## Components

| Part | Owner | Role |
|---|---|---|
| Metadata reader | `lib/loader/CIL/CILMetadata.cpp` | Reads the CLI header, the metadata root and its streams, every table, the heaps and method bodies with their exception clauses |
| Signatures | `lib/loader/CIL/CILSignature.cpp` | Reads method, field, local and type signatures, and an enum's underlying type |
| References | `lib/loader/CIL/CILReferences.cpp` | Finds the type a reference names in the assemblies the caller gives, through their forwarders |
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
- Arguments and locals, small integers and enums included, and their
  addresses (`ldarga`, `ldloca`), which a call can write through
  (`ref` and `out` arguments).
- Static fields, and the instance fields of classes (`ldfld`, `stfld`,
  `ldflda`), volatile accesses included: this assembly's, and another's
  where the references say its layout.
- Calls of this assembly's methods and of other assemblies' methods by their
  signatures, those of a generic type's instance with its arguments in
  place of the type's parameters, and of a generic method's instance with
  its own; virtual calls; `newobj` of a class or of a value type.
- Value types (structs) of this assembly, of another where the references
  define them, and generic value types' instances (`Nullable<int>`): as
  locals, arguments, results, fields of classes and of other value types,
  array elements and values on the stack, and `initobj`, `ldobj`, `stobj`,
  `cpobj` and `sizeof` of one or of a built-in type. `box`, `unbox` and
  `unbox.any` of a value type or a built-in one.
- Type tests (`isinst`, `castclass`) and method addresses (`ldftn`), which
  make delegates.
- One-dimensional arrays of built-in types, enums, value types and
  references (`newarr`, `ldlen`, `ldelem`, `stelem`, and `ldelema` of an
  element that is not a reference), and loads and stores through an address
  (`ldind`, `stind`).
- `ldstr`, `ldnull`, `throw`, `dup`, `pop`.

## How the C reads

Names:

- A method is `Type__Method`, without its namespace. A nested type follows
  its enclosing type (`Outer_Inner`), a generic type drops its arity
  (`List`), and `.ctor` and `.cctor` are `ctor` and `cctor`. An overload
  after the first adds its parameters' types (`Console__WriteLine_int`),
  then a number.
- A static field is `Type__field`. The allocation `newobj` makes with a
  constructor is `Type__new`.
- The dispatch of a virtual call is `Type__Method__virtual`, the type tests
  are `Type__isinst` and `Type__castclass`, and the allocation of an array
  is its element type's `Int32__newarr`; an array of arrays is
  `Int32_array__newarr`. A box is `Type__box` and an unbox `Type__unbox`.
- A generic type's instance is named with its arguments:
  `Nullable_Int32__get_HasValue`, `List_String__Add`; so is a generic
  method's instance, a function of its own the C calls by name and does
  not define (`L__Same_Int32`, `Array__Empty_String`).

Types and values:

- bool, char, int8 to int64 and their unsigned forms are `uint8_t`,
  `uint16_t` and the C integer of their width and sign. float32 and float64
  are `float` and `double`. An enum is its underlying integer: one of
  another assembly where the references define it. Object references are
  `void *`.
- A native integer and a pointer are 64 bits, as on a 64-bit runtime.
- An object reference is the address of the object's first field. A class
  of this assembly lays out its base class's fields, then its own in the
  order the assembly declares them, each at its natural alignment; what the
  runtime keeps of the object, its type among it, is before that address.
- An array reference is the address of its length, a 64-bit integer, and
  its elements follow, each as wide as its type.
- A method's parameters are `a0`, `a1`, and so on, after `this` for an
  instance method.
- A value type's value lives in the method's frame: each local of one has
  its slot, and so does each instruction that makes one (a load, a call's
  result, `newobj`, `dup`), as wide as the type. A value type's fields lie
  in their order, each at the next offset its alignment divides; a generic
  value type's instance lays out its arguments' types where its fields
  name its parameters. A value type's argument is passed as the address of
  the caller's copy of the value (`void *`), which the callee reads and
  writes as its own; a value type's result is written to the caller's
  storage, whose address comes first, before `this` (`void
  Vt__Make(void *result, int32_t a0)`). `newobj` of a value type zeroes its
  slot and calls the constructor with its address as `this`.
- A local or an argument whose address the method takes lives in the
  method's frame for the whole call, where the address points; the others
  are C locals. The address is a C pointer, so a callee writes through it as
  C# `ref` and `out` do.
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
  runtime raises them. A `callvirt` of a method no type overrides, a field
  access, an array access and a load or store through an address check
  their object, array or address first and call
  `throw_NullReferenceException()` on null. An array index outside the array
  calls `throw_IndexOutOfRangeException()`, and a negative length for
  `newarr` calls `throw_OverflowException()`. `throw` calls
  `throw_exception(object)`.
- These helpers do not return: they are declared `noreturn`, and a method
  every path of which throws is `_Noreturn` too. Their definitions are the
  runtime's.
- A reference stored to an array first calls `check_array_store(array,
  object)`, which raises ArrayTypeMismatchException when the array's
  element type does not take the object's type, and returns otherwise.

What the runtime provides is a function the C calls by name:

- `Type__new(arguments)` allocates an object and runs the constructor of
  those arguments' types.
- `Type__Method__nonvirtual(object, arguments)` is another assembly's
  instance method itself, which a non-virtual call (`call`, as a base call
  makes) calls rather than the object's type's override of it: a method
  the assembly that defines it says is virtual, in a type that is not
  sealed, or one whose assembly is not among the references. A non-virtual
  call of a method no type overrides calls `Type__Method`, the stand-in
  callvirt calls too, so a runtime's `Type__Method` that checks for a
  null object checks one `call` would not.
- A constrained call (`constrained. Type callvirt Method`) takes the
  address of a value: of a reference type, it calls the method on the
  object the address holds; of a value type that implements the method,
  it calls that implementation with the address as `this`, this
  assembly's method or `Type__Method(address, arguments)` for another
  assembly's type (`Enumerator__Dispose`); of one that does not, such as
  an enum's `GetHashCode`, it calls the method on `Type__box(address)`,
  which only a method System.Object, System.ValueType or System.Enum
  defines can be: a value type that seems not to implement another is
  refused. The type's methods come from the assembly that defines it, so
  another assembly's value type needs its references.
- A call of another assembly's method by `callvirt` is that method as the
  object's type has it, which checks the object for null first.
- `Type__Method__virtual(object, arguments)` calls the method the object's
  type has for this assembly's virtual `Type::Method`, after checking the
  object for null.
- `Type__isinst(object)` gives the object when its type is `Type`, derives
  from it or implements it, else null. `Type__castclass(object)` gives the object
  when it is null or `isinst` holds, and raises InvalidCastException
  otherwise.
- `Element__newarr(length)` allocates an array of zeroed elements.
- `Type__box(address)` makes an object holding a copy of the value at the
  address. `Type__unbox(object)` gives the address of the value the object
  holds, after raising NullReferenceException for null and
  InvalidCastException for an object not of the type; `unbox.any` copies
  that value.
- A delegate is `Delegate__new(object, method)` with the address `ldftn`
  gives, which is the C function's; calling it is
  `Delegate__Invoke__virtual`.
- A static field of this assembly is a C global at its initial data
  (`FieldRVA`), else zero; another assembly's is declared `extern`. A
  volatile read acquires and a volatile write releases.
- A type's initializer, `Type__cctor`, is a function of its own, which the
  runtime runs before the type's static fields are first used; the C does
  not call it.

Each method's `neverd.entry` comment gives the address the carrier gave it:
its MethodDef row shifted left by 32.

## References

A type another assembly defines is that assembly's to describe: the input
names it by a TypeRef, which says only its name and the assembly. With
`--reference`, the assemblies the references name are read from those
directories as `Name.dll`, in the order given, and each type is found where
its assembly defines it, through the forwarders (ExportedType) an assembly
such as `System.Runtime` lists for the types another one now holds. Then:

- Another assembly's enum is its underlying integer, in a signature, a
  local, a field or an array, and its value type is laid out as that
  assembly declares it.
- Another assembly's class lays out its fields as that assembly declares
  them, its private ones included, and a class of the input derived from it
  lays out its own after them; a field of another assembly's class
  (`ldfld` of a MemberRef) is at the offset that layout gives it.

An assembly is matched by its simple name alone: its version and public key
are not checked, so the directories should hold the assemblies the input
runs with. A reference assembly (one with `ReferenceAssemblyAttribute`, as
the SDK's `packs/*.Ref` directories hold) keeps its types' public members
only. Its enums are still read, but its classes' layouts are not: a field
of one, and the fields of a class derived from one, are left out.

Without `--reference`, another assembly's enum and the fields of its classes
are left out, and so are the fields of a class derived from one.

## Methods left out

A method the lowering cannot read is left out of the C. The rest of the
assembly is still decompiled. `neverd cil` names each method it leaves out
at the head of the unit, with its name, its token and the reason:

```c
/* neverd.not-decompiled: L__Same (L::Same, token 0x0600003D): CIL lowering: a generic method is not lowered yet */
```

## Limitations

These are not lowered yet; a method that uses one is left out and named:

- Without the references that define them: another assembly's enums and
  value types, the fields of its classes, and those of a class whose base
  class it defines (the C does not know where the base's fields end). A
  reference assembly's value types. The fields of a generic class's
  instance, and a class or value type with an explicit layout, packing or
  size.
- Static fields of a value type.
- Arrays of more than one dimension, and `ldelema` of a reference's
  element, which checks the array's exact type.
- Generic methods and the methods of generic types themselves, whose
  parameters' types they do not know, and a virtual call of a generic
  method's instance.
- Exception handling: `try`, `catch`, `finally`, `fault` and filters, and
  `leave` and `endfinally`.
- `box` and `unbox.any` of a reference type, `ldtoken`, `ldvirtftn`, `calli`,
  `localloc`, `cpblk`, `initblk`, `ckfinite`, `break` and the vararg and
  typed-reference instructions.
- Vararg and unmanaged calling conventions, and a constrained call whose
  value type implements the method more than once.
- A native integer of an assembly that runs only in a 32-bit process
  (`32BITREQUIRED`): such a method is left out rather than computed with 64
  bits.
- A method of more than 512 KiB of CIL.

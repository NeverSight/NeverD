# CIL fixture

`Methods.dll` is the class library `Methods.cs` builds: each method one rule
of CIL that C's own operators would get wrong without care (wrapping and
checked arithmetic, division, saturating and checked conversions, unordered
float comparisons, a switch, static and instance fields, an enum, objects,
virtual calls, type tests, a delegate, arrays, throws, locals and
arguments whose address a call takes, a value type's values and their
boxes, a call of a generic method's instance, narrow arguments, a
constrained call), and two methods the lowering does not read yet (an
exception handler and a generic method).
`NeverDCILMetadataTests` read it; `NeverDCILRecoveryTests` decompile it,
compile the C and compare each call's result with the value the .NET
runtime gives, which the test lists.

Rebuild it with the .NET 10 SDK (10.0.405 built the checked-in file) from
this directory:

```sh
dotnet build Methods.csproj -c Release -o out
```

The build is deterministic and writes no debug information, so the same SDK
gives the same bytes:

```text
sha256 6b66605b1ff6eb90481df9395bd34167e962911ad4ae63d4e664d3c63119182f  Methods.dll
```

When `Methods.cs` changes, rebuild `Methods.dll`, update the hash here, and
take the expected values in `unittests/lift/cil/CILRecoveryTests.cpp` from
running the methods on .NET 10.

## references

`references/` holds code that uses another assembly's types, built as the
framework's own is: `Uses.dll` was compiled against a `Facade` that defined
the types, as a reference assembly does, and `Facade.dll` is the one that
runs, whose forwarders (ExportedType rows) name `Core.dll`, which defines
them. `ref/Facade.dll` is the reference assembly the compiler made of the
first `Facade`, which keeps no private fields. `NeverDCILRecoveryTests`
decompile `Uses.dll` with each directory as the references and without
any, and compare the C's results with .NET 10's.

Rebuild them with `src/build.sh` from `src/`, with `dotnet` on the path.
The same SDK gives the same bytes:

```text
sha256 3f76f973d6ca7e9d73d78d7a696eac7ea223a836eaaf5b46aa28abe5d17489cb  Uses.dll
sha256 8f3eba29b56ef334251f7b438b69f3f4654b75fb2f38314aa11a8492fc9e6af9  Facade.dll
sha256 d0e55bc0d076cb81d8a5605993c0aa7bc2ff6450282b3abc5addddb6f0bace9b  Core.dll
sha256 739463a9d6ff809d88050dd6520733e84ead2d53d344ad92e450ac0c8c151544  ref/Facade.dll
```

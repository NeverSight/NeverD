# CIL fixture

`Methods.dll` is the class library `Methods.cs` builds: each method one rule
of CIL that C's own operators would get wrong without care (wrapping and
checked arithmetic, division, saturating and checked conversions, unordered
float comparisons, a switch, static and instance fields, an enum, objects,
virtual calls, type tests, a delegate, arrays, throws, locals and
arguments whose address a call takes, a value type's values and their
boxes), and two methods
the lowering does not read yet (an exception handler and a generic method).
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
sha256 86fc5ff2489be92bf011eb81ab68f7afef0f5cac0e64f03b76f2907a528a9e5d  Methods.dll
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
sha256 e765075f4551c6264ab0a8418c94b780076fe9690c1161e689b20026b6380f1d  Uses.dll
sha256 8f3eba29b56ef334251f7b438b69f3f4654b75fb2f38314aa11a8492fc9e6af9  Facade.dll
sha256 155aef895f128ec83c094b37eaf0aad0ba35409cdc868d4f40f090b43bd0923e  Core.dll
sha256 287036ad7e285eefc78831a487e34f2d768bd6c018aa544ff6dd7157b4c88464  ref/Facade.dll
```

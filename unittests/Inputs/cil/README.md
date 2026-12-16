# CIL fixture

`Methods.dll` is the class library `Methods.cs` builds: each method one rule
of CIL that C's own operators would get wrong without care (wrapping and
checked arithmetic, division, saturating and checked conversions, unordered
float comparisons, a switch, static and instance fields, an enum, objects,
virtual calls, type tests, a delegate, arrays, throws, and locals and
arguments whose address a call takes), and two methods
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
sha256 bb50a64f30b153d2314cba4f82f39c1436f0660495cf64e5a0ab4260be190c0f  Methods.dll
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
sha256 d9f73bc93d5ee3ef8f83454d1efeded65645309e60688d5bd648915b74e4bcef  Uses.dll
sha256 7c3b7f7eac1df7479b8fba1aff0320878502d582b0c8aa41e511f5ba80194f49  Facade.dll
sha256 90a52606101dac65b7ec14783ad9acd940eb6768a25eed4e6c237406d16406aa  Core.dll
sha256 345f2dfb5fe50109f96b56e46fb0dd10bfa0babca740384c5817e23205d35a7a  ref/Facade.dll
```

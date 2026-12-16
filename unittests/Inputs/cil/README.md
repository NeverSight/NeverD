# CIL fixture

`Methods.dll` is the class library `Methods.cs` builds: each method one rule
of CIL that C's own operators would get wrong without care (wrapping and
checked arithmetic, division, saturating and checked conversions, unordered
float comparisons, a switch, static fields, an enum, objects and throws),
and two methods the lowering does not read yet (an exception handler and an
instance field). `NeverDCILMetadataTests` read it; `NeverDCILRecoveryTests`
decompile it, compile the C and compare each call's result with the value
the .NET runtime gives, which the test lists.

Rebuild it with the .NET 10 SDK (10.0.405 built the checked-in file) from
this directory:

```sh
dotnet build Methods.csproj -c Release -o out
```

The build is deterministic and writes no debug information, so the same SDK
gives the same bytes:

```text
sha256 bca607618d9c08048ae4f2e7c595d8d898a08a4ddf359fd99bcee96ae91ab312  Methods.dll
```

When `Methods.cs` changes, rebuild `Methods.dll`, update the hash here, and
take the expected values in `unittests/lift/cil/CILRecoveryTests.cpp` from
running the methods on .NET 10.

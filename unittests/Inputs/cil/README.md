# CIL fixture

`Methods.dll` is the class library `Methods.cs` builds: each method one rule
of CIL that C's own operators would get wrong without care (wrapping and
checked arithmetic, division, saturating and checked conversions, unordered
float comparisons, a switch, static and instance fields, an enum, objects,
virtual calls, type tests, a delegate, arrays and throws), and two methods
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
sha256 83037b3618d4f42c41ad3273f309e7eb3c98fbf746a0a5830bd931d6acc2ddbe  Methods.dll
```

When `Methods.cs` changes, rebuild `Methods.dll`, update the hash here, and
take the expected values in `unittests/lift/cil/CILRecoveryTests.cpp` from
running the methods on .NET 10.

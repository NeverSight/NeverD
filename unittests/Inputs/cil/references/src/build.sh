#!/bin/sh
# Build the reference fixture with the .NET 10 SDK, from this directory:
# Uses against the Facade that defines the types, then the Facade that
# forwards them to Core. Writes ../Uses.dll, ../Core.dll, ../Facade.dll
# (the forwarders) and ../ref/Facade.dll (the reference assembly).
set -e
out=$(mktemp -d)
dotnet build Uses/Uses.csproj -c Release -o "$out/uses"
mkdir -p ../ref
cp "$out/uses/Uses.dll" ..
cp Facade/obj/Release/net10.0/ref/Facade.dll ../ref/Facade.dll
rm -rf Facade/obj Facade/bin
dotnet build Facade/Facade.csproj -c Release -p:DefineConstants=FORWARDING \
  -o "$out/facade"
cp "$out/facade/Facade.dll" "$out/facade/Core.dll" ..
rm -rf "$out" Core/bin Core/obj Facade/bin Facade/obj Uses/bin Uses/obj

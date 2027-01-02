**Sprachen**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← Dokumentationsindex](README.md)

# NeverD-Architektur

Dieser Leitfaden beschreibt den Code, den NeverD selbst besitzt: wie ein Binary durch die Engine läuft, welche Komponente welche Entscheidung trifft und wo eine Änderung hingehört. LLVM, Capstone und Unicorn behalten ihre eigene Architektur. Detaillierte Verträge für einzelne Instruktionen, Formate und Backends stehen in den [Architekturdetails](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Inhalt

- [Systemgrenze](#system-boundary)
- [IR-Darstellungen und Routen](#ir-representations-and-routes)
- [Komponentenkarte](#component-map)
- [Strikter Lifting-Vertrag](#strict-lifting-contract)
- [Format- und ISA-Zuständigkeit](#format-and-isa-ownership)
- [Unterstützung und Testtiefe](#support-and-test-depth)
- [Wo Änderungen vornehmen](#where-to-edit)
- [Verzeichnislayout](#directory-layout)
- [Quell- und Objektersatz](#source-and-object-replacement)
- [CPU-Ausführung](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## Systemgrenze

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

Jeder Client erreicht die Engine über die öffentliche C-API in `include/neverd/sdk/NeverDCAPI.h`. Die CLI in `tools/neverd` parst Befehle und erzeugt eine `neverd_session_t`. Der Engine-Zustand liegt in `lib/sdk/capi/SessionImpl.h`. `neverd_session_load` wählt einen Loader und baut ein `BinaryImage`; IR-Operationen führen `lib/pipeline/Pipeline.cpp` bei Bedarf aus. Das Programm `neverd` linkt `neverd_shared`, das die Komponentenarchive und deren LLVM- und Capstone-Abhängigkeiten privat hält.

Die Qt-Workbench sendet Projektänderungen und die Navigation an einen `neverd-worker` und liest Quelle, IR und Graphen in bis zu zwei kurzlebigen Nur-Lese-Workern. Alle Worker nutzen dieselbe C-API, daher bringt die Aufteilung keine eigene Engine-Semantik mit. Siehe die [Desktop-Workbench](gui.md).

Die Richtlinie zur Build-Zeit liegt an der Grenze des ausführbaren Programms:

- `cmake/NeverDMimalloc.cmake` wählt den Prozessallokator. `libneverd`, Plugins und Komponentenarchive nutzen den Allokator des Hosts; Anwendungen, die das SDK einbetten, behalten ihren eigenen.
- `cmake/NeverDPerformance.cmake` ist für die Beschleunigungsanbieter zuständig. Komponenten erreichen den gemeinsamen oneTBB-Scheduler über `neverd_task_scheduler`.
- `cmake/NeverDForks.cmake` löst NeverSight-Abhängigkeitsbranches vor jedem Build über `scripts/build.py` auf und friert einen Quell-Snapshot für die Kompilierung ein.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## IR-Darstellungen und Routen

| Stufe | Zweck | Zuständig |
|-------|---------|-------|
| **LowIR** | Architekturneutrale `NdOp`-Operationen, Basisblöcke, CFG und Sprungtabellen | `lib/ir/low` |
| **MedIR** | Typen, Aufrufkonventionen, Speicher- und Stackmodell, Flags und SSA-ähnlicher Datenfluss | `lib/ir/med` |
| **HighIR** | Strukturierte Ausdrücke und Kontrollfluss für lesbares C | `lib/ir/high` |
| **LLVM IR** | Optimierung, LLVM-abgeleitetes C, Codegenerierung und Binary-Rewriting | `lib/backend/llvm` |

`LowIR -> MedIR` ist gemeinsam. Danach hängt die Route vom Befehl ab:

- Die Standard-Dekompilierung nutzt `MedIR -> HighIR -> C`; ausgegeben wird sie von `lib/backend/c/HighC`.
- `lift`, `decompile --llvm` und `patch` nutzen `MedIR -> LLVM IR` und überspringen HighIR. `lib/backend/c/LLVMC` gibt C aus LLVM IR aus.
- `neverd fast-decompile` ist eine eigene Route in `lib/fast`. Sie nutzt Loader, Decoder und Lifter erneut, baut aber weder MedIR noch HighIR. Ihre Ausgabe dient nur zum Lesen.
- Die experimentelle Stufe [Interpreter-Quellwiederherstellung](interpreter-recovery.md) spezialisiert strikt geliftetes LowIR vor MedIR. Ihre Evidenz bleibt von nativen Instruktionen und Patch-Zertifikaten getrennt.

Eine Übersetzungssuche kann eine übergebene Zeichenkette als Format eines variadischen Aufrufs weiterreichen. Bei der Rekonstruktion der Quellparameter erhält diese Zeichenkette die Nachrichtenrolle der importierten Funktion. Ein eigener Typ für das Ersetzungsargument wird nur an der passenden Aufrufstelle abgeleitet, wenn die direkten Aufrufer übereinstimmende schreibgeschützte Formate liefern und keine widersprüchliche Nutzung vorliegt. Wird ein Wert vorübergehend in einem privaten Stack-Slot abgelegt, werden seine Verwendungen dem ursprünglichen Parameter zugeordnet, nicht aber das Eigentum am Speicher. Diese Beobachtungen bestätigen weder die native ABI noch ändern sie die variadische Deklaration.

Wenn der Aufrufer das niederwertige Byte möglicherweise nicht erweitert hat, behält HighIR am Funktionseingang normalerweise den durch die Ganzzahlpromotion entstandenen Typ bei. Bei einer nicht exportierten x86-64-ELF-Funktion lässt sich der Quelltyp des Parameters präzisieren, wenn der Gleichheitstest nur dieses Byte erfasst und direkte Aufrufe unterschiedliche, auf dieselbe Weise erweiterte Argumente übergeben. Eine lokale Bytevariable kann auch das Ergebnis eines mit Vorzeichen oder Nullen erweiterten Ladevorgangs widerspiegeln. Nur nach vollständiger Prüfung der Lebendigkeit darf ein Vergleich stattdessen die breitere lokale Variable lesen. Der ursprüngliche Speicherzugriff bleibt erhalten, ein weiterer kommt nicht hinzu.

`PipelineOptions::allowsAnalysisRecovery` trennt die Wiederherstellung für die Anzeige von der Binary-Ausgabe. Anzeigerouten dürfen vorläufige Körper behalten, die LowIR, MedIR und HighIR mit `AnalysisOnly` markieren. Patching, LLVM-Lifting und Interpreter-Spezialisierung bleiben strikt; eine erfolgreiche Anzeige qualifiziert eine Funktion daher weder für Patching noch für native Ausnahmebehandlung.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## Komponentenkarte

Jede Komponente ist ein statisches Archiv, das `add_neverd_component_library` erzeugt. Öffentliche Header spiegeln diese Verzeichnisse unter `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### Kernpipeline

| Verzeichnis | Zuständigkeit |
|-----------|----------------|
| `lib/loader` | Formaterkennung, Laden von PE/COFF, ELF und Mach-O, `BinaryImage` und Funktionserkennung |
| `lib/decode` | Capstone- und natives Decoding, Dispatch an Lifter |
| `lib/lift` | Handgeschriebene Instruktionssemantik für jede ISA |
| `lib/ir` | Gemeinsame Typen, LowIR, MedIR, HighIR und Intrinsics |
| `lib/pipeline` | Funktionserkennung und Orchestrierung jeder IR-Route |
| `lib/backend/c` | HighC- und LLVMC-Rendering sowie C++-, Rust- und Go-Schreibweisen |
| `lib/backend/llvm` | Absenkung von MedIR nach LLVM |
| `lib/backend/codegen` | Codegenerierung, PE/ELF/Mach-O-Patching und In-Place-Rewriting |
| `lib/pass` | LLVM-IR-Transformation, Vereinfachung und Obfuskationspässe |
| `lib/fast` | Wertmodell und Printer der schnellen Dekompilierung |
| `lib/sdk` | Öffentliche C-ABI, Sitzungen, Abfragen, Persistenz und Plugins; fasst die Engine in `libneverd` zusammen |
| `lib/support` | Gemeinsame Helfer und SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### Typen, Symbole und Bibliotheken

| Verzeichnis | Zuständigkeit |
|-----------|----------------|
| `lib/debug` | DWARF-, PDB- und Linker-Map-Debug-Informationen |
| `lib/types` | Lokale Typbibliothek, PDB-Typimport und Typdarstellung |
| `lib/sigs` | Signaturparsing, Datenbanken und Matching |
| `lib/libc` | Aufrufmodelle für Routinen der C-Bibliothek |

Siehe die [Grenze der lokalen Typen](../architecture-details.md#local-types-boundary), die [Microsoft-Windows-Typbibliotheken](../microsoft-windows-types.md) und die [reproduzierbaren Typbibliotheksdaten](../type-generation-reproducibility.md).

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### Analyse und Beweise

| Verzeichnis | Zuständigkeit |
|-----------|----------------|
| `lib/analysis/core` | Gemeinsame Analyse, endliche Domänen und Beweisorchestrierung |
| `lib/analysis/llvm` | LLVM-Import, Skalaräquivalenz und Schleifenwiederherstellung |
| `lib/analysis/arch` | ISA-spezifische Wiederherstellungsadapter; native Interpreter-Wiederherstellung gibt es nur für x64 |
| `lib/analysis/bytecode` | Validierung und Absenkung externen Bytecodes, einschließlich JVM, Lua und Python |
| `lib/symbolic` | Symbolische Ausführung, begrenzte Pfadexploration und MBA-Vereinfachung |
| `lib/solver` | Bitvektor-Kodierung und SAT-Lösung, einschließlich des optionalen Z3-Backends |
| `lib/concolic` | Concolic-Branch-Flips mit Replay |
| `lib/safety` | Prüfung der Heap-Lebensdauer und Suche nach Kopierüberläufen |
| `lib/diff` | Struktureller Binary-Vergleich |

Ein nicht schlüssiges Solver-Ergebnis berechtigt nie zu einem Rewrite. Siehe [Bitvektor-Beweisbackends](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### Ausführung und weitere Eingaben

| Verzeichnis | Zuständigkeit |
|-----------|----------------|
| `lib/emulation` | Optionale CPU-Ausführung und Gast-OS-Modelle |
| `lib/translate` | Experimentelle Übersetzung von x86-64 nach AArch64 |
| `lib/modules` | Vom Aufrufer deklarierte Laufzeitmodule |
| `lib/unpack` | Wiederherstellung gepackter Executables |
| `lib/patch` | Interaktive Byte-Patches, Assemblierung und Export |
| `lib/evm` | EVM-Analyse und Emission |
| `lib/sbf` | Solana-SBF-Analyse und Emission |
| `lib/dalvik` | Gemeinsames DEX-Decoding und begrenzte Ausführung |
| `lib/model` | Offline-Modellscan |
| `lib/web` | Offline-Analyse von Web-Artefakten |
| `lib/plugin` | Prozess-Plugin-Host |
| `lib/tools` | Tool-Aufrufe oberhalb des Plugin-Hosts |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## Strikter Lifting-Vertrag

Decoder und Lifter starten im strikten Modus. Lässt sich eine Instruktion decodieren, fehlt aber der Lifter, wirft der Lifter `UnliftedInstruction` mit Adresse, Mnemonic und Operanden. Eine solche Instruktion darf weder übersprungen noch erraten oder durch ein `NOP` ersetzt werden; die Ausnahme darf auch nicht nur gefangen werden, um weiterzulaufen. Unzulässige Kodierungen scheitern beim Decoding auch bei abgeschaltetem striktem Lifting.

Zur Inspektion halten `decompile --func` und die Workbench eine partielle C-Ansicht um eine abgelehnte Instruktion und markieren deren Adresse. Eine unbekannte Länge stoppt nur diesen Pfad. Diese Ansicht ist nicht rekompilierbar; `--check-all`, die Ausgabe der gesamten Einheit und natives Lifting melden die Ablehnung weiterhin.

Die Aufnahme einer Funktion erfordert decodierte Instruktions- und Kontrollflussevidenz. Fehlende Unwind-Metadaten schließen einen Einstieg nicht aus, und die Aufnahme von Code gewährt keine Befugnis, Ausnahmen umzuschreiben.

So beheben Sie eine Ablehnung:

1. Reproduzieren Sie sie mit der kleinsten Fixture für diese Architektur.
2. Ergänzen Sie die Semantik in `lib/lift/<ISA>`.
3. Prüfen Sie die LowIR-Form in `unittests/lift`.
4. Ergänzen Sie einen Unicorn-Roundtrip in `unittests/semantic`, wenn die Instruktion beobachtbares Verhalten hat.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## Format- und ISA-Zuständigkeit

Laden und Rewriting liegen getrennt:

| Format | Laden und Eingabe-Relokationen | Patching und Ausgabe-Relokationen |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

Lifter liegen in `lib/lift/<ISA>` für X86, AArch64, ARM, MIPS, RISCV, PowerPC, SPARC, Xtensa, AVR, M68K und SPU; die Deklarationen stehen in `include/neverd/lift`. Zielspezifische LLVM-Emission liegt in `lib/backend/llvm/<ISA>`, die Codegenerierung in `lib/backend/codegen/<ISA>`.

Neue zielspezifische Regeln für gemeinsame Pässe gehören in Tabellen je Ziel, nicht in Inline-Architekturprüfungen:

- ISA-Fakten sind `TargetRegInfo`-Traits in `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- Aufrufkonventionsregeln sind `CallArgumentConvention`-Einträge in `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp` und werden in `MedCallConvention.cpp` registriert.
- Funktionen, die nie zurückkehren, sind je Laufzeit unter `include/neverd/libc` aufgeführt.

Andere Ziele haben eigene Leitfäden: [MIPS-Analyse](mips.md), [RISC-V- und PowerPC-ELF-Analyse](riscv-powerpc.md), [SPARC](../sparc.md), [Xtensa](../xtensa.md), [AVR](../avr.md), [Game Boy Advance](../game-boy-advance.md), [16-Bit-NE](../ne.md), [EVM-Dekompilierung](evm.md) und [Solana-SBF-Dekompilierung](sbf.md). Verwaltete und Bytecode-Eingaben haben ebenfalls eigene Leitfäden: [Java-Artefakte wiederherstellen](jvm-recovery.md), [Python-Artefakte wiederherstellen](python-recovery.md), [Lua-Quelltextwiederherstellung](lua-recovery.md), [WebAssembly](../wasm.md) und [.NET-Assemblys](../cil.md). Die Verträge für Motorola 68000 sowie die übrigen Instruktionsregeln stehen in den [Architekturdetails](architecture-details.md#motorola-68000). Siehe auch [Cell SPU](architecture-details.md#cell-spu). Nutzerseitige Erklärungen zu Instruktionen und IR-Operationen stehen in der [Instruktionsreferenz](../instruction-reference.md) und der [IR-Referenz](../ir-reference.md). Siehe die [x87-Semantikverträge](../x87-semantics.md) für die Zuständigkeit der Abfragen und die aktuellen Grenzen.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## Unterstützung und Testtiefe

Jede Zelle der README-Unterstützungsmatrix ist implementiert, aber keine Zelle deckt jeden Opcode, jeden ABI-Randfall oder jede Toolchain erschöpfend ab. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` deckt das Rewrite-Backend für alle 12 Zellen ab. Die Integrationstiefe variiert:

| Format | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | Gelinkte Fixture | Backend-Raster | Gelinkte Fixture | Gelinkte Thumb-Fixture |
| ELF | Gelinkte Fixture + Roundtrip | Objektpipeline + Roundtrip | Gelinkte Fixture + Roundtrip | Gelinkte Fixture + Roundtrip |
| Mach-O | Gelinkte Fixture\* | PIC/no-PIC-Objektpipeline\* | Gelinkte Fixture\* | Backend-Raster |

- **Gelinkte Fixture**: ein gelinktes Executable durchläuft Loader, Pipeline und Patching.
- **Objektpipeline**: ein relokierbares Objekt durchläuft Laden, jede IR-Stufe und die Dekompilierung, ohne ein gepatchtes Binary zu linken oder auszuführen.
- **Backend-Raster**: repräsentatives IR durchläuft den Rewrite-Codegenerator und wird in Unicorn verglichen, ohne den Loader dieses Formats.
- `*`: Mach-O-Fixtures benötigen eine Host-Toolchain für das Ziel. Modernes macOS kann keine i386-Executables linken, daher verwendet i386 Thin-Objekte.

Befehle stehen im [Testleitfaden](testing.md).

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## Wo Änderungen vornehmen

| Änderung | Hier beginnen | Prüfen mit |
|--------|------------|-------------|
| Eine Instruktion ergänzen oder korrigieren | `lib/lift/<ISA>`; der öffentliche Lifter-Header, falls sich der Dispatch ändert | `unittests/lift` und ein Roundtrip in `unittests/semantic` |
| Ein `NdOp` ergänzen | `include/neverd/ir/NdOps.h`, dann jeder Verbraucher der Operation | `NeverDLiftTests` und relevante `NeverDSemanticTests`-Fälle |
| CFG oder Funktionserkennung ändern | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | CFG- und Sprungtabellen-Lift-Tests, fokussierte Transform-Suiten |
| Eine PE-Eingabe-Relokation oder Unwind-Regel ergänzen | `lib/loader/COFF` | `COFFARMFormatTests` oder eine neue Loader-Fixture |
| Eine PE-Ausgabe-Relokation oder Patch-Regel ergänzen | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests` und das PE-Backend-Raster |
| ELF- oder Mach-O-Verhalten ändern | `lib/loader/<Format>` oder `lib/backend/codegen/<Format>` | Passende Format-Tests und das Rewrite-Raster |
| MedIR- oder ABI-Wiederherstellung ändern | `lib/ir/med` | Aufrufkonventions-Lift-Tests und ISA-übergreifende Roundtrips |
| Strukturierten Kontrollfluss ändern | `lib/ir/high` | `NeverDCFGLoopXformTests` und Tests für strukturiertes C |
| Eine LLVM-Transformation ergänzen | `lib/pass/ir` und `include/neverd/pass/ir` | Fokussierte Transform-Suite, plus `NeverDPatchFullTests`, falls sich die Patch-Ausgabe ändert |
| Eine C-API-Operation ergänzen | `include/neverd/sdk/NeverDCAPI.h` und `lib/sdk/capi/NeverDCAPI*.cpp`; `SessionImpl.h` nur für Zustand | SDK- und CLI-Tests; `neverd_last_error` und Allokationskonventionen beibehalten |
| Einen CLI-Befehl ergänzen | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp` und Dispatch in `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| Speichersicherheitsanalyse ändern | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` und `NeverDSafetyIntegrationTests` |
| Eine semantische Regression ergänzen | Eine fokussierte Datei in `unittests/semantic`, registriert in `unittests/semantic/CMakeLists.txt` | Das Testbinary bauen, dann `ctest -R` ausführen |

Halten Sie Änderungen klein. Fassen Sie unbeteiligte Loader, Lifter oder Backends nicht nur der Einheitlichkeit wegen an.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## Verzeichnislayout

- Legen Sie architekturspezifische Implementierung unter ihrer Komponente in `X86/`, `ARM/` oder `AArch64/` ab. `X86/` umfasst i386, x64 und x87. Gemeinsame Dispatcher und Schnittstellen bleiben auf Komponentenebene.
- Der C-Renderer hält Architekturhelfer in `render/<architecture>/` und gemeinsame Schnittstellen in `render/HighC/` und `render/LLVMC/`.
- Ausführungs-, Analyse- und Entpackcode nutzt `arch/<target>/`.
- Gruppieren Sie Formatcode nach ELF, COFF und Mach-O, einschließlich formateigener Kodierungen und Unwind-Datensätze.
- Legen Sie architekturspezifische Tests in `x86/`, `x86_64/`, `x86_32/`, `arm32/` oder `aarch64/` ab.

Das Verschieben von Dateien ändert weder Komponentenziele noch exportierte Symbole oder Instruktionssemantik.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## Quell- und Objektersatz

`SourcePatchCompiler` besitzt Compiler-Identität und Artefaktauswahl. `validateSourcePatchTarget` nimmt Quelle und geliefertes IR auf, und `bindSourcePatch` authentifiziert IR-Einstiegsabbildungen. `PatchObject` besitzt native Sektionen, Relokationen und FDE-Bereiche. `COFFSourceImage` installiert vom Compiler erzeugte PE-Ausgabe. Beide Pfade veröffentlichen über die Transaktion `publishSourcePatch`. Siehe [Quell- und native Objektpatches](source-patching.md) und, für SEH und C++-Unwinding, [Windows-Ausnahmerekonstruktion](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## CPU-Ausführung

`lib/emulation` führt Gastcode unabhängig von jedem Gast-OS aus. Bauen Sie die Komponente allein mit `NEVERD_ENABLE_CPU_EMULATION` oder mit `NEVERD_ENABLE_DRIVER_EMULATION`, um die x64-Windows-Treiberumgebung hinzuzufügen.

| Verzeichnis | Zuständigkeit |
|-----------|----------------|
| `core/` | Speicher, Faults, Register und gemeinsame Ausführungsregeln |
| `arch/` | x64- und ARM64-Zustand, Instruktionsaufnahme und Seitentabellen |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows) und HVF (macOS) |
| `abi/` | Gast-Aufrufkonventionen |
| `runtime/` | CPU-Sitzungen und Lastbudgets |
| `os/` | Windows-, Linux-, Android- und Darwin-Modelle |

Für geprüfte Verträge wählt `auto` das Hardware-Backend des Hosts, wenn die ISA passt, und sonst Unicorn. Nicht verfügbare Hardware ist ein Fehler, und die Ausführung wechselt nach einem Effekt nie das Backend. KVM unter Linux ARM64 und WHP unter Windows ARM64 haben weiterhin Validierungslücken.

Siehe [CPU-Ausführung](cpu-execution.md), [CPU-Ausführung und Gastlasten](emulation.md), [Gastprozess-Emulation](process-emulation.md), [macOS/iOS-Prozessumgebungen](darwin-emulation.md), [macOS HVF](macos-hvf.md) und [Windows-Treiberemulation](driver-emulation.md). Siehe auch [Remote-Debugging](../remote-debugging.md), [Android-native Emulation](../android-native-emulation.md), [veröffentlichte Android-GKI-Kernel](android-gki-kernels.md), [Kernel-Images und -Module für Linux und Android](../linux-kernel.md), [Laufzeitmodule](runtime-modules.md), [Entpacken](unpack.md), [Treiberplanung](driver-scheduling.md) und [Offline-Prüfung von QEMU-Sicherungen](../qemu-save-snapshot.md).

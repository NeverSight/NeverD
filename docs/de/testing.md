**Sprachen**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← Dokumentationsindex](README.md)

# NeverD testen

NeverD-Tests prüfen drei Dinge: ob eine Darstellung die erwartete Form hat, ob eine Pipeline-Route eine Binary-Fixture verarbeitet und ob erzeugter Code beobachtbares Verhalten behält. Beginnen Sie mit der kleinsten Suite, die Ihre Änderung abdeckt, und nutzen Sie die Aggregatziele für riskante Änderungen. Detaillierte Abdeckung jeder Suite steht in den [Testdetails](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Inhalt

- [Einen Test-Build konfigurieren](#configure-a-test-build)
- [Inkrementeller CTest-Ablauf](#incremental-ctest-workflow)
- [Ziele für einen Durchlauf](#one-shot-targets)
- [Welche Tests sollen sich mit dem Code ändern?](#which-tests-should-change-with-code)
- [Testaufbau](#test-layout)
- [Wie Fixtures erzeugt werden](#how-fixtures-are-produced)
- [Fokussierte Suiten](#focused-suites)
- [Allokatorvalidierung](#allocator-validation)
- [Beschleunigungsbibliotheken](#acceleration-libraries)
- [Bezug zur CI](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## Einen Test-Build konfigurieren

Tests bleiben aus, solange `BUILD_TESTING` nicht aktiviert ist. Verwenden Sie Release für die vollständige Suite. Debug behält Assertions, ist aber für Benchmarks zu langsam.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` aktualisiert NeverSight-Abhängigkeiten bei jedem Lauf. Bewahren Sie `neverd-dependency-inputs.json` und `neverd-build-receipt.json` zusammen mit Ihren Testnachweisen auf. Eine fehlgeschlagene Aktualisierung zählt nicht als Erfolg.

Fixtures benötigen diese Werkzeuge auf `PATH`:

- `clang` für Cross-Compilation, dazu `ld.lld` und `lld-link` für gelinkte ELF- und PE-Fixtures.
- `rustc` für die SBF-Quelltests sowie `rustc` und `go` für die Quelldialekt-Tests.
- Unter Windows laden die Lift- und Aufrufvertrag-Tests x86_64-Linux-Header herunter. Setzen Sie `NEVERD_TEST_LINUX_X64_SYSROOT` für einen Offline-Build.
- Unter macOS setzen Sie `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"`, falls ein eigenständiges Clang `libSystem` nicht findet.

Ein übersprungener Test ist nicht ausgeführte Abdeckung. Lesen Sie den Grund für das Überspringen und melden Sie ihn nicht als Erfolg. Build-Profile stehen in [CONTRIBUTING.md](CONTRIBUTING.md).

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## Inkrementeller CTest-Ablauf

Bauen Sie das zuständige Executable, dann führen Sie dessen Label aus:

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

Um einen Fall auszuführen, listen Sie die Namen und wählen ihn dann:

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| Option | Zweck |
|--------|---------|
| `-N` | Fälle listen, ohne sie auszuführen |
| `-L '<regex>'` | Nach Label des Testbinaries auswählen |
| `-R '<regex>'` | Nach Fallnamen auswählen |
| `--output-on-failure` | Ausgabe nur bei Fehlschlägen zeigen |
| `--stop-on-failure` | Nach dem ersten Fehlschlag stoppen |
| `--parallel 4` | Bis zu vier Fälle zugleich ausführen |

CTest entdeckt Fälle mit `DISCOVERY_MODE PRE_TEST`, daher muss das Binary zuerst existieren. In einem wiederverwendeten Build-Verzeichnis kann ein veraltetes Executable dieselben Fälle registrieren. Prüfen Sie `ctest --show-only=json-v1`, dann nutzen Sie `ctest -I` oder führen das neu gebaute Binary direkt aus. Zeitlimits liegen in `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## Ziele für einen Durchlauf

Diese Ziele bauen ihre Abhängigkeiten und führen CTest aus, zum Beispiel `cmake --build build-release --target check-neverd`.

| CMake-Ziel | Auswahl |
|--------------|-----------|
| `check-neverd` | Jeder registrierte Test |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | Jedes `NeverDSBF*Tests`-Ziel |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` schließt die getrennten Transform- und Patch-Binaries aus. `NeverDIndCallXformTests` und `NeverDAvxUpperXformTests` haben kein Sammelziel, daher wählen Sie sie nach Label.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## Welche Tests sollen sich mit dem Code ändern?

| Änderung | Beginnen mit | Dann erwägen |
|--------|------------|---------------|
| Lifter oder Decoder | Einen benannten Fall in `NeverDLiftTests` | Den passenden semantischen Roundtrip |
| CFG, Funktionserkennung, Sprungtabellen | CFG- und Switch-Fälle in `NeverDLiftTests` | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, Flags, Typen, SSA | MedIR- und Aufrufkonventionsfälle | ISA-übergreifende `NeverDSemanticTests`-Fälle |
| HighIR oder strukturiertes C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| LLVM-nach-C-Ausgabe | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| Loader oder Eingabe-Relokation | Die passende Format-Fixture in `unittests/lift` | Einen vollständigen Lade- und Dekompilierungstest für dieses Format |
| Rewrite-Codegenerierung | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| LLVM-Transformation, die Patching nutzt | Das fokussierte Transform-Binary | `NeverDPatchFullTests` |
| C-API oder CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | Die zugehörige Pipeline- oder Format-Suite |
| EVM oder SBF | Das kleinste zuständige `NeverDEVM*Tests`- oder `NeverDSBF*Tests`-Ziel | Alle Ziele dieser Familie |
| Cell SPU | Die Fälle `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape` und `FastSPU` | `NeverDELFIntegerTargetTests` und `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests` und `FastM68K.*` | `NeverDObjectInspectorTests` und `NeverDSessionCAPITests`, wenn sich die Zuordnung eines flachen Images ändert |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` und `GameBoyAdvancePipeline`-Fälle in `NeverDLiftTests` | `NeverDObjectInspectorTests`, wenn sich die Cartridge-Prüfung ändert |
| Libc-Erkennung | `NeverDLibCTests` | Semantische Aufruf- und ABI-Fälle |
| Speichersicherheitsanalyse | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| Prozessausführung | `NeverDTestProcessTests` | Einen betroffenen Fall auf jedem unterstützten Host |
| Offline-Funktionskorpus | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | Die Pipeline des [Funktionskorpus](../function-corpus.md) |

Testen Sie an der niedrigsten stabilen Grenze. Nutzen Sie einen LowIR-Formtest, um die Form eines Lifters festzuhalten, und einen Roundtrip, wenn zwei plausible Formen sich unterschiedlich verhalten könnten. Bevorzugen Sie eine kleine Assertion gegenüber einem Golden-Dump einer ganzen Funktion.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## Testaufbau

`add_neverd_unittest` erzeugt ein GoogleTest-Executable und versieht jeden Fall mit einem CTest-Label, das dem Zielnamen entspricht. Die meisten Verzeichnisse unter `unittests/` spiegeln eine Komponente in `lib/`.

| Quelle | Ziel und CTest-Label | Abdeckung |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Lifter, IR-Stufen, Loader, Relokationen, Dekompilierung und Patching |
| `unittests/semantic` | `NeverDSemanticTests` | Instruktions-, ABI-, Kontrollfluss- und C-Ausdruckssemantik |
| `unittests/semantic` | `NeverDPatchFullTests` | Rewrite-Äquivalenz über vier ISAs und drei Formate |
| `unittests/semantic` | `NeverD*XformTests` | Kleine Transform-Proben, die schnell neu linken |
| `unittests/loader` | `NeverDRawISATests` | Instruktionssatz-Identifikation aus Rohbytes |
| `unittests/libc` | `NeverDLibCTests` | Bekannte libc-Namen und Klassifikation |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Prüfung der Heap-Lebensdauer und Suche nach Kopierüberläufen |
| `unittests/evm` | `NeverDEVM*Tests` | EVM-Decoding, Analyse, Semantik und Backends |
| `unittests/sbf` | `NeverDSBF*Tests` | SBF-Laden, Verifikation, Semantik und Backends |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | Native und Python-Plugins |
| `unittests/corpus` | `NeverD*EHCorpusTests` | Ausnahme-Metadaten aus echten Binaries |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Kindprozesse, Quoting, Umleitung und Exit-Codes |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) und die `CMakeLists.txt` in jedem Verzeichnis sind maßgeblich für die Registrierung.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### Festgelegter Binary-Korpus

`unittests/corpus` ist ein Submodul von Binaries, die echte Toolchains gebaut haben, jeweils per Digest festgelegt mit Mindesterwartungen an die Wiederherstellung. Aktivieren Sie es zur Konfigurationszeit:

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

Jede Familie hat außerdem ihr eigenes Ziel, etwa `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## Wie Fixtures erzeugt werden

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### Erzeugte und eingecheckte Fixtures

`unittests/lift/CMakeLists.txt` cross-kompiliert C- und Assembly-Fixtures während des Builds. Das Bauen von `NeverDLiftTests` aktualisiert sie über `lift-test-objects`. Setzen Sie `NEVERD`, um diese Tests für ein manuelles Experiment auf eine andere CLI zu richten.

`unittests/safety/fixtures/binaries` hält eingecheckte PE-, ELF- und Mach-O-Images für x86-64 und AArch64. Die Konfiguration schlägt fehl, wenn eines fehlt. Erzeugen Sie sie neu mit `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Unicorn-Differenz-Roundtrips

1. Schreiben Sie einen kleinen C- oder Assembly-Fall, oder bauen Sie LLVM IR.
2. Kompilieren Sie ihn für das Ziel mit Clang oder LLVM.
3. Führen Sie den originalen Maschinencode in Unicorn aus und zeichnen Sie das Ergebnis auf.
4. Liften Sie ihn mit NeverD und kompilieren Sie das ausgegebene LLVM IR zurück zu Maschinencode.
5. Führen Sie den neuen Code mit derselben ABI, denselben Eingaben, demselben Speicherlayout und CPU-Modell aus.
6. Vergleichen Sie die Ergebnisse.

Der gemeinsame Treiber ist [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp). Setzen Sie `NEVERD_SEMANTIC_HIGHC=1` oder `NEVERD_SEMANTIC_LLVMC=1`, um stattdessen dekompiliertes C dieser Route zu testen. Vergleichen Sie die fehlschlagenden Fälle zweier solcher Läufe, um eine Änderung zu beurteilen. Ein deterministischer semantischer Fehlschlag muss den Test scheitern lassen; Skips bleiben fehlenden externen Werkzeugen vorbehalten.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### EVM- und SBF-Differenztests

EVM- und SBF-Suiten vergleichen erzeugte Backends mit einem unabhängigen Interpreter. Nach einer Änderung einer Familie führen Sie alle ihre Ziele aus. Für EVM führen Sie außerdem das Live-Upstream-Audit aus:

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

SBF-Fälle, die das offizielle Orakel oder den Korpus benötigen, überspringen lokal, sofern `NEVERD_SBPF_ORACLE` und `NEVERD_AGAVE_CONFORMANCE_ROOT` nicht gesetzt sind. Siehe [EVM-Dekompilierung](evm.md) und [Solana-SBF-Dekompilierung](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## Fokussierte Suiten

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### Ungewöhnliche ELF-Eingaben

Die Tests im Speicher kombinieren 50.000 direkte Sprünge, eine beschädigte Abschnittskopftabelle und ein dünn belegtes Segment von 4 GiB. Sie prüfen neben dem Abschluss der Analyse auch die Befehlsabdeckung und den Rückgabewert.

Bei `ET_EXEC` und `ET_DYN` kann die Analyse auf unabhängig geprüfte `PT_LOAD`-Abbildungen zurückgreifen. Sie meldet `elf.section_table_invalid`, ohne die Eingabe zu verändern. Eine fehlende Tabelle ist für sich genommen kein Fehler. `ELFLoader::validateBuffer` lehnt eine beschädigte Tabelle weiterhin ab. Der Loader prüft weiterhin den Befehlssatz und die ABI des Ziels.

Zur Wiederherstellung muss mindestens ein `PT_LOAD`-Segment Dateidaten enthalten. Sie ersetzt weder die Sektionstabelle eines `ET_REL`-Objekts noch die in Sektionskopf null gespeicherte Anzahl der Programmheader (`PN_XNUM`). Im 4-GiB-Test bleibt der virtuelle Adressbereich erhalten, aber nur der in der Datei vorhandene Anfang ist lesbar.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### Prüfungen der schnellen Dekompilierung

`NeverDFastDecompileTests` führt die schnelle Route auf kleinen, von Hand assemblierten Images für jede Architektur aus. Zählen Sie ausgelassene Funktionen gesondert, weil eine Auslassung keine Verbesserung ist.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### GUI-Funktionslisten und Navigation

Workbench-Tests decken Paging, Abbruch, Filter-Wiederholung und Navigation ab. Siehe die [Desktop-Workbench](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### Struktureller Binary-Vergleich

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

Diese Regressionen etablieren kein Leistungsranking. Siehe [Binary-Vergleich](../binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### Bibliothekserkennung

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

Siehe [Bibliothekserkennung](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### MIPS-ELF-Analyse und Quell-Roundtrips

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

Der native Roundtrip `unittests/lift/mips/native-object-roundtrip.py` benötigt `qemu-user` und GNU binutils für MIPS unter Linux. Siehe [MIPS-Analyse](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### Tests für Quell- und nativen Objektersatz

`NeverDSourcePatchTests` deckt die C-API, CLI, Veröffentlichung und Ausnahmen ab. `NeverDSourcePatchMatrixTests` deckt vier Architekturen und drei Formate ab, und `SourcePatchPE` prüft PE-Unwind-Zeilen. Richten Sie `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` auf ein kompatibles Clang. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` verwandelt fehlende Windows-Laufzeiteingaben in Fehlschläge. Siehe [Quell- und native Objektpatches](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### CPU-, Prozess- und Treiberprüfungen

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` benötigt einen nutzbaren x64-KVM-Host. `NeverDThreadPointerTests` prüft Thread-Pointer-Zugriff auf x64 und ARM64. Für Treiber konfigurieren Sie mit `NEVERD_ENABLE_DRIVER_EMULATION=ON`:

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` vergleicht jedes geprüfte Backend mit Unicorn. Siehe [CPU-Ausführung](../architecture.md#cpu-execution), [Gastprozess-Emulation](process-emulation.md) und [Windows-Treiberemulation](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### Geprüfte ARM64-CPU-Messungen reproduzieren

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Speichern Sie das Baseline-Executable vor dem Neubau, dann vergleichen Sie die beiden:

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

Das sind Mikrobenchmarks; sie messen keinen vollen OS-Durchsatz. Siehe [macOS HVF](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### Laufzeitmodul-Ressourcen und persistente Puffer

Die [Laufzeitmodulreferenz](../runtime-modules.md#verification) listet die Suiten. Testen Sie außerdem den CPU-only-Build oben und einen Build mit deaktivierter Ausführung, in dem `NeverDExecutionSDKDisabledTests` das SDK prüft.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Android-Klasseninventar-Leistung

Führen Sie `check-neverd-mobile` vor dem Messen aus. Nutzen Sie für jeden Lauf ein neues Ausgabeverzeichnis.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## Allokatorvalidierung

Die Allokatortests können ohne LLVM laufen:

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

In einem vollständigen Build prüft `NeverDAllocatorTests` außerdem SDK-Allokationen:

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

Wiederholen Sie den eigenständigen Lauf mit `-DNEVERD_ENABLE_MIMALLOC=OFF`, um den Systemallokator abzudecken. Zum Leistungsvergleich bauen Sie dieselbe Revision mit der Option aus- und eingeschaltet, wechseln Sie `neverd-bench`-Läufe auf identischen Eingaben ab und bestätigen Sie, dass beide Builds dieselben Ergebnisse erzeugen.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## Beschleunigungsbibliotheken

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

Wiederholen Sie mit allen vier `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}`-Optionen auf `OFF` für die Baseline. Prüfen Sie außerdem `NEVERD_ENABLE_MIMALLOC=OFF`, Debug und ASan/UBSan unter Unix. Der oneTBB-Scheduler unterstützt kein Fork nach erster Nutzung und kein dynamisches Entladen des SDK; solche Hosts benötigen `NEVERD_ENABLE_TBB=OFF`. Messen Sie mit `neverd-acceleration-bench` oder `neverd-sorted-search-bench` und vergleichen Sie alle Ausgaben.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## Bezug zur CI

- `CI` baut Release mit Tests unter Linux, macOS und Windows. Der Job `Repository and script checks` läuft zuerst, `Source provenance` läuft parallel.
- `scripts/audit_ci_test_inventory.py` prüft die entdeckten Tests, und `scripts/audit_ci_test_results.py` gleicht jeden ausgewählten Test mit seinem Ergebnis ab.
- `LLVM Style` führt die Dokumentationsprüfungen aus. `EVM Upstream Audit` führt das EVM-Audit aus. `Desktop GUI` besitzt `tools/neverd-qt/`.
- Kein einzelner CI-Shard führt jede teure Suite aus, daher ist ein lokales `check-neverd` mit allen Cross-Werkzeugen das vollständigste Signal.

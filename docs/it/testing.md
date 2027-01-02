**Lingue**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← Indice della documentazione](README.md)

# Test di NeverD

I test di NeverD verificano tre cose: che una rappresentazione abbia la forma attesa, che un percorso della pipeline gestisca una fixture binaria e che il codice generato conservi il comportamento osservabile. Iniziare dalla suite più piccola che copre la modifica, e usare i target aggregati per le modifiche rischiose. La copertura dettagliata di ciascuna suite è nei [dettagli dei test](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Indice

- [Configurare una build di test](#configure-a-test-build)
- [Flusso CTest incrementale](#incremental-ctest-workflow)
- [Target one-shot](#one-shot-targets)
- [Quali test devono cambiare con il codice?](#which-tests-should-change-with-code)
- [Organizzazione dei test](#test-layout)
- [Come vengono prodotte le fixture](#how-fixtures-are-produced)
- [Suite mirate](#focused-suites)
- [Validazione dell’allocatore](#allocator-validation)
- [Librerie di accelerazione](#acceleration-libraries)
- [Relazione con CI](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## Configurare una build di test

I test restano disattivati finché `BUILD_TESTING` non è abilitato. Usare Release per la suite completa. Debug conserva le assertion ma è troppo lento per i benchmark.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` aggiorna le dipendenze NeverSight a ogni esecuzione. Conservare `neverd-dependency-inputs.json` e `neverd-build-receipt.json` insieme alle evidenze di test. Un aggiornamento fallito non conta come superato.

Le fixture richiedono questi strumenti in `PATH`:

- `clang` per la compilazione incrociata, più `ld.lld` e `lld-link` per fixture ELF e PE collegate.
- `rustc` per i test sorgente SBF, e `rustc` e `go` per i test dei dialetti sorgente.
- Su Windows, i test di lift e di contratto di chiamata scaricano gli header Linux x86_64. Impostare `NEVERD_TEST_LINUX_X64_SYSROOT` per una build offline.
- Su macOS, impostare `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"` se un Clang autonomo non trova `libSystem`.

Un test saltato è copertura non eseguita. Leggere il motivo dello skip e non segnalarlo come superato. Vedere [CONTRIBUTING.md](CONTRIBUTING.md) per i profili di compilazione.

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## Flusso CTest incrementale

Compilare l’eseguibile responsabile, poi eseguire la sua label:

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

Per eseguire un singolo caso, elencare i nomi e poi selezionarlo:

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| Opzione | Scopo |
|--------|---------|
| `-N` | Elencare i casi senza eseguirli |
| `-L '<regex>'` | Selezionare per label del binario di test |
| `-R '<regex>'` | Selezionare per nome del caso |
| `--output-on-failure` | Mostrare l’output solo in caso di fallimento |
| `--stop-on-failure` | Fermarsi dopo il primo fallimento |
| `--parallel 4` | Eseguire fino a quattro casi contemporaneamente |

CTest scopre i casi con `DISCOVERY_MODE PRE_TEST`, quindi il binario deve esistere prima. In un albero di build riusato, un eseguibile obsoleto può registrare gli stessi casi. Controllare `ctest --show-only=json-v1`, poi usare `ctest -I` oppure eseguire direttamente il binario ricompilato. I timeout risiedono in `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## Target one-shot

Questi target compilano le proprie dipendenze ed eseguono CTest, ad esempio `cmake --build build-release --target check-neverd`.

| Target CMake | Selezione |
|--------------|-----------|
| `check-neverd` | Ogni test registrato |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | Ogni target `NeverDSBF*Tests` |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` esclude i binari separati di trasformazione e patch. `NeverDIndCallXformTests` e `NeverDAvxUpperXformTests` non hanno un target di scorciatoia, quindi selezionarli per label.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## Quali test devono cambiare con il codice?

| Modifica | Iniziare con | Poi considerare |
|--------|------------|---------------|
| Lifter o decoder | Un caso identificato per nome in `NeverDLiftTests` | Il roundtrip semantico corrispondente |
| CFG, rilevamento funzioni, tabelle di salto | Casi CFG e switch in `NeverDLiftTests` | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, flag, tipi, SSA | Casi MedIR e di convenzione di chiamata | Casi `NeverDSemanticTests` tra ISA |
| HighIR o C strutturato | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| Output LLVM-to-C | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| Loader o rilocazione in input | La fixture di formato corrispondente in `unittests/lift` | Un test completo di caricamento e decompilazione per quel formato |
| Generazione di codice di riscrittura | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| Trasformazione LLVM usata dal patching | Il binario di trasformazione mirato | `NeverDPatchFullTests` |
| API C o CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | La suite correlata di pipeline o formato |
| EVM o SBF | Il target responsabile più piccolo `NeverDEVM*Tests` o `NeverDSBF*Tests` | Tutti i target di quella famiglia |
| Cell SPU | I casi `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape` e `FastSPU` | `NeverDELFIntegerTargetTests` e `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests` e `FastM68K.*` | `NeverDObjectInspectorTests` e `NeverDSessionCAPITests` se cambia la mappatura di un’immagine piatta |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` e i casi `GameBoyAdvancePipeline` in `NeverDLiftTests` | `NeverDObjectInspectorTests` se cambia l’ispezione della cartuccia |
| Riconoscimento libc | `NeverDLibCTests` | Casi semantici di chiamata e ABI |
| Analisi di sicurezza della memoria | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| Esecuzione di processo | `NeverDTestProcessTests` | Un caso interessato su ciascun host supportato |
| Corpus di funzioni offline | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | La pipeline del [corpus di funzioni](../function-corpus.md) |

Testare al confine stabile più basso. Usare un test di forma LowIR per fissare un lifter, e un roundtrip quando due forme plausibili potrebbero comportarsi in modo diverso. Preferire un’assertion piccola a un dump di riferimento di un’intera funzione.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## Organizzazione dei test

`add_neverd_unittest` crea un eseguibile GoogleTest e assegna a ciascun caso una label CTest uguale al nome del target. La maggior parte delle directory sotto `unittests/` rispecchia un componente in `lib/`.

| Sorgente | Target e label CTest | Copertura |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Lifter, stadi IR, loader, rilocazioni, decompilazione e patching |
| `unittests/semantic` | `NeverDSemanticTests` | Semantica di istruzioni, ABI, flusso di controllo ed espressioni C |
| `unittests/semantic` | `NeverDPatchFullTests` | Equivalenza di riscrittura su quattro ISA e tre formati |
| `unittests/semantic` | `NeverD*XformTests` | Piccole sonde di trasformazione che si ricollegano in fretta |
| `unittests/loader` | `NeverDRawISATests` | Identificazione del set di istruzioni da byte grezzi |
| `unittests/libc` | `NeverDLibCTests` | Nomi libc noti e classificazione |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Audit della vita dell’heap e ricerca di overflow di copia |
| `unittests/evm` | `NeverDEVM*Tests` | Decodifica, analisi, semantica e backend EVM |
| `unittests/sbf` | `NeverDSBF*Tests` | Caricamento, verifica, semantica e backend SBF |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | Plugin nativi e Python |
| `unittests/corpus` | `NeverD*EHCorpusTests` | Metadati di eccezione da binari reali |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Processi figlio, quoting, reindirizzamento e codici di uscita |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) e il `CMakeLists.txt` in ciascuna directory sono la fonte di verità per la registrazione.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### Corpus binario fissato

`unittests/corpus` è un sottomodulo di binari compilati da toolchain reali, ciascuno fissato per digest con aspettative minime di recupero. Abilitarlo in fase di configurazione:

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

Ogni famiglia ha anche il proprio target, ad esempio `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## Come vengono prodotte le fixture

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### Fixture generate e archiviate

`unittests/lift/CMakeLists.txt` compila in modo incrociato fixture C e assembly durante la build. Compilare `NeverDLiftTests` le aggiorna tramite `lift-test-objects`. Impostare `NEVERD` per puntare questi test verso un’altra CLI in un esperimento manuale.

`unittests/safety/fixtures/binaries` contiene immagini PE, ELF e Mach-O archiviate per x86-64 e AArch64. La configurazione fallisce se ne manca una. Rigenerarle con `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Roundtrip differenziali Unicorn

1. Scrivere un piccolo caso C o assembly, oppure costruire LLVM IR.
2. Compilarlo per il target con Clang o LLVM.
3. Eseguire il codice macchina originale in Unicorn e registrare il risultato.
4. Eseguire il lifting con NeverD e ricompilare in codice macchina l’IR LLVM emesso.
5. Eseguire il nuovo codice con la stessa ABI, gli stessi input, lo stesso layout di memoria e lo stesso modello CPU.
6. Confrontare i risultati.

Il driver condiviso è [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp). Impostare `NEVERD_SEMANTIC_HIGHC=1` oppure `NEVERD_SEMANTIC_LLVMC=1` per testare invece il C decompilato da quel percorso. Confrontare i casi falliti di due esecuzioni di questo tipo per giudicare una modifica. Un fallimento semantico deterministico deve far fallire il test; riservare gli skip agli strumenti esterni mancanti.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### Test differenziali EVM e SBF

Le suite EVM e SBF confrontano i backend generati con un interprete indipendente. Dopo aver modificato una delle due famiglie, eseguire tutti i suoi target. Per EVM, eseguire anche l’audit upstream in tempo reale:

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

I casi SBF che richiedono l’oracolo o il corpus ufficiale vengono saltati in locale a meno che non siano impostati `NEVERD_SBPF_ORACLE` e `NEVERD_AGAVE_CONFORMANCE_ROOT`. Vedere [EVM](evm.md) e [Solana SBF](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## Suite mirate

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### Input ELF anomali

I test in memoria combinano 50.000 salti diretti, una tabella delle intestazioni di sezione danneggiata e un segmento sparso di 4 GiB. Oltre al completamento dell’analisi verificano la copertura delle istruzioni e il valore restituito.

Per `ET_EXEC` ed `ET_DYN`, l’analisi può ricorrere alle mappature `PT_LOAD` convalidate indipendentemente. Segnala `elf.section_table_invalid` senza modificare l’input. L’assenza della tabella non è di per sé un errore. `ELFLoader::validateBuffer` continua a rifiutare una tabella danneggiata. Il caricatore continua a verificare il set di istruzioni e l’ABI della piattaforma di destinazione.

Il recupero richiede almeno un segmento `PT_LOAD` con dati del file. Non sostituisce la tabella delle sezioni di un oggetto `ET_REL` e non deduce il numero di intestazioni di programma registrato nell’intestazione della sezione zero (`PN_XNUM`). Nel test da 4 GiB si conserva l’intervallo virtuale, ma è leggibile solo la parte iniziale presente nel file.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### Controlli di decompilazione rapida

`NeverDFastDecompileTests` esegue il percorso rapido su piccole immagini assemblate a mano per ciascuna architettura. Contare a parte le funzioni omesse, perché un’omissione non è un miglioramento.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### Elenchi di funzioni e navigazione della GUI

I test del banco di lavoro coprono paginazione, annullamento, nuovo tentativo di filtro e navigazione. Vedere il [banco di lavoro desktop](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### Confronto binario strutturale

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

Queste regressioni non stabiliscono alcuna classifica prestazionale. Vedere il [confronto binario](../binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### Riconoscimento delle librerie

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

Vedere [riconoscimento delle librerie](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### Analisi ELF MIPS e roundtrip dai sorgenti

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

Il roundtrip nativo `unittests/lift/mips/native-object-roundtrip.py` richiede `qemu-user` e GNU binutils per MIPS su Linux. Vedere [analisi MIPS](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### Test di sostituzione di sorgenti e oggetti nativi

`NeverDSourcePatchTests` copre l’API C, la CLI, la pubblicazione e le eccezioni. `NeverDSourcePatchMatrixTests` copre quattro architetture e tre formati, e `SourcePatchPE` controlla le righe di unwind PE. Puntare `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` verso un Clang compatibile. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` trasforma in fallimenti gli input runtime Windows mancanti. Vedere le [patch di sorgente e oggetti nativi](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### Controlli CPU, processo e driver

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` richiede un host x64 KVM utilizzabile. `NeverDThreadPointerTests` verifica l’accesso al thread pointer su x64 e ARM64. Per i driver, configurare con `NEVERD_ENABLE_DRIVER_EMULATION=ON`:

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` confronta ciascun backend verificato con Unicorn. Vedere [esecuzione CPU](../architecture.md#cpu-execution), [emulazione di processo guest](process-emulation.md) ed [emulazione driver Windows](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### Riprodurre le misure CPU ARM64 verificate

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Salvare l’eseguibile di baseline prima di ricompilare, poi confrontare i due:

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

Si tratta di microbenchmark e non misurano il throughput completo del SO. Vedere [HVF macOS](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### Risorse dei moduli runtime e buffer persistenti

Il [riferimento dei moduli runtime](../runtime-modules.md#verification) elenca le suite. Testare anche la build solo CPU descritta più sopra e una build con esecuzione disabilitata, in cui `NeverDExecutionSDKDisabledTests` verifica l’SDK.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Prestazioni dell’inventario classi Android

Eseguire `check-neverd-mobile` prima di misurare. Usare una nuova directory di output per ogni esecuzione.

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
## Validazione dell’allocatore

I test dell’allocatore possono essere eseguiti senza LLVM:

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

In una build completa, `NeverDAllocatorTests` verifica anche le allocazioni SDK:

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

Ripetere l’esecuzione autonoma con `-DNEVERD_ENABLE_MIMALLOC=OFF` per coprire l’allocatore di sistema. Per confrontare le prestazioni, compilare la stessa revisione con l’opzione disattivata e attivata, alternare esecuzioni di `neverd-bench` su input identici e confermare che entrambe le build producano gli stessi risultati.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## Librerie di accelerazione

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

Ripetere con tutte e quattro le opzioni `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` impostate su `OFF` per la baseline. Controllare anche `NEVERD_ENABLE_MIMALLOC=OFF`, Debug e ASan/UBSan su Unix. Lo scheduler oneTBB non supporta fork dopo il primo uso né lo scaricamento dinamico dell’SDK; tali host richiedono `NEVERD_ENABLE_TBB=OFF`. Misurare con `neverd-acceleration-bench` o `neverd-sorted-search-bench` e confrontare tutto l’output.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## Relazione con CI

- `CI` compila Release con i test su Linux, macOS e Windows. Il job `Repository and script checks` viene eseguito per primo, e `Source provenance` viene eseguito in parallelo.
- `scripts/audit_ci_test_inventory.py` controlla i test scoperti, e `scripts/audit_ci_test_results.py` riconcilia ciascun test selezionato con il proprio esito.
- `LLVM Style` esegue i controlli della documentazione. `EVM Upstream Audit` esegue l’audit EVM. `Desktop GUI` possiede `tools/neverd-qt/`.
- Nessuno shard CI singolo esegue ogni suite costosa, quindi un `check-neverd` locale con tutti gli strumenti di compilazione incrociata è il segnale più completo.

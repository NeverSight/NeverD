**Lingue**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← Indice della documentazione](README.md)

# Architettura di NeverD

Questa guida descrive il codice di NeverD: come un binario attraversa il motore, quale componente possiede ciascuna decisione e dove intervenire. LLVM, Capstone e Unicorn conservano la propria architettura. I contratti dettagliati per singole istruzioni, formati e backend sono nei [dettagli di architettura](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Indice

- [Confine del sistema](#system-boundary)
- [Rappresentazioni IR e percorsi](#ir-representations-and-routes)
- [Mappa dei componenti](#component-map)
- [Contratto di lifting stretto](#strict-lifting-contract)
- [Responsabilità di formati e ISA](#format-and-isa-ownership)
- [Supporto e profondità dei test](#support-and-test-depth)
- [Dove modificare](#where-to-edit)
- [Organizzazione delle directory](#directory-layout)
- [Sostituzione di sorgenti e oggetti](#source-and-object-replacement)
- [Esecuzione CPU](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## Confine del sistema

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

Ogni client raggiunge il motore tramite l’API C pubblica in `include/neverd/sdk/NeverDCAPI.h`. La CLI in `tools/neverd` analizza i comandi e crea una `neverd_session_t`. Lo stato del motore risiede in `lib/sdk/capi/SessionImpl.h`. `neverd_session_load` seleziona un loader e costruisce un `BinaryImage`, e le operazioni IR eseguono `lib/pipeline/Pipeline.cpp` su richiesta. L’eseguibile `neverd` collega `neverd_shared`, che mantiene privati gli archivi dei componenti e le relative dipendenze LLVM e Capstone.

Il banco di lavoro Qt invia le scritture di progetto e la navigazione a un unico `neverd-worker` ed esegue le letture di sorgente, IR e grafo in al massimo due worker usa e getta in sola lettura. Tutti i worker usano la stessa API C, quindi la suddivisione non aggiunge semantiche del motore separate. Vedere il [banco di lavoro desktop](gui.md).

La policy di compilazione si colloca al confine dell’eseguibile:

- `cmake/NeverDMimalloc.cmake` seleziona l’allocatore del processo. `libneverd`, i plugin e gli archivi dei componenti usano l’allocatore dell’host, e le applicazioni che incorporano l’SDK conservano il proprio.
- `cmake/NeverDPerformance.cmake` possiede i provider di accelerazione. I componenti raggiungono lo scheduler condiviso oneTBB tramite `neverd_task_scheduler`.
- `cmake/NeverDForks.cmake` risolve i rami delle dipendenze NeverSight tramite `scripts/build.py` prima di ogni compilazione e congela uno snapshot dei sorgenti per la compilazione.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## Rappresentazioni IR e percorsi

| Fase | Scopo | Responsabile |
|-------|---------|-------|
| **LowIR** | Operazioni `NdOp` indipendenti dall’architettura, blocchi di base, CFG e tabelle di salto | `lib/ir/low` |
| **MedIR** | Tipi, convenzioni di chiamata, modello di memoria e stack, flag e flusso dati simile a SSA | `lib/ir/med` |
| **HighIR** | Espressioni strutturate e flusso di controllo per C leggibile | `lib/ir/high` |
| **LLVM IR** | Ottimizzazione, C derivato da LLVM, generazione di codice e riscrittura binaria | `lib/backend/llvm` |

`LowIR -> MedIR` è condiviso. Dopo di ciò il percorso dipende dal comando:

- La decompilazione predefinita usa `MedIR -> HighIR -> C`, stampato da `lib/backend/c/HighC`.
- `lift`, `decompile --llvm` e `patch` usano `MedIR -> LLVM IR` e omettono HighIR. `lib/backend/c/LLVMC` stampa C a partire da LLVM IR.
- `neverd fast-decompile` è un percorso separato in `lib/fast`. Riusa il loader, il decoder e i lifter ma non costruisce MedIR né HighIR. L’output è destinato solo alla lettura.
- Lo stadio sperimentale di [recupero sorgente dell’interprete](interpreter-recovery.md) specializza il LowIR ottenuto con lifting stretto prima di MedIR. Le sue evidenze restano separate dalle istruzioni native e dai certificati di patch.

Una ricerca di traduzione può inoltrare la stringa ricevuta come formato di una chiamata variadica. Nel recupero dei parametri del sorgente si assegna alla stringa il ruolo di messaggio definito dalla funzione importata. Si deduce un tipo distinto per l’argomento di sostituzione solo nel punto di chiamata corrispondente, se i chiamanti diretti forniscono formati di sola lettura coerenti e non vi sono usi in conflitto. Se il valore viene salvato temporaneamente in una posizione privata dello stack, i suoi usi sono attribuiti al parametro originale, senza trasferirgli la proprietà della memoria. Queste osservazioni non confermano l’ABI nativa né modificano la dichiarazione variadica.

Se il chiamante potrebbe non aver esteso il byte meno significativo, HighIR di norma conserva all’ingresso l’intero dopo la promozione. Per una funzione ELF x86-64 non esportata, un confronto di uguaglianza limitato a quel byte e argomenti distinti estesi in modo uniforme nelle chiamate dirette consentono di precisare il tipo del parametro nel sorgente. Una variabile locale di un byte può anche riflettere il risultato di un caricamento esteso con segno o con zeri. Solo una verifica completa della vitalità consente ai confronti di leggere al suo posto la variabile locale più ampia. La lettura originale della memoria viene conservata senza aggiungerne altre.

`PipelineOptions::allowsAnalysisRecovery` separa il recupero per la visualizzazione dall’output binario. I percorsi di visualizzazione possono conservare corpi tentativi, che LowIR, MedIR e HighIR marcano `AnalysisOnly`. Patching, lifting LLVM e specializzazione dell’interprete restano stretti, quindi una visualizzazione riuscita non qualifica una funzione per il patching o per la gestione nativa delle eccezioni.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## Mappa dei componenti

Ogni componente è un archivio statico creato da `add_neverd_component_library`. Gli header pubblici rispecchiano queste directory sotto `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### Pipeline principale

| Directory | Responsabilità |
|-----------|----------------|
| `lib/loader` | Rilevamento del formato, caricamento di PE/COFF, ELF e Mach-O, `BinaryImage` e scoperta delle funzioni |
| `lib/decode` | Decodifica Capstone e nativa, dispatch verso i lifter |
| `lib/lift` | Semantica delle istruzioni scritta a mano per ciascuna ISA |
| `lib/ir` | Tipi comuni, LowIR, MedIR, HighIR e intrinsic |
| `lib/pipeline` | Rilevamento delle funzioni e orchestrazione di ogni percorso IR |
| `lib/backend/c` | Rendering HighC e LLVMC, più notazioni C++, Rust e Go |
| `lib/backend/llvm` | Abbassamento da MedIR a LLVM |
| `lib/backend/codegen` | Generazione di codice, patching PE/ELF/Mach-O e riscrittura in loco |
| `lib/pass` | Pass di trasformazione, semplificazione e offuscamento di LLVM IR |
| `lib/fast` | Modello di valori e printer della decompilazione rapida |
| `lib/sdk` | ABI C pubblica, sessioni, interrogazioni, persistenza e plugin; aggrega il motore in `libneverd` |
| `lib/support` | Helper condivisi e SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### Tipi, simboli e librerie

| Directory | Responsabilità |
|-----------|----------------|
| `lib/debug` | Informazioni di debug DWARF, PDB e mappe del linker |
| `lib/types` | Libreria locale dei tipi, importazione dei tipi PDB e rendering dei tipi |
| `lib/sigs` | Analisi delle firme, database e corrispondenza |
| `lib/libc` | Modelli di chiamata per le routine della libreria C |

Vedere il [confine dei tipi locali](../architecture-details.md#local-types-boundary), le [librerie di tipi Microsoft Windows](../microsoft-windows-types.md) e le [date riproducibili delle librerie di tipi](../type-generation-reproducibility.md).

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### Analisi e prove

| Directory | Responsabilità |
|-----------|----------------|
| `lib/analysis/core` | Analisi condivisa, domini finiti e orchestrazione delle prove |
| `lib/analysis/llvm` | Importazione LLVM, equivalenza scalare e recupero dei cicli |
| `lib/analysis/arch` | Adattatori di recupero specifici dell’ISA; il recupero nativo dell’interprete è implementato solo per x64 |
| `lib/analysis/bytecode` | Validazione e abbassamento di bytecode esterno, inclusi JVM, Lua e Python |
| `lib/symbolic` | Esecuzione simbolica, esplorazione limitata dei cammini e semplificazione MBA |
| `lib/solver` | Codifica a vettori di bit e risoluzione SAT, incluso il backend Z3 opzionale |
| `lib/concolic` | Inversione concolica dei rami con replay |
| `lib/safety` | Audit della vita dell’heap e ricerca di overflow di copia |
| `lib/diff` | Confronto binario strutturale |

Un risultato non conclusivo del solver non autorizza mai una riscrittura. Vedere i [backend di prova a vettori di bit](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### Esecuzione e altri input

| Directory | Responsabilità |
|-----------|----------------|
| `lib/emulation` | Esecuzione CPU opzionale e modelli di SO guest |
| `lib/translate` | Traduzione sperimentale da x86-64 ad AArch64 |
| `lib/modules` | Moduli runtime dichiarati dal chiamante |
| `lib/unpack` | Recupero di eseguibili packed |
| `lib/patch` | Patch di byte interattive, assemblaggio ed esportazione |
| `lib/evm` | Analisi ed emissione EVM |
| `lib/sbf` | Analisi ed emissione Solana SBF |
| `lib/dalvik` | Decodifica DEX condivisa ed esecuzione limitata |
| `lib/model` | Scansione offline dei modelli |
| `lib/web` | Analisi offline di artefatti web |
| `lib/plugin` | Host dei plugin di processo |
| `lib/tools` | Chiamate agli strumenti sopra l’host dei plugin |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## Contratto di lifting stretto

Decoder e lifter partono in modalità stretta. Se un’istruzione si decodifica ma non ha un lifter, il lifter solleva `UnliftedInstruction` con indirizzo, mnemonico e operandi. Non saltare, indovinare o sostituire tale istruzione con un `NOP`, e non catturare l’eccezione solo per proseguire. Le codifiche illegali fanno fallire la decodifica anche con il lifting stretto disattivato.

Per l’ispezione, `decompile --func` e il banco di lavoro conservano una vista C parziale intorno a un’istruzione rifiutata e ne marcano l’indirizzo. Una lunghezza sconosciuta interrompe solo quel cammino. Questa vista non è ricompilabile, e `--check-all`, l’output dell’unità intera e il lifting nativo continuano a segnalare il rifiuto.

L’ammissione di una funzione richiede evidenza di istruzioni decodificate e di flusso di controllo. Metadati di unwind mancanti non escludono un ingresso, e ammettere codice non autorizza a riscrivere le eccezioni.

Per correggere un rifiuto:

1. Riprodurlo con la fixture più piccola per quell’architettura.
2. Aggiungere la semantica in `lib/lift/<ISA>`.
3. Controllare la forma LowIR in `unittests/lift`.
4. Aggiungere un roundtrip Unicorn in `unittests/semantic` quando l’istruzione ha un comportamento osservabile.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## Responsabilità di formati e ISA

Caricamento e riscrittura vivono separati:

| Formato | Caricamento e rilocazioni in input | Patching e rilocazioni in output |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

I lifter vivono in `lib/lift/<ISA>` per X86, AArch64, ARM, MIPS, RISCV, PowerPC, SPARC, Xtensa, AVR, M68K e SPU, con dichiarazioni in `include/neverd/lift`. L’emissione LLVM specifica del target è in `lib/backend/llvm/<ISA>` e la generazione di codice in `lib/backend/codegen/<ISA>`.

Le nuove regole specifiche del target per i pass condivisi vanno in tabelle per target, al posto di controlli di architettura inline:

- I fatti ISA sono trait `TargetRegInfo` in `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- Le regole di convenzione di chiamata sono voci `CallArgumentConvention` in `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`, registrate in `MedCallConvention.cpp`.
- Le funzioni che non tornano mai sono elencate per runtime sotto `include/neverd/libc`.

Altri target hanno le proprie guide: [MIPS](mips.md), [RISC-V e PowerPC](riscv-powerpc.md), [SPARC](../sparc.md), [Xtensa](../xtensa.md), [AVR](../avr.md), [Game Boy Advance](../game-boy-advance.md), [NE a 16 bit](../ne.md), [EVM](evm.md) e [Solana SBF](sbf.md). Anche gli input gestiti e bytecode hanno le proprie guide: [recupero degli artefatti Java](jvm-recovery.md), [recupero degli artefatti Python](python-recovery.md), [recupero dei sorgenti Lua](lua-recovery.md), [WebAssembly](../wasm.md) e [assembly .NET](../cil.md). I contratti di Motorola 68000 e le altre regole sulle istruzioni sono nei [dettagli di architettura](architecture-details.md#motorola-68000). Vedere anche [Cell SPU](architecture-details.md#cell-spu). Le spiegazioni per gli utenti su istruzioni e operazioni IR sono nel [riferimento delle istruzioni](../instruction-reference.md) e nel [riferimento IR](../ir-reference.md). Vedere i [contratti semantici x87](../x87-semantics.md) per la proprietà delle interrogazioni e i limiti attuali.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## Supporto e profondità dei test

Ogni cella della matrice di supporto del README è implementata, ma nessuna cella ha copertura esaustiva di ogni opcode, caso limite di ABI o toolchain. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` copre il backend di riscrittura per tutte le 12 celle. La profondità di integrazione varia:

| Formato | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | Fixture collegata | Griglia backend | Fixture collegata | Fixture Thumb collegata |
| ELF | Fixture collegata + roundtrip | Pipeline oggetto + roundtrip | Fixture collegata + roundtrip | Fixture collegata + roundtrip |
| Mach-O | Fixture collegata\* | Pipeline oggetto PIC/no-PIC\* | Fixture collegata\* | Griglia backend |

- **Fixture collegata**: un eseguibile collegato attraversa loader, pipeline e patching.
- **Pipeline oggetto**: un oggetto rilocabile attraversa il caricamento, ogni stadio IR e la decompilazione, senza collegare né eseguire un binario patchato.
- **Griglia backend**: IR rappresentativo attraversa il generatore di codice di riscrittura e viene confrontato in Unicorn, senza il loader di quel formato.
- `*`: le fixture Mach-O richiedono una toolchain host per il target. macOS moderno non può collegare eseguibili i386, quindi i386 usa oggetti thin.

Vedere la [guida ai test](testing.md) per i comandi.

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## Dove modificare

| Modifica | Iniziare da | Verificare con |
|--------|------------|-------------|
| Aggiungere o correggere un’istruzione | `lib/lift/<ISA>`; l’header pubblico del lifter se cambia il dispatch | `unittests/lift` e un roundtrip in `unittests/semantic` |
| Aggiungere un `NdOp` | `include/neverd/ir/NdOps.h`, poi ogni consumatore dell’operazione | `NeverDLiftTests` e i casi pertinenti di `NeverDSemanticTests` |
| Cambiare CFG o scoperta delle funzioni | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | Test di lift di CFG e tabelle di salto, suite di trasformazione mirate |
| Aggiungere una rilocazione PE in input o una regola di unwind | `lib/loader/COFF` | `COFFARMFormatTests` o una nuova fixture del loader |
| Aggiungere una rilocazione PE in output o una regola di patch | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests` e la griglia backend PE |
| Cambiare il comportamento ELF o Mach-O | `lib/loader/<Format>` oppure `lib/backend/codegen/<Format>` | Test di formato corrispondenti e la griglia di riscrittura |
| Cambiare il recupero MedIR o ABI | `lib/ir/med` | Test di lift delle convenzioni di chiamata e roundtrip tra ISA |
| Cambiare il flusso di controllo strutturato | `lib/ir/high` | `NeverDCFGLoopXformTests` e test di C strutturato |
| Aggiungere una trasformazione LLVM | `lib/pass/ir` e `include/neverd/pass/ir` | Suite di trasformazione mirata, più `NeverDPatchFullTests` se cambia l’output di patch |
| Aggiungere un’operazione dell’API C | `include/neverd/sdk/NeverDCAPI.h` e `lib/sdk/capi/NeverDCAPI*.cpp`; `SessionImpl.h` solo per lo stato | Test SDK e CLI; mantenere `neverd_last_error` e le convenzioni di allocazione |
| Aggiungere un comando CLI | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp` e il dispatch in `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| Cambiare l’analisi di sicurezza della memoria | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` e `NeverDSafetyIntegrationTests` |
| Aggiungere una regressione semantica | Un file mirato in `unittests/semantic`, registrato in `unittests/semantic/CMakeLists.txt` | Compilare il binario di test, poi eseguire `ctest -R` |

Mantenere le modifiche circoscritte. Non toccare loader, lifter o backend non correlati solo per uniformità.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## Organizzazione delle directory

- Collocare l’implementazione specifica dell’architettura sotto il proprio componente in `X86/`, `ARM/` o `AArch64/`. `X86/` copre i386, x64 e x87. Tenere dispatcher e interfacce condivisi al livello del componente.
- Il renderer C tiene gli helper di architettura in `render/<architecture>/` e le interfacce condivise in `render/HighC/` e `render/LLVMC/`.
- Il codice di esecuzione, analisi e unpacking usa `arch/<target>/`.
- Raggruppare il codice di formato per ELF, COFF e Mach-O, incluse le codifiche possedute dal formato e i record di unwind.
- Collocare i test specifici dell’architettura in `x86/`, `x86_64/`, `x86_32/`, `arm32/` o `aarch64/`.

Spostare i file non cambia i target dei componenti, i simboli esportati o la semantica delle istruzioni.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## Sostituzione di sorgenti e oggetti

`SourcePatchCompiler` possiede l’identità del compilatore e la selezione degli artefatti. `validateSourcePatchTarget` ammette sorgente e IR fornito, e `bindSourcePatch` autentica le mappature di ingresso IR. `PatchObject` possiede sezioni native, rilocazioni e intervalli FDE. `COFFSourceImage` installa l’output PE prodotto dal compilatore. Entrambi i percorsi pubblicano tramite la transazione `publishSourcePatch`. Vedere le [patch di sorgente e oggetti nativi](source-patching.md) e, per SEH e unwind C++, la [ricostruzione delle eccezioni Windows](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## Esecuzione CPU

`lib/emulation` esegue codice guest indipendentemente da qualsiasi SO guest. Compilarlo da solo con `NEVERD_ENABLE_CPU_EMULATION`, oppure con `NEVERD_ENABLE_DRIVER_EMULATION` per aggiungere l’ambiente driver Windows x64.

| Directory | Responsabilità |
|-----------|----------------|
| `core/` | Memoria, fault, registri e regole di esecuzione condivise |
| `arch/` | Stato x64 e ARM64, ammissione delle istruzioni e tabelle delle pagine |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows) e HVF (macOS) |
| `abi/` | Convenzioni di chiamata guest |
| `runtime/` | Sessioni CPU e budget di carico |
| `os/` | Modelli Windows, Linux, Android e Darwin |

Per i contratti verificati, `auto` sceglie il backend hardware dell’host quando l’ISA corrisponde e Unicorn altrimenti. L’hardware non disponibile è un errore, e l’esecuzione non cambia mai backend dopo un effetto. KVM Linux ARM64 e WHP Windows ARM64 hanno ancora lacune di convalida.

Vedere [esecuzione CPU](cpu-execution.md), [emulazione](emulation.md), [emulazione di processo guest](process-emulation.md), [ambienti di processo macOS/iOS](darwin-emulation.md), [HVF macOS](macos-hvf.md) ed [emulazione driver Windows](driver-emulation.md). Vedere anche il [debug remoto](../remote-debugging.md), l’[emulazione nativa Android](../android-native-emulation.md), i [kernel GKI Android rilasciati](android-gki-kernels.md), le [immagini e i moduli del kernel Linux e Android](../linux-kernel.md), i [moduli di runtime](runtime-modules.md), lo [spacchettamento](unpack.md), la [pianificazione dei driver](driver-scheduling.md) e l’[ispezione offline dei salvataggi QEMU](../qemu-save-snapshot.md).

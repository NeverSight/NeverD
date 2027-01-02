**Lingue**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← Progetto NeverD](project.md)

# Documentazione NeverD

Panoramica, build e CLI sono nel README del repository. I riferimenti di design e test per i contributor sono raccolti qui.

Installare o aggiornare la CLI autonoma su Linux o macOS con `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. In Windows PowerShell usare `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Fissare `NEVERD_CHANNEL=stable` o `NEVERD_VERSION=v3389.0.1`, poi eseguire `neverd update`. A partire dalla versione nightly `v3389.0.1-nightly.20270101`, la CLI autonoma per macOS è firmata con Developer ID e autenticata da Apple (notarizzazione). L’installazione con `curl ... | sh` usa `neverd-<version>-cli-macos-arm64.tar.xz`, mentre `neverd-<version>-cli-macos-arm64.zip` è disponibile per il download manuale. Le installazioni con `curl ... | sh` funzionano direttamente e uno ZIP scaricato manualmente con un browser non richiede più `xattr`, perché macOS verifica online la notarizzazione al primo avvio. I pacchetti CLI non includono il database delle firme su nessuna piattaforma; il database viene scaricato quando serve. Il pacchetto CLI include anche l’area di lavoro da terminale di Harness e il runtime necessario. Eseguire `neverd-harness-tui` o il suo alias breve `ndh-tui` per aprirla.

**Installazione della versione desktop.** Scaricare i pacchetti desktop da [GitHub Releases](https://github.com/NeverSight/NeverD/releases). A partire dalla versione nightly `v3389.0.1-nightly.20270101`, macOS offre due pacchetti desktop:

- **Firmato e autenticato da Apple (consigliato):** `neverd-<version>-macos-arm64.pkg` è firmato con Developer ID e autenticato da Apple. Installarlo direttamente, senza avvisi di Gatekeeper e senza eseguire `xattr`. Non include il voluminoso database delle firme. La prima volta che si applicano le firme, l’ambiente desktop propone di scaricare il database da GitHub in `~/Library/Application Support/NeverD/signature`; è necessaria una connessione a Internet. Se `NEVERD_SIGNATURE_DIR` indica una directory contenente un database delle firme esistente, NeverD può leggerlo da lì.
- **Non firmato:** `neverd-<version>-macos-arm64.tar.xz` non è firmato, ma include il database delle firme e quindi funziona offline. Prima del primo avvio, eseguire `xattr -dr com.apple.quarantine <path>`.

Su Linux e Windows, i pacchetti desktop completi continuano a includere il database delle firme.

**Installazione su Windows.** Scegliere `<arch>` = `x64` o `arm64` in base al proprio computer. Entrambi i pacchetti desktop includono il database delle firme.

- **Programma di installazione (consigliato):** Eseguire `neverd-<version>-windows-<arch>-setup.exe`. Per impostazione predefinita richiede i permessi di amministratore e installa NeverD per tutti gli utenti in `%ProgramFiles%\NeverD`. In alternativa, è possibile installarlo solo per l'utente corrente in `%LOCALAPPDATA%\Programs\NeverD`. Crea collegamenti nel menu Start per NeverD e NeverD Harness e, per impostazione predefinita, collegamenti sul desktop e una voce PATH per gli strumenti da riga di comando. Il sistema di aggiornamento integrato usa il nuovo pacchetto di installazione per aggiornare automaticamente la versione installata. È anche possibile eseguire manualmente il nuovo programma di installazione per aggiornare l'installazione esistente. Per disinstallare, usare Impostazioni di Windows → App; i dati utente in AppData vengono conservati.
- **ZIP portabile:** Estrarre l'intero contenuto di `neverd-<version>-windows-<arch>.zip` in una cartella vuota ed eseguire `bin\neverd-gui.exe` o `bin\neverd-harness-gui.exe`. Il file ZIP non crea collegamenti.
- **CLI con PowerShell:** Installare solo gli strumenti da riga di comando autonomi, incluso l'ambiente di lavoro nel terminale, con `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

I pacchetti Windows attualmente non sono firmati. Al primo avvio di un programma di installazione scaricato tramite browser, Windows SmartScreen potrebbe mostrare un avviso relativo a un autore sconosciuto. Selezionare una sola volta **Ulteriori informazioni → Esegui comunque**. Le applicazioni installate non mostrano nuovamente questo avviso. L'installazione della CLI con il comando PowerShell non attiva SmartScreen.

**Supporto mobile (CLI sperimentale):** `neverd mobile` recupera Java da APK, DEX e smali [Android](android.md), e C nativo e sorgenti Objective-C/Swift supportati da IPA, `.app` e Mach-O [iOS](ios.md). I report JSON descrivono risultati e copertura. Iniziare dalla [panoramica mobile](mobile.md), poi consultare le guide di piattaforma per comandi e limiti.

Le guide inglesi sono direttamente in `docs/`. Le traduzioni sono raggruppate in `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/` e `zh-TW/`. Ogni directory contiene l’indice `README.md`, la panoramica `project.md`, guide tematiche, `CONTRIBUTING.md`, `ATTRIBUTION.md` e `roadmap.md`. Le immagini condivise sono in `assets/`.

| Documento | Descrizione |
|-----------|-------------|
| [README (italiano)](project.md) | Panoramica, avvio rapido, build, SDK, CLI |
| [Contribuire](CONTRIBUTING.md) | Ambiente, profili di build, workflow, stile e requisiti PR |
| [Architettura](architecture.md) | Percorsi IR, confini dei componenti, lifting strict, profondità del supporto e punti di modifica |
| [Dettagli di architettura](architecture-details.md) | Contratti di istruzioni, formati e backend dietro la guida all’architettura |
| [Principi di implementazione](../development-principles.md) | Validazione, proprietà degli errori e difese speculative per implementazione e revisione |
| [Riferimento delle istruzioni](../instruction-reference.md) | Spiegazioni locali, senza modello, delle istruzioni macchina nelle 11 lingue dell’interfaccia |
| [Riferimento IR](../ir-reference.md) | Spiegazioni locali, senza modello, delle operazioni LowIR e MedIR |
| [Argomenti interi ampi senza prototipo C](../neverd-highc-unprototyped-arguments.md) | Conservare il portatore intero completo quando HighC ripiega su una chiamata senza prototipo |
| [Continuazioni terminali comuni](../neverd-highir-common-terminal-continuations.md) | Condividere continuazioni terminali HighIR equivalenti dopo un prefisso facoltativo |
| [Basi di indirizzo protette](../neverd-highir-guarded-address-bases.md) | Nominare una base di indirizzo decodificata quando una guardia la confronta già con zero |
| [Destinazioni di chiamata indiretta condivise](../neverd-highir-shared-indirect-call-targets.md) | Conservare una destinazione di chiamata indiretta calcolata ancora usata da guardie o argomenti |
| [Uguaglianza XOR letterale](../neverd-mba-literal-xor-equality.md) | Invertire uno XOR letterale in un’uguaglianza a larghezza fissa, operandi appiattiti inclusi |
| [Consumatori di flag osservati](../neverd-mba-observed-flag-consumers.md) | Proiettare una singola finestra di flag osservata nel semplificatore MBA condiviso |
| [Uscite strutturate in HighC e LLVMC](../neverd-structured-exception-exits.md) | Leggere guardie, cicli e uscite di ambito di eccezione nel C strutturato |
| [Contratti semantici x87](../x87-semantics.md) | Riconoscimento delle istruzioni, rappresentazione, comportamento numerico, interrogazioni di capacità e limiti attuali |
| [Inventario delle capacità x87](../x87-capabilities.md) | Inventario generato dei percorsi x87 implementati, della precisione numerica e dello stato architetturale |
| [Ispettore oggetti](object-inspector.md) | Campi su disco, intervalli fisici e copie verificate tramite CLI, ambiente di lavoro e SDK |
| [Confronto di binari](../binary-diff.md) | Confronto strutturale di funzioni, blocchi e istruzioni native e report salvati |
| [Grafi di confronto delle versioni](../binary-diff-lineage.md) | Combinare i report `.nddiff` salvati in un grafo di versioni senza i binari originali |
| [Corpus di funzioni offline](../function-corpus.md) | Coppie di funzioni ELF con ingresso noto, viste SDK in sola lettura e controlli di esecuzione indipendenti |
| [Patch da sorgenti e oggetti nativi](source-patching.md) | Compilatori, oggetti nativi, associazioni, eccezioni, transazioni e profili verificati |
| [Contratti dei patch da sorgente](../source-patching-details.md) | Cronologia di compilatore, associazioni e convalida dietro la guida ai patch da sorgente |
| [Analisi di sicurezza dei modelli offline](model-scan.md) | GGUF, frammenti Safetensors, template associati, struttura ONNX e modelli locali di riferimento |
| [Analisi Web offline](web-analysis.md) | Ispezione C++ di artefatti, sorgenti, associazioni e mappe, criteri dei metadati, SDK e verifica attuale |
| [Riscritture primitive JavaScript](web-source-rewrite-profile.md) | Passaggi espliciti, verifiche di sostituzione locale, inversa esatta ed esportazione locale vincolata alla ricevuta |
| [Profilo Bun autonomo](web-bun-profile.md) | Estrazione delimitata di ELF, Mach-O a singola architettura e PE per x64/ARM64, intervalli originali e provenienza dei campioni fissati |
| [Profilo di estrazione ASAR](web-asar-profile.md) | Associazione delle acquisizioni interne ed esterne, stati di integrità, utilizzatori dei membri e dipendenza Unicode nativa |
| [Profilo di evidenza Electron](web-electron-profile.md) | Percorsi di ingresso acquisiti, ambito di manifesti e sorgenti, evidenza di finestre e bridge, canali IPC candidati |
| [Profilo sorgente HTML](web-html-profile.md) | Inventario limitato degli script in C++, riferimenti locali acquisiti e ancore originali dei sorgenti incorporati |
| [Analisi MIPS](mips.md) | Profili ELF MIPS32/64, delay slot, ABI intero, validazione ed esempio firmware TP-Link |
| [RISC-V e PowerPC](riscv-powerpc.md) | Profili ELF, EFI e moduli RISC-V e PowerPC, validazione e limiti attuali |
| [SPARC](../sparc.md) | Sottoinsieme intero ELF SPARC32 e SPARC64, delay slot e finestre di registri |
| [Xtensa](../xtensa.md) | Immagini ELF Xtensa e app ESP, finestre di registri, pool di letterali e limiti attuali |
| [AVR](../avr.md) | Eseguibili ELF AVR a 8 bit, coppie di registri, frame di stack e memoria di programma |
| [Cartucce Game Boy Advance](../game-boy-advance.md) | Riconoscimento di cartuccia lineare e multiboot esplicito, I/O di cartuccia che mantiene dinamiche le letture GPIO, ingresso ARM/Thumb, ispezione dell’intestazione e ID delle librerie di salvataggio |
| [Motorola 68000](architecture-details.md#motorola-68000) | Lifting intero sperimentale e output C per oggetti ELF 68000 big-endian, eseguibili statici e cartucce lineari Mega Drive. Le immagini piatte consentono anche la scelta esplicita di 68010 o 68020 |
| [Cell SPU](architecture-details.md#cell-spu) | Supporto sperimentale per immagini ELF32 statiche big-endian in memoria locale. L’output C copre operazioni intere e in virgola mobile. L’accesso al dispositivo richiede helper esterni |
| [Moduli NE a 16 bit](../ne.md) | Elenchi NE segmentati, output C delle routine e limiti attuali |
| [Test](testing.md) | Suite, fixture generate, roundtrip Unicorn e comandi incrementali |
| [Dettagli dei test](testing-details.md) | Copertura delle suite, fixture e evidenze di validazione dietro la guida ai test |
| [Ambiente desktop](gui.md) | Disposizione da disassemblatore classico, worker separato, database di progetto, localizzazione e connessioni MCP |
| [Correzioni del frame di stack](../gui-stack-frame.md) | Layout compatto e completo dello stack, locali puntatore, allineamento e correzioni di frame del progetto |
| [Array, allineamento e operandi enum](../gui-data-presentation.md) | Modifiche di creazione array, creazione allineamento e operando enum nell’ambiente desktop |
| [Navigazione per istruzioni](../gui-instruction-navigation.md) | Ricerca di immediati e sequenze di istruzioni, ispezione di una singola istruzione e navigazione dei registri fisici |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Conversazioni di progetto, protocolli dei modelli, analisi delegata, memoria portabile e plugin di chat GUI |
| [Centro strumenti e gateway MCP di Harness](harness-tools.md) | Catalogo comune per server MCP locali e plugin di processo, con autorizzazioni separate per Harness e i client esterni |
| [Architettura di Harness e dell’ambiente di lavoro](harness-architecture.md) | Indagini su più oggetti, verifica delle evidenze e revisione delle modifiche nel progetto attivo |
| [Sezioni dell’immagine di analisi](analysis-sections.md) | Aggiunta di codice e dati materializzati tramite ABI C, worker, CLI e ambiente di lavoro; viste native e persistenza del progetto |
| [Riconoscimento delle librerie](library-recognition.md) | Identità STL, ATL/MFC, COM e libc con evidenze, profili e compressione reversibile del codice C |
| [Selezione automatica delle firme](signature-selection.md) | Selezione dei pacchetti FLIRT inclusi per `sigs --auto`, l’SDK e il workbench |
| [Librerie di tipi Microsoft Windows](../microsoft-windows-types.md) | Generare librerie di tipi utente e kernel di Windows da SDK/WDK conservando la priorità delle dichiarazioni |
| [Date riproducibili delle librerie di tipi](../type-generation-reproducibility.md) | `SOURCE_DATE_EPOCH` per le date di avviso delle librerie di tipi generate |
| [Validazione del desktop](gui-qualification.md) | Misure GUI, limiti del packaging e validazione delle piattaforme ancora necessaria |
| [Recupero del sorgente da interpreti](interpreter-recovery.md) | Specializzazione sperimentale `--devirtualize`, controlli CLI, contratto di esecuzione, evidenze e limiti; proposte di prova per cicli annidati; budget di scoperta espliciti e API C versionata; API di prova esatta dal codice nativo a LLVM |
| [Ricostruzione delle eccezioni Windows](windows-exception-reconstruction.md) | Matrice di supporto SEH/C++, contratto IR, regole di patch nativo e validazione PE |
| [Esecuzione CPU e ambienti guest](emulation.md) | Scelta del backend, ambienti ospiti, verifica nativa e limiti attuali |
| [Esecuzione CPU](cpu-execution.md) | Configurazione, capacità, disponibilità dei backend ed esiti tipizzati |
| [Debug remoto](../remote-debugging.md) | Guidare un programma sotto uno stub remoto GDB come gdbserver, lldb-server o QEMU |
| [Ispezione offline dei salvataggi QEMU](../qemu-save-snapshot.md) | Leggere un salvataggio libvirt completato per i campi CPU/APIC catturati, lo stato del dispositivo selezionato e letture RAM limitate |
| [Prove bitvector](solver.md) | Prove Z3 opzionali, sintesi verificata, test indipendenti ed export |
| [Immagini e moduli del kernel Linux e Android](../linux-kernel.md) | Formati di avvio, recupero dei simboli, esportazioni del kernel, collegamento dei moduli, chiamate scalari limitate su i386 e chiamate limitate su x86-64 e arm64 |
| [Kernel Android GKI pubblicati](android-gki-kernels.md) | Contratti di processo, I/O e moduli dei GKI Android 5.10–6.18 pubblicati |
| [Emulazione dei processi guest](process-emulation.md) | Profilo Linux ELF, avvio, servizi, limiti e test |
| [Contratti di rete Linux offline](../linux-network-contracts.md) | Input espliciti di resolver, TCP/UDP, poll ed epoll per i carichi dei processi guest |
| [Osservazioni live dei processi Linux](../linux-live-proc.md) | Viste proc limitate sul processo modellato, incluse mappe, task e collegamenti live dei descrittori |
| [Transazioni esplicite dei dispositivi Linux](../linux-device-contracts.md) | Transazioni ioctl possedute da un descrittore e snapshot di mapping in sola lettura forniti come input di analisi |
| [Emulazione nativa Android](../android-native-emulation.md) | Profili limitati di librerie native API 28, input espliciti e errori osservabili |
| [Snapshot delle applicazioni Android](../android-application-runtime.md) | Input di applicazione, class loader e runtime JNI per carichi nativi Android limitati |
| [Lettori di log Android](../android-log-reader.md) | Snapshot liblog espliciti, scritture di testo ed eventi e trascrizioni di abort |
| [Creazione di directory Android](../android-directory-creation.md) | Provider limitato di directory tmpfs noatime per snapshot espliciti dei genitori |
| [Ambienti di processo macOS/iOS](darwin-emulation.md) | Avvio Mach-O, piattaforme dispositivo e simulatore, servizi Darwin e regole delle pagine |
| [macOS HVF](macos-hvf.md) | Esecuzione hardware con la ISA dell’host, autorizzazioni di firma, packaging e verifica |
| [Emulazione dei driver Windows](driver-emulation.md) | Ciclo WDM/KMDF x64 limitato, richieste, scenari hardware, SEH, sottoinsiemi PnP, selezione backend e limiti |
| [Scheduling preemptive dei driver](driver-scheduling.md) | Preemption deterministica e tempo virtuale opzionali per i driver Windows x64 |
| [Analisi della sicurezza della memoria](memory-safety.md) | Analisi di vita dell’heap e overflow di copia: contratto di identità per formato, catalogo sink/source, verdetti, budget e schema JSON |
| [Scansione nativa della sicurezza della memoria](memory-safety-scan.md) | Comandi CLI e workbench per durata, inizializzazione, limiti e stringhe di formato |
| [SDK per plugin di processo](process-plugin-sdk.md) | Helper Python autonomo, protocollo ed esempi indipendenti |
| [Livello Tools](tools-layer.md) | Chiamate esatte, passi congelati del consumatore e registri operativi |
| [Plugin di processo GUI](gui-plugins.md) | Gestore, posizione nei menu, risultati e protocollo dei fornitori |
| [Host NPH per plugin di processo](plugin-host.md) | Proprietari condivisi, ammissione attività, protocollo e durata dei processi |
| [Plugin nativi](plugins.md) | ABI del descrittore C puro, callback ed eventi, flusso di build/link, rilevamento e regole di compatibilità |
| [Recupero degli artefatti Java](jvm-recovery.md) | Versioni dei file di classe, selezione nei JAR, IR tipizzata e ricostruzione dei metodi Java |
| [Recupero degli artefatti Python](python-recovery.md) | Versioni di CPython, componenti PyInstaller, analisi nativa e convalida del sorgente |
| [Recupero dei sorgenti Lua](lua-recovery.md) | Recupero dei sorgenti Lua, LuaJIT e Luau e limiti attuali |
| [WebAssembly](../wasm.md) | Decompilare i moduli binari WebAssembly in C, con i limiti attuali |
| [Assembly .NET](../cil.md) | Decompilare i metodi di assembly CLI in C, con i limiti attuali |
| [Profili bytecode esterni](../bytecode-profiles.md) | Linguaggi di istruzioni indicati dal chiamante, profili di codifica e osservazioni limitate |
| [Plugin Python](python-plugins.md) | Sviluppo, API di sessione ed eventi, isolamento, test e pubblicazione |
| [Plugin di architettura](architecture-plugins.md) | Aprire un file con Zenella incluso o registrare Tiny8 per vedere il disassemblato, il grafo di controllo e lo pseudocodice con F5 |
| [Panoramica mobile](mobile.md) | CLI sperimentale Android/iOS, input, output, report e limiti |
| [Ricostruzione Java per Android](android.md) | APK (incluso multidex), DEX, file/directory smali → Java; CLI, report JSON, risoluzione dei problemi, limiti e verifica |
| [Recupero dei sorgenti iOS](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → C nativo e sorgenti Objective-C/Swift supportati; layout, CLI/export, copertura JSON, limiti e prove eseguibili |
| [Decompilazione EVM](evm.md) | Input, hardfork, IR a stadi, ABI host C/LLVM, ricostruzione Solidity e limiti |
| [Decompilazione Solana SBF](sbf.md) | SBF v0-v4, LLVM IR, output C/Rust, verifica e limiti noti |
| [Qualificazione del corpus Solana SBF fissato](../sbf-corpus.md) | Inventario autenticato dei programmi, registro delle evidenze CALLX e comandi di qualificazione |
| [Roadmap](roadmap.md) | Stato: formati nativi, EVM e Solana SBF implementati |
| Documentazione tradotta | I collegamenti linguistici in alto aprono l’indice e la panoramica di ogni lingua |
| [Spacchettamento degli eseguibili compressi](unpack.md) | Recupero di immagini PE32+ compresse osservando un processo ospite limitato: regole di ingresso, immagine ricostruita, identificazione e limiti |
| [Moduli espliciti ed esecuzione persistente](runtime-modules.md) | File binari e di debug forniti dal chiamante, mapping guest transazionali ed esecuzione a righe JSON |

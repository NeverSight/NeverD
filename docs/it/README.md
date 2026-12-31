**Lingue**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: f871d2af72ddf34a8ad81733e376b47f918cd7c4c1d4f72f6806e99e245e1bae -->

[← Progetto NeverD](project.md)

# Documentazione NeverD

Panoramica, build e CLI sono nel README del repository. I riferimenti di design e test per i contributor sono raccolti qui.

Installare o aggiornare la CLI autonoma su Linux o macOS con `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. In Windows PowerShell usare `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Fissare `NEVERD_CHANNEL=stable` o `NEVERD_VERSION=v3389.0.1`, poi eseguire `neverd update`. Il pacchetto CLI per macOS non è firmato; se Gatekeeper blocca `neverd`, eseguire `xattr -dr com.apple.quarantine ~/.neverd`.

**Supporto mobile (CLI sperimentale):** `neverd mobile` recupera Java da APK, DEX e smali [Android](android.md), e C nativo e sorgenti Objective-C/Swift supportati da IPA, `.app` e Mach-O [iOS](ios.md). I report JSON descrivono risultati e copertura. Iniziare dalla [panoramica mobile](mobile.md), poi consultare le guide di piattaforma per comandi e limiti.

Le guide inglesi sono direttamente in `docs/`. Le traduzioni sono raggruppate in `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/` e `zh-TW/`. Ogni directory contiene l’indice `README.md`, la panoramica `project.md`, guide tematiche, `CONTRIBUTING.md`, `ATTRIBUTION.md` e `roadmap.md`. Le immagini condivise sono in `assets/`.

| Documento | Descrizione |
|-----------|-------------|
| [README (italiano)](project.md) | Panoramica, avvio rapido, build, SDK, CLI |
| [Contribuire](CONTRIBUTING.md) | Ambiente, profili di build, workflow, stile e requisiti PR |
| [Architettura](architecture.md) | Percorsi IR, confini dei componenti, lifting strict, profondità del supporto e punti di modifica |
| [Ispettore oggetti](object-inspector.md) | Campi su disco, intervalli fisici e copie verificate tramite CLI, ambiente di lavoro e SDK |
| [Patch da sorgenti e oggetti nativi](source-patching.md) | Compilatori, oggetti nativi, associazioni, eccezioni, transazioni e profili verificati |
| [Analisi di sicurezza dei modelli offline](model-scan.md) | GGUF, frammenti Safetensors, template associati, struttura ONNX e modelli locali di riferimento |
| [Analisi Web offline](web-analysis.md) | Ispezione C++ di artefatti, sorgenti, associazioni e mappe, criteri dei metadati, SDK e verifica attuale |
| [Riscritture primitive JavaScript](web-source-rewrite-profile.md) | Passaggi espliciti, verifiche di sostituzione locale, inversa esatta ed esportazione locale vincolata alla ricevuta |
| [Profilo Bun autonomo](web-bun-profile.md) | Estrazione delimitata di ELF, Mach-O a singola architettura e PE per x64/ARM64, intervalli originali e provenienza dei campioni fissati |
| [Profilo di estrazione ASAR](web-asar-profile.md) | Associazione delle acquisizioni interne ed esterne, stati di integrità, utilizzatori dei membri e dipendenza Unicode nativa |
| [Profilo di evidenza Electron](web-electron-profile.md) | Percorsi di ingresso acquisiti, ambito di manifesti e sorgenti, evidenza di finestre e bridge, canali IPC candidati |
| [Profilo sorgente HTML](web-html-profile.md) | Inventario limitato degli script in C++, riferimenti locali acquisiti e ancore originali dei sorgenti incorporati |
| [Analisi MIPS](mips.md) | Profili ELF MIPS32/64, delay slot, ABI intero, validazione ed esempio firmware TP-Link |
| [Test](testing.md) | Suite, fixture generate, roundtrip Unicorn e comandi incrementali |
| [Ambiente desktop](gui.md) | Disposizione da disassemblatore classico, worker separato, database di progetto, localizzazione e connessioni MCP |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Conversazioni di progetto, protocolli dei modelli, analisi delegata, memoria portabile e plugin di chat GUI |
| [Centro strumenti e gateway MCP di Harness](harness-tools.md) | Catalogo comune per server MCP locali e plugin di processo, con autorizzazioni separate per Harness e i client esterni |
| [Architettura di Harness e dell’ambiente di lavoro](harness-architecture.md) | Indagini su più oggetti, verifica delle evidenze e revisione delle modifiche nel progetto attivo |
| [Sezioni dell’immagine di analisi](analysis-sections.md) | Aggiunta di codice e dati materializzati tramite ABI C, worker, CLI e ambiente di lavoro; viste native e persistenza del progetto |
| [Riconoscimento delle librerie](library-recognition.md) | Identità STL, ATL/MFC, COM e libc con evidenze, profili e compressione reversibile del codice C |
| [Validazione del desktop](gui-qualification.md) | Misure GUI, limiti del packaging e validazione delle piattaforme ancora necessaria |
| [Recupero del sorgente da interpreti](interpreter-recovery.md) | Specializzazione sperimentale `--devirtualize`, controlli CLI, contratto di esecuzione, evidenze e limiti; proposte di prova per cicli annidati; budget di scoperta espliciti e API C versionata; API di prova esatta dal codice nativo a LLVM |
| [Ricostruzione delle eccezioni Windows](windows-exception-reconstruction.md) | Matrice di supporto SEH/C++, contratto IR, regole di patch nativo e validazione PE |
| [Esecuzione CPU e ambienti guest](emulation.md) | Scelta del backend, ambienti ospiti, verifica nativa e limiti attuali |
| [Esecuzione CPU](cpu-execution.md) | Configurazione, capacità, disponibilità dei backend ed esiti tipizzati |
| [Prove bitvector](solver.md) | Prove Z3 opzionali, sintesi verificata, test indipendenti ed export |
| [Immagini e moduli del kernel Linux e Android](../linux-kernel.md) | Formati di avvio, recupero dei simboli, esportazioni del kernel, collegamento dei moduli e chiamate limitate su x86-64 e arm64 |
| [Emulazione dei processi guest](process-emulation.md) | Profilo Linux ELF, avvio, servizi, limiti e test |
| [Ambienti di processo macOS/iOS](darwin-emulation.md) | Avvio Mach-O, piattaforme dispositivo e simulatore, servizi Darwin e regole delle pagine |
| [macOS HVF](macos-hvf.md) | Esecuzione hardware con la ISA dell’host, autorizzazioni di firma, packaging e verifica |
| [Emulazione dei driver Windows](driver-emulation.md) | Ciclo WDM/KMDF x64 limitato, richieste, scenari hardware, SEH, sottoinsiemi PnP, selezione backend e limiti |
| [Analisi della sicurezza della memoria](memory-safety.md) | Analisi di vita dell’heap e overflow di copia: contratto di identità per formato, catalogo sink/source, verdetti, budget e schema JSON |
| [SDK per plugin di processo](process-plugin-sdk.md) | Helper Python autonomo, protocollo ed esempi indipendenti |
| [Livello Tools](tools-layer.md) | Chiamate esatte, passi congelati del consumatore e registri operativi |
| [Plugin di processo GUI](gui-plugins.md) | Gestore, posizione nei menu, risultati e protocollo dei fornitori |
| [Host NPH per plugin di processo](plugin-host.md) | Proprietari condivisi, ammissione attività, protocollo e durata dei processi |
| [Plugin nativi](plugins.md) | ABI del descrittore C puro, callback ed eventi, flusso di build/link, rilevamento e regole di compatibilità |
| [Recupero degli artefatti Java](jvm-recovery.md) | Versioni dei file di classe, selezione nei JAR, IR tipizzata e ricostruzione dei metodi Java |
| [Recupero degli artefatti Python](python-recovery.md) | Versioni di CPython, componenti PyInstaller, analisi nativa e convalida del sorgente |
| [Plugin Python](python-plugins.md) | Sviluppo, API di sessione ed eventi, isolamento, test e pubblicazione |
| [Plugin di architettura](architecture-plugins.md) | Aprire un file con Zenella incluso o registrare Tiny8 per vedere il disassemblato, il grafo di controllo e lo pseudocodice con F5 |
| [Panoramica mobile](mobile.md) | CLI sperimentale Android/iOS, input, output, report e limiti |
| [Ricostruzione Java per Android](android.md) | APK (incluso multidex), DEX, file/directory smali → Java; CLI, report JSON, risoluzione dei problemi, limiti e verifica |
| [Recupero dei sorgenti iOS](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → C nativo e sorgenti Objective-C/Swift supportati; layout, CLI/export, copertura JSON, limiti e prove eseguibili |
| [Decompilazione EVM](evm.md) | Input, hardfork, IR a stadi, ABI host C/LLVM, ricostruzione Solidity e limiti |
| [Decompilazione Solana SBF](sbf.md) | SBF v0-v4, LLVM IR, output C/Rust, verifica e limiti noti |
| [Roadmap](roadmap.md) | Stato: formati nativi, EVM e Solana SBF implementati |
| Documentazione tradotta | I collegamenti linguistici in alto aprono l’indice e la panoramica di ogni lingua |
| [Spacchettamento degli eseguibili compressi](unpack.md) | Recupero di immagini PE32+ compresse osservando un processo ospite limitato: regole di ingresso, immagine ricostruita, identificazione e limiti |

- [Moduli espliciti ed esecuzione persistente](runtime-modules.md)

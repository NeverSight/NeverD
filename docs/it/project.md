**Lingue**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**Motore di analisi binaria e decompilazione pensato per l’IA, con lifting 1:1 basato su LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; SDK C + Python

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#compilazione)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-e-plugin)

[Documentazione](README.md) · [Android](android.md) · [iOS](ios.md) · [Roadmap](roadmap.md) · [Contribuire](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## Uso consentito

L’ingegneria inversa assistita dall’IA è ormai in grado di ricostruire le protezioni di un software client con una fedeltà sufficiente a pubblicare un aggiramento riproducibile, e questo rende più difficile la difesa di chi mantiene quei client. Per tutelare l’ecosistema della sicurezza dei software client, non usare NeverD per pubblicare metodi, codice o analisi che aggirano, disattivano o distruggono le protezioni di un software client.

Nelle attività legate alla sicurezza, usa NeverD solo per l’analisi di malware o di Claude Code. Non usarlo per accedere abusivamente a un sistema, interrompere o distruggere un servizio, rubare dati o credenziali, né per compromettere in altro modo la sicurezza delle reti. Devi rispettare le leggi applicabili e sei responsabile delle conseguenze di un uso improprio; gli autori e i collaboratori non ne rispondono.

NeverD è distribuito con licenza [GNU AGPL versione 3](../../LICENSE). Questo avviso non modifica tale licenza, incluse l’esclusione di garanzia e la limitazione di responsabilità.

<!-- i18n-section: overview -->

## Panoramica

NeverD è un motore di analisi e decompilazione per codice nativo e smart contract, basato sul **lifting 1:1 a livello di istruzione**: la semantica è scritta a mano, quindi ogni istruzione supportata conserva nell’output il proprio comportamento osservabile. Carica **PE**, **ELF**, **Mach-O**, bytecode **EVM** legacy e programmi Solana **SBF**, e produce **LLVM IR**, **C**, **Rust** per SBF, **Solidity** per EVM oppure, sui target nativi, un **binario riscritto**. Il codice nativo viene decodificato con [Capstone](https://www.capstone-engine.org/); EVM e SBF usano decoder dedicati, specifici per versione, e un IR a stadi.

- **Fallisce in modo esplicito** — la modalità rigorosa è attiva di default: un’istruzione senza implementazione di lifting solleva l’eccezione `UnliftedInstruction`; non viene mai saltata, indovinata né sostituita in silenzio con un `NOP`.
- **Una pipeline, più output** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → PE / ELF / Mach-O riscritto (trampolini di sezione o sovrascrittura sul posto).
- **Pensato per l’IA e per gli integratori** — CLI, integratori e agenti condividono un unico motore, **`libneverd`**, tramite un’API C pura con errori deterministici e output strutturato in C, LLVM IR e JSON. Nessuno di loro si collega direttamente a Capstone, LLVM o al C++ interno.
- **Strumenti di analisi** — informazioni di debug, firme, plugin e passaggi di offuscamento opzionali.
- **Esecuzione guest** — processi limitati, librerie native Android, [funzioni e moduli del kernel Linux e Android](../linux-kernel.md) e driver Windows x64 vengono eseguiti su Unicorn (esecuzione software x64/ARM64) oppure, su host compatibili, su KVM (Linux), WHP (Windows) o HVF (macOS). Vedi [Esecuzione CPU e ambienti guest](emulation.md).

<!-- i18n-section: supported-targets -->

## Target supportati

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

Ogni cella è implementata, anche se la profondità di integrazione varia; vedi la [matrice di copertura dell’architettura](architecture.md#support-and-test-depth). Mach-O i386 usa oggetti rilocabili thin (a singola architettura) perché le versioni attuali di macOS non sono più in grado di collegare i vecchi eseguibili i386. Una libreria statica (`.a` o `.lib`) si carica un membro oggetto alla volta, scelto con `--archive-member`. I programmi e le librerie PlayStation Vita non cifrati (SELF o ELF) si caricano come codice ARM32, e le funzioni di sistema che importano ricevono i loro nomi pubblicati.

Gli altri target hanno ciascuno una propria guida:

| Target | Ambito | Guida |
|--------|--------|-------|
| **MIPS** ELF | Disassemblaggio, recupero del CFG, output C e LLVM. Le funzioni ammesse si ricompilano in ELF rilocabile, e `neverd patch --relink` ricostruisce eseguibili a indirizzo fisso, PIE e librerie condivise. I file R5900 della PlayStation 2 (EABI, n32 e o32) si decompilano con il nucleo intero, le moltiplicazioni dell’Emotion Engine e i caricamenti e salvataggi a 128 bit. | [MIPS](mips.md) |
| **RISC-V** ELF, UEFI PE, immagine applicativa ESP | Sperimentale. ELF supporta RV32 (ILP32, ILP32D) e RV64 (LP64, LP64D) little-endian con le estensioni M, A, C e alcune funzionalità Zba, Zbb, Zbs, Zbkb, Zcb, Zicond, Zicntr, Zihpm e Zicsr. Le immagini EFI collegate per RV32 e RV64 usano l'ABI per gli interi con M, A, C e Zicsr. Le immagini applicative di ESP32-C2, ESP32-C3, ESP32-C6 ed ESP32-H2 si caricano come RV32IMC o RV32IMAC con l'ABI per gli interi. | [RISC-V e PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF, modulo Wii U | Sperimentale. PPC32 System V e PPC64 ELFv1 / ELFv2, big-endian e little-endian: un sottoinsieme di istruzioni intere scalari, la virgola mobile scalare su PPC32, le istruzioni con prefisso di POWER10 e parte di VMX. I programmi e le librerie Wii U (RPX, RPL) vengono caricati come PPC32. | [RISC-V e PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | Sperimentale. SPARC32 (V8, V8+) e SPARC64 (V9), big-endian: un sottoinsieme di istruzioni intere con delay slot, finestre di registri, import PLT e codice indipendente dalla posizione di GCC. | [SPARC](../sparc.md) |
| **Xtensa** ELF, immagine applicativa ESP | Sperimentale. Codice little-endian ESP32 ed ESP8266 con le ABI a finestre e CALL0, e immagini applicative di ESP32, ESP32-S2 ed ESP32-S3: finestre di registri, literal pool, cicli a overhead zero, virgola mobile a precisione singola, operazioni atomiche e i registri propri del processore. | [Xtensa](../xtensa.md) |
| **AVR** ELF | Sperimentale. Eseguibili per microcontrollori AVR a 8 bit dei core da avr2 ad avr6, come li collegano avr-gcc e Clang: operazioni a 16 bit su coppie di registri, stack frame, flag, istruzioni di salto condizionato e memoria di programma. | [AVR](../avr.md) |
| Cartuccia per **Game Boy Advance** | Sperimentale. Rilevamento dell’intestazione, mappatura della ROM e analisi del codice ARM/Thumb raggiungibile. | [Analisi delle cartucce](../game-boy-advance.md) |
| **Motorola 68000** ELF e binari piatti | Conversione sperimentale delle istruzioni su interi in IR e generazione di C per file oggetto big-endian, eseguibili statici e cartucce Mega Drive con mappatura lineare. Per i binari piatti si può scegliere anche il 68010 o il 68020. | [Analisi del 68000](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | Supporto sperimentale per immagini ELF32 big-endian con collegamento statico nella memoria locale. Il codice C copre le operazioni intere e in virgola mobile. L’accesso ai dispositivi richiede funzioni esterne. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Tutti i 150 opcode assegnati fino a Fusaka → LLVM `i256`, C23 `_BitInt(256)` e Solidity. | [EVM](evm.md) |
| **Solana SBF** | Programmi ELF v0–v4 → LLVM, C11 portabile e Rust sicuro. | [Solana SBF](sbf.md) |
| **Android / iOS** | `neverd mobile` sperimentale: APK, DEX e smali → Java; IPA, `.app` e Mach-O → C, Objective-C e Swift; report JSON. | [Panoramica](mobile.md), [Android](android.md), [iOS](ios.md) |

RISC-V, PowerPC, SPARC, Xtensa e AVR supportano il lifting rigoroso, il recupero del CFG e l’output in C strutturato e LLVM; la riscrittura nativa non è ancora disponibile per questi target.

<!-- i18n-section: how-it-works -->

## Come funziona

```text
Binario (PE / ELF / Mach-O)
  → Loader + DebugInfo
  → Decodifica con Capstone
  → LowIR     NdOp indipendenti dall’architettura · CFG
  → MedIR     tipi · ABI · chiamate · memoria · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → binario

EVM (grezzo / hex / artefatto del compilatore)
  → normalizzazione del runtime + decodifica in base all’hardfork
  → EVM LowIR → EVM MedIR SSA a stack → EVM HighIR recuperato
       ├─ lift        → LLVM i256/i512 verificato
       └─ decompile   → C23 _BitInt(256) o ricostruzione Solidity

Solana SBF ELF (v0-v4)
  → loader legacy/strict specifico per versione + verificatore
  → SBF LowIR → MedIR normalizzato → SBF HighIR recuperato
       ├─ lift        → ABI di runtime LLVM i64 verificata
       └─ decompile   → C11 portabile o Rust stabile sicuro
```

| Fase | Ruolo |
|------|-------|
| **LowIR** | Circa 80 opcode `NdOp` + CFG |
| **MedIR** | Tipi, convenzioni di chiamata, modello di memoria, SSA |
| **HighIR** | Flusso di controllo strutturato (`if` / `while` / `for`) |
| **LLVM** | Ottimizzare, emettere C o generare codice macchina |

<!-- i18n-section: quick-start -->

## Avvio rapido

```bash
# Compilazione (la prima compilazione compila anche il fork di LLVM; vedi «Compilazione»)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Lift, decompilazione, patch
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# Ispezione
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## Installazione e aggiornamento della CLI

Installare o aggiornare la CLI autonoma su Linux o macOS:

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Installare o aggiornare la CLI autonoma in Windows PowerShell:

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Gli archivi ZIP della CLI e della versione desktop per Windows contengono `bin/` nella directory principale. Per l’installazione manuale, estrarre l’intero archivio in una cartella vuota dedicata a NeverD. Gli aggiornamenti sostituiscono questa cartella.

Il canale predefinito è nightly. Fissare un canale o un tag pubblicato con `NEVERD_CHANNEL=stable` o `NEVERD_VERSION=v3389.0.1`. Dopo l’installazione, `neverd update` scarica l’archivio CLI corrispondente a questa installazione.

Il pacchetto CLI include anche l’area di lavoro da terminale di Harness e il runtime necessario. Eseguire `neverd-harness-tui` o il suo alias breve `ndh-tui` per aprirla.

A partire dalla versione nightly `v3389.0.1-nightly.20270101`, la CLI autonoma per macOS è firmata con Developer ID e autenticata da Apple (notarizzazione). L’installazione con `curl ... | sh` usa `neverd-<version>-cli-macos-arm64.tar.xz`, mentre `neverd-<version>-cli-macos-arm64.zip` è disponibile per il download manuale. Le installazioni con `curl ... | sh` funzionano direttamente. Se si scarica manualmente lo ZIP con un browser, non è più necessario eseguire `xattr`: macOS verifica online la notarizzazione al primo avvio.

I pacchetti CLI non includono il database delle firme su nessuna piattaforma; il database viene scaricato quando serve.

**Con un assistente IA:** inserire il percorso visualizzato dopo `AI skill:` in una richiesta come questa:

> Leggi `<path-to-SKILL.md>` e mostrami come identificare il formato e l’architettura di un file binario con NeverD.

Se l’archivio è stato estratto manualmente, usare `bin/skills/neverd-cli/SKILL.md` nella directory di estrazione. Lasciare `references/` accanto al file. Il programma di installazione non registra la skill né modifica le impostazioni dell’assistente.

In modalità interattiva, `neverd update` mostra lo stesso percorso sullo standard error dopo aver sostituito l’installazione portatile. Se l’aggiornamento è stato eseguito con una versione precedente della CLI, il primo comando interattivo in modalità testo mostra il percorso una sola volta, purché l’archivio CLI corrispondente sia ancora nella cache degli aggiornamenti. L’output JSON, i reindirizzamenti, la CI e gli aggiornamenti non presidiati (`--yes` o `--apply`) non mostrano l’avviso né lo contrassegnano come già visualizzato.

<!-- i18n-section: building -->

## Compilazione

**Requisiti:** CMake ≥ 3.20 · Ninja · un compilatore C++20 · sottomoduli Git (inclusi il fork di LLVM e Capstone)

La prima build di NeverD compila anche il fork di LLVM dai sorgenti e richiede spesso 30–60 minuti; le compilazioni successive sono incrementali. I preset in `CMakePresets.json` sono `release`, `relwithdebinfo` e `debug`.

| Output | Descrizione |
|--------|-------------|
| `build/bin/neverd` | CLI unificata |
| `build/bin/libneverd.*` | Libreria condivisa del motore |
| `build/bin/sdk/` | Radice canonica degli include dell’SDK C; mantieni la gerarchia `neverd/sdk/`, come in `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | Pacchetto di plugin Python tipizzato ed esempi |
| `build/bin/signature/` | Librerie di firme incluse |
| `build/bin/skills/neverd-cli/SKILL.md` | Skill offline per la CLI e riferimenti locali |

Esegui i test con:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` esegue tutti i test; `check-neverd-semantic` esegue solo i roundtrip semantici con Unicorn. [Testare NeverD](testing.md) descrive i target mirati, le etichette CTest, i requisiti delle fixture e la griglia di riscrittura tra formati.

| Opzione CMake | Default | Descrizione |
|---------------|---------|-------------|
| `NEVERD_BUILD_SHARED` | `ON` | Compila `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Incorpora il supporto ai plugin CPython 3.10+ |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Compila i plugin di esempio |
| `BUILD_TESTING` | `OFF` | Compila i test unitari |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Test semantici che dipendono da Unicorn (con `BUILD_TESTING=ON`) |

Se Gatekeeper blocca una build macOS compilata autonomamente a causa della quarantena, eseguire `xattr -dr com.apple.quarantine <path>` su tale build prima di avviarla.

<!-- i18n-section: desktop-workbench -->

## Ambiente desktop

L’[ambiente desktop](gui.md) opzionale segue il layout e le scorciatoie dei classici disassemblatori interattivi, con viste di disassemblaggio, grafo, pseudocodice, IR, esadecimale ed elenchi, un tema in stile Visual Studio Code, 11 lingue dell’interfaccia e database di progetto `.nddb`. L’analisi viene eseguita in un processo worker separato che non dipende da Qt, quindi le build solo CLI restano indipendenti da Qt. Il [registro di validazione](gui-qualification.md) elenca i flussi di lavoro supportati e le verifiche di piattaforma ancora necessarie prima del rilascio.

![Ambiente desktop di NeverD con tema scuro: elenco delle funzioni, disassemblato AArch64, pseudocodice e finestra Output](../assets/neverd-workbench.jpg)

**Installazione della versione desktop.** Scaricare i pacchetti desktop da [GitHub Releases](https://github.com/NeverSight/NeverD/releases). A partire dalla versione nightly `v3389.0.1-nightly.20270101`, macOS offre due pacchetti desktop:

- **Firmato e autenticato da Apple (consigliato):** `neverd-<version>-macos-arm64.pkg` è firmato con Developer ID e autenticato da Apple. Installarlo direttamente, senza avvisi di Gatekeeper e senza eseguire `xattr`. Non include il voluminoso database delle firme. La prima volta che si applicano le firme, l’ambiente desktop propone di scaricare il database da GitHub in `~/Library/Application Support/NeverD/signature`; è necessaria una connessione a Internet. Se `NEVERD_SIGNATURE_DIR` indica una directory contenente un database delle firme esistente, NeverD può leggerlo da lì.
- **Non firmato:** `neverd-<version>-macos-arm64.tar.xz` non è firmato, ma include il database delle firme e quindi funziona offline. Prima del primo avvio, eseguire `xattr -dr com.apple.quarantine <path>`.

Su Linux e Windows, i pacchetti desktop completi continuano a includere il database delle firme.

**Installazione su Windows.** Scegliere `<arch>` = `x64` o `arm64` in base al proprio computer. Entrambi i pacchetti desktop includono il database delle firme.

- **Programma di installazione (consigliato):** Eseguire `neverd-<version>-windows-<arch>-setup.exe`. Per impostazione predefinita richiede i permessi di amministratore e installa NeverD per tutti gli utenti in `%ProgramFiles%\NeverD`. In alternativa, è possibile installarlo solo per l'utente corrente in `%LOCALAPPDATA%\Programs\NeverD`. Crea collegamenti nel menu Start per NeverD e NeverD Harness e, per impostazione predefinita, collegamenti sul desktop e una voce PATH per gli strumenti da riga di comando. Il sistema di aggiornamento integrato usa il nuovo pacchetto di installazione per aggiornare automaticamente la versione installata. È anche possibile eseguire manualmente il nuovo programma di installazione per aggiornare l'installazione esistente. Per disinstallare, usare Impostazioni di Windows → App; i dati utente in AppData vengono conservati.
- **ZIP portabile:** Estrarre l'intero contenuto di `neverd-<version>-windows-<arch>.zip` in una cartella vuota ed eseguire `bin\neverd-gui.exe` o `bin\neverd-harness-gui.exe`. Il file ZIP non crea collegamenti.
- **CLI con PowerShell:** Installare solo gli strumenti da riga di comando autonomi, incluso l'ambiente di lavoro nel terminale, con `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

I pacchetti Windows attualmente non sono firmati. Al primo avvio di un programma di installazione scaricato tramite browser, Windows SmartScreen potrebbe mostrare un avviso relativo a un autore sconosciuto. Selezionare una sola volta **Ulteriori informazioni → Esegui comunque**. Le applicazioni installate non mostrano nuovamente questo avviso. L'installazione della CLI con il comando PowerShell non attiva SmartScreen.

<!-- i18n-section: cli -->

## CLI

`neverd --version` mostra la versione di NeverD e quella di LLVM usata per la compilazione.

L’[ispettore oggetti](object-inspector.md) usa `neverd objdump` per esaminare i campi su disco e `neverd objedit` per visualizzare le modifiche in anteprima ed esportare una copia.

```text
neverd <command> [options] <binary>
```

`neverd --help` elenca tutti i comandi e `neverd <command> --help` le relative opzioni.
`neverd --check-update` riporta l'identità della release corrente e se ne esiste una più recente. `neverd update` scarica e verifica la release adatta a questa installazione.

<!-- i18n-section: pipeline -->

### Comandi della pipeline

| Comando | Output | Descrizione |
|---------|--------|-------------|
| `lift` | `.ll` | Esegue il lifting in LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C, Solidity per EVM o Rust per SBF, scelti con `--language` |
| `decompile --check-all` | conteggi | Elabora ogni funzione caricata con il C predefinito; ogni corpo viene scartato dopo il controllo |
| `decompile --llvm` | `.c` | Tramite LLVM IR e l’ottimizzatore |
| `decompile --stack-layout` | `.c` | Nel codice C mostra la disposizione completa dello stack anziché la vista compatta delle variabili locali, anche con `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | Assegna i nomi alle variabili locali indipendenti in base allo [scostamento dal puntatore dello stack (SP) all’ingresso della funzione](../gui-stack-frame.md), ad esempio `local_C` per SP − 12 |
| `decompile --devirtualize` | `.c` + JSON opzionale | Recupero sperimentale di interpreti x64; richiede `--func`; vedi il [contratto e gli esempi](interpreter-recovery.md) |
| `fast-decompile` | `.c` | Pseudocodice veloce per la lettura; non ricompilabile |
| `decompile --inline-asm` | text / JSON | Elenco in sola lettura nella firma della funzione; `--asm-syntax=auto|intel|att` su x86; `--language=c` impone il wrapper C |
| `wasm` | `.c` / JSON | [Moduli binari WebAssembly](../wasm.md) |
| `cil` | `.c` / JSON | [Assembly .NET gestiti](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [Profili di decodifica esterni e osservazioni limitate](../bytecode-profiles.md) |
| `web` | JSON | [Analisi offline di JavaScript, mappe dei sorgenti, archivi e pacchetti](web-analysis.md) |
| `java` | Java / IR JVM / bytecode / JSON | [File class e JAR multi-release](jvm-recovery.md) |
| `python` | `.py` / JSON / componenti nativi | [Recupero di artefatti CPython e PyInstaller](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Recupero del sorgente Lua, LuaJIT e Luau](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Sperimentale: [Android](android.md), [iOS](ios.md) |
| `patch` | binario | Riscrive il codice macchina |
| `patch-bytes` | binario | Anteprima, applicazione, ripristino o esportazione di patch di byte sul posto |
| `ne` | elenco / C | [Moduli NE a 16 bit](../ne.md) |
| `unpack` | binario | [Spacchettamento degli eseguibili compressi](unpack.md) |

Per l’ispezione, `decompile --func` (output C predefinito) e le pagine C e da LLVM a C del workbench conservano una vista parziale se un’istruzione impedisce il lifting completo. La vista mostra lo pseudocodice per istruzione e segnala i punti rifiutati con assembly inline e indirizzi. Una lunghezza sconosciuta interrompe solo quel percorso, non gli altri blocchi noti. Il listato non è ricompilabile come C. `--check-all`, l’output dell’intera unità e il lifting nativo continuano a segnalare il rifiuto originale.

```bash
# Pseudocodice nel linguaggio del programma stesso (C++, Rust, Go o C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# Trasformazioni opzionali per una funzione nativa (l’HighC ordinario le salta)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# Istruzioni native in sola lettura nella firma della funzione
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# Recupero di interpreti
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

Le patch da sorgente possono usare Clang, la modalità ordinaria di NeverC o GCC tramite i [profili sorgente/oggetto verificati](source-patching.md). Gli oggetti nativi conservano il codice macchina originale; la compatibilità compilatore/runtime e la propagazione delle eccezioni vengono verificate per ogni profilo.

Se un binario ARM a 32 bit non indica la modalità ARM/Thumb di una funzione, dichiara la modalità del punto di ingresso prima di decompilare. Ripeti l’opzione per gli altri punti di ingresso, usando `:arm` dove serve:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

Una dichiarazione in conflitto con i metadati verificati del binario fa fallire il caricamento; una valida riguarda solo il proprio punto di ingresso. L’API C offre la stessa impostazione, da applicare prima del caricamento, tramite `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### Comandi di analisi

| Comando | Scopo |
|---------|-------|
| `info` / `dashboard` / `headers` | Metadati e panoramica |
| `funcs` | Funzioni individuate |
| `identify` | Modi in cui NeverD può caricare un file, come nella finestra di caricamento |
| `disasm` | Disassembla una funzione per nome o indirizzo con `--func`; aggiungi `--instruction` e un indirizzo esadecimale per ispezionarne il LowIR recuperato |
| `objdump` / `objedit` | [Ispettore oggetti](object-inspector.md) |
| `isa` | [Spiegare le istruzioni macchina nelle 11 lingue dell’interfaccia](../instruction-reference.md) |
| `ir` | [Spiegare le operazioni LowIR e MedIR nelle 11 lingue dell’interfaccia](../ir-reference.md) |
| `sym-explore` | Esplorazione limitata dei percorsi del LowIR nativo (`--func`; output JSON) |
| `concolic` | Semi di rami condizionali LowIR verificati tramite riesecuzione |
| `simplify` | [Semplificare un’espressione a vettore di bit](solver.md) |
| `optimize-ir` | Ottimizzare LLVM IR testuale in modo transazionale |
| `scan --gguf` | [Ispezionare modelli locali, confrontare tensori e verificare una ricostruzione GGUF separata](model-scan.md) |
| `scan` | [Controllare la durata degli oggetti, l’inizializzazione, i limiti e le stringhe di formato (JSON)](memory-safety-scan.md) |
| `hex` | Dump esadecimale a partire da un indirizzo |
| `cfg` / `callgraph` | CFG / grafo delle chiamate (JSON; DOT o SVG opzionali) |
| `paths` | Percorsi di chiamata tra funzioni tramite punti di passaggio |
| `calltree` | Chiamanti e chiamati di una funzione, fino a una profondità scelta |
| `xrefs` | Riferimenti incrociati |
| `switches` | Tabelle di salto degli `switch` dall’analisi dell’intero programma |
| `types` | Tipi locali, layout e resa del sorgente |
| `items` | Definire o elencare elementi di dati |
| `operands` | Mostrare gli operandi in una base scelta, o elencare quei formati |
| `function-edits` | Creare, eliminare o elencare modifiche di funzioni |
| `analysis-sections` | [Elencare, aggiungere o rimuovere sezioni di immagine di analisi](analysis-sections.md) |
| `strings` / `search` | Stringhe / ricerca di byte o testo |
| `imports` / `exports` / `symbols` / `relocs` | Tabelle |
| `segments` / `sections` / `entrypoints` | Layout |
| `diff` | Confronta due binari (`-a` / `-b`) |
| `lineage` | [Tracciare funzioni attraverso confronti di binari conservati](../binary-diff-lineage.md) |
| `bench` | Harness di benchmark (tempi in JSON) |
| `sigmaker` / `sigmaker --verify` | Generatore di `.pat` da librerie statiche |
| `emulate` | [Emulazione dei processi guest](process-emulation.md) |
| `emulate-driver` | [Emulazione dei driver Windows](driver-emulation.md) |
| `execution` | [Controllare un carico persistente con righe JSON](runtime-modules.md) |
| `cpu-capabilities` | [Interrogare configurazione, capacità e backend della CPU](cpu-execution.md) |
| `x87-capabilities` | [Riportare le capacità semantiche x87 delimitate](../x87-semantics.md) |
| `translate-object` | [Compilare un sottoinsieme x86-64 limitato in un oggetto AArch64 verificato](architecture-details.md) |
| `debug` | [Debug remoto](../remote-debugging.md) |
| `sigs` | Pattern di firme (`--auto`) |
| `modules` | Ispezionare o convalidare risorse esplicite dei moduli di runtime |
| `rename` / `annotate` / `bookmarks` | Annotazioni di sessione |
| `export` | Esporta i risultati |
| `arch` | [Mostrare il disassemblato, il grafo del flusso di controllo o lo pseudocodice con un plugin Python per il processore (esempi Tiny8 e Zenella)](architecture-plugins.md) |
| `plugins` | Elenca o esegue i plugin |
| `setup-git` / `merge-project` | Preparare la condivisione git e l’unione a tre vie dei progetti NeverD |

La maggior parte dei comandi di analisi accetta `--json`. `sigs --auto` sceglie il set di firme incluso che corrisponde a formato, architettura e numero di bit (vedi la [selezione delle firme](signature-selection.md)). `sigs --fetch` installa la libreria in `signature/` accanto al programma o alla `.app`. Solo i pacchetti macOS firmati con certificato usano Application Support dell’utente. Nel terminale, `sigs --fetch` mostra le dimensioni del download e chiede conferma. Usa `--yes` per scaricare senza conferma. Questa opzione è obbligatoria se lo standard input non è un terminale. Le librerie di grandi dimensioni già analizzate vengono salvate nella directory di cache dell’utente; `NEVERD_SIGNATURE_CACHE` indica un’altra directory e `off` disattiva la cache.

<!-- i18n-section: sdk-and-plugins -->

## SDK e plugin

Gli integratori usano l’**API C pura** di `libneverd`:

| Header | Ruolo |
|--------|-------|
| `NeverDCAPI.h` | Sessione, lift, decompilazione, patch, IR / CFG, annotazioni |
| `NeverDPlugin.h` | ABI dei plugin come libreria dinamica |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

Per EVM, `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` seleziona esplicitamente Solidity; la funzione precedente `neverd_decompile_all` continua a produrre C. Vedi gli [esempi di API C per EVM](evm.md#c-api).

Le librerie condivise native e i file Python `.py` condividono lo stesso ciclo di vita dei plugin e vengono rilevati in `<neverd-dir>/plugins`, `~/.neverd/plugins` e `$NEVERD_PLUGIN_PATH`. Compila l’esempio nativo con `-DNEVERD_BUILD_PLUGINS=ON`; la [guida ai plugin nativi](plugins.md) descrive descrittore, callback, passaggi di compilazione e regole ABI. Il supporto a Python è attivo di default e si può disattivare con `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`; la [guida ai plugin Python](python-plugins.md) descrive l’SDK tipizzato e il flusso di creazione dei pacchetti.

Registra una sola volta i server MCP locali su stdio e i plugin di processo nel [centro strumenti di Harness](harness-tools.md). Concedi l’accesso separatamente a Harness e ai client esterni. A ogni client basta una voce per il gateway MCP.

<!-- i18n-section: contributing -->

## Contribuire

Tutto lo sviluppo confluisce nel branch **`dev`**. [CONTRIBUTING.md](CONTRIBUTING.md) descrive la configurazione, le build Release e Debug, lo stile, i test mirati e i requisiti per le pull request. Le guide all’[architettura](architecture.md), ai [dettagli di architettura](architecture-details.md), ai [principi di implementazione](../development-principles.md), ai [test](testing.md) e ai [dettagli dei test](testing-details.md) collegano le modifiche più comuni al codice e alle suite di test che ne sono responsabili.

<!-- i18n-section: license -->

## Licenza

NeverD è rilasciato con licenza [GNU AGPL versione 3 soltanto](../../LICENSE). Se ridistribuisci codice soggetto a questa licenza o suoi adattamenti (incluso il riuso assistito da IA/LLM e le trasformazioni di codice basate su LLVM), conserva le relative note di copyright, licenza e garanzia, insieme all’attribuzione del progetto e ai sorgenti indicati in [NOTICE](../../NOTICE). [Attribuzione e citazione](ATTRIBUTION.md) descrive requisiti, ambito ed esempi; per riferimenti tracciabili, cita il file sorgente e la versione o il commit esatti. [CITATION.cff](../../CITATION.cff) fornisce i metadati di citazione del software, ma la citazione non sostituisce il rispetto della licenza.

I componenti LLVM mantengono la licenza Apache-2.0 WITH LLVM-exception, e Capstone e le altre [fonti di terze parti](../../third_party/README.md) mantengono le proprie licenze.

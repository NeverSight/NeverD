**Lingue**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← Indice della documentazione](README.md) · [Python SDK](python-plugins.md)

# Scrivere un plugin di architettura

Un plugin di processore può definire formato del file, registri, lunghezza delle istruzioni,
disassemblato e semantica LowIR. Non serve aggiungere un’architettura al nucleo di NeverD.
Dopo una sola registrazione puoi aprire il file nell’ambiente abituale, leggere il
disassemblato, premere Spazio per il grafo del flusso di controllo e F5 per lo pseudocodice.

`neverd arch` usa il plugin ufficiale Zenella per impostazione predefinita. Per un altro processore specifica esplicitamente con `--plugin` un file Python attendibile. Anche `--list` esegue codice con i tuoi privilegi. Non vengono esaminate altre cartelle.

<!-- i18n-section: examples -->
## Provare entrambi gli esempi

Configura una [build Release](../../CONTRIBUTING.md#choose-a-build-profile) con
`NEVERD_BUILD_SHARED=ON`, `NEVERD_ENABLE_PYTHON_PLUGINS=ON` e i file di sviluppo di
CPython 3.10 o successivo. Per l’interfaccia grafica abilita `NEVERD_BUILD_GUI=ON`.
Per la sola CLI ometti i target `neverd-gui` e `neverd-worker`. Esegui i comandi dalla
radice del repository verificando che i nomi dei file di output siano liberi. Se hai già
installato un pacchetto, salta la compilazione e imposta `nd` e `sdk` sui percorsi
dell’eseguibile e dell’SDK Python della stessa distribuzione.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python
zen=build-release/bin/plugins/architectures/zenella

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$zen/architecture_demo.py" zen2-demo.bin
"$nd" arch --list
"$nd" arch --view disasm zen2-demo.bin
"$nd" arch --view lowir zen2-demo.bin
"$nd" arch --view cfg zen2-demo.bin
"$nd" arch zen2-demo.bin
"$nd" arch --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) scrive 41 in `acc`, aggiunge 1 e ritorna.
[Il secondo esempio](../../plugins/architectures/zenella/architecture_demo.py) contiene
**dati sintetici per il parser, non un aggiornamento della CPU**. In `uc_1fc0` si calcola
`rdx = rax - 42` e `uc_zf` indica se il risultato è zero. In tal caso `rcx = rax ^ 0x55`,
altrimenti `rcx = rax + 1`. L’aritmetica è modulo 2⁶⁴. La funzione restituisce lo stato
di completamento previsto dall’ABI di ricostruzione, non `rcx`.

L’elenco lineare ha 320 voci, incluse le posizioni inutilizzate. Dei 2304 byte mappati
ne sono raggiungibili 72: tre blocchi e dieci istruzioni, comprese due parole di sequenza.

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## Aprire il campione nell’ambiente grafico

1. Con il supporto per Python, NeverD carica automaticamente Zenella quando identifica il file. Non servono registrazione né un visualizzatore separato. Puoi disattivarlo o riattivarlo in **Plugin → Gestore plugin…**. La modifica vale dalla prossima apertura.
2. Apri `zen2-demo.bin` con **File → Apri**. L’intestazione seleziona
   **Zenella — amd_zen2_ucode**. Mantieni l’offset e il punto d’ingresso predefiniti.
   In «Funzioni» apri `uc_1fc0` e cerca `mov.q rcx, rax` all’indirizzo `0x380`.
3. Premi **Spazio** nel disassemblato. Il blocco che contiene `0x390` porta a `0x398` e `0x3a4`.
   Premi **F5** per la funzione corrente. Cerca l’incremento su un ramo e lo XOR con `0x55`
   sull’altro. Grafo e pseudocodice usano le operazioni verificate, non il testo del
   disassemblato. Porta il cursore sullo XOR e premi **Tab** per tornare all’istruzione a `0x3a4`.
4. Per un processore di terze parti scegli **Plugin → Gestore plugin… → Registra processore…**. Prova `sdk/python/examples/tiny_arch.py`. Verifica contenuto e percorso e conferma solo se ritieni attendibile il file. Se annulli, il file non viene registrato.
   Quando apri `tiny8.bin` scegli manualmente
   **Tiny8 — tiny8**. Il PC `0x0` è valido. F5 mostra che `state->acc` assume il valore `0x2A`.

**Registrazione di plugin di terze parti**

La registrazione memorizza un **percorso locale**. Uno script abilitato può essere eseguito
nel processo di analisi già durante il riconoscimento del file, senza sandbox. Puoi disabilitarlo
o rimuovere la registrazione senza cancellare il file. Dopo una modifica riapri il campione.
Il file `load.json` del progetto salva nome del plugin, ID dell’ISA, offset e punto d’ingresso
logico facoltativo, mai un percorso Python. Su un altro computer registra prima una copia
attendibile. L’offset individua il contenitore; l’ingresso è un PC logico, per esempio `0x3a4`
per il secondo pacchetto, senza aggiungere l’offset.

Sono disponibili l’elenco delle istruzioni, il CFG raggiungibile, LowIR e il sorgente. Non si
presume un’ABI nativa e non sono disponibili la decompilazione nativa rapida o le patch in
assembly. Un plugin che offre solo il disassemblato non genera CFG né pseudocodice. In caso di
errore la lista conserva le istruzioni già decodificate e mostra il motivo senza inventare
la semantica mancante. Per portare un plugin adatta mappatura, decodifica e semantica, non
le importazioni di Binary Ninja. Entrambi gli esempi usano solo l’SDK NeverD e la libreria standard di Python.

<!-- i18n-section: authoring -->
## Creare un processore personalizzato

Copia [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) in `mine.py` nella radice del repository.
Cambia il nome `Tiny8` in `TinySub` e l’ID `tiny8` in `tiny_sub`. Per aggiungere una sottrazione,
inserisci `0x21` nella tupla dopo `if opcode not in` in `decode`. Subito dopo `n = data[1]`
aggiungi queste due righe, mantenendo i quattro spazi iniziali.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

I byte rappresentano `41 - 1`. Registra `mine.py` e apri `tiny-sub.bin` con **TinySub — tiny_sub**.
La CLI e F5 devono mostrare `0x28` in `state->acc`. Ora adatta `load` e `decode` al tuo formato
e al tuo insieme di istruzioni. Non occorre ricompilare né installare Binary Ninja.

1. Applica `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)` a una sottoclasse di
   `ArchitecturePlugin`. Imposta `architectures` su una tupla di descrittori `Architecture` con
   ID distinti. Un file può offrire più ISA. Per il solo disassemblato puoi omettere i registri.
   Implementa `probe(data)` solo se i dati permettono un riconoscimento affidabile. Restituisci
   l’ID registrato o `None`. Senza riconoscimento puoi ancora selezionare l’ISA a mano.
2. Dichiara i campi `Register(name, offset, size)` in ordine crescente di offset in byte, senza
   sovrapposizioni. Usa identificatori C univoci che non siano parole chiave e larghezze di
   1, 2, 4 o 8 byte. L’ultimo campo determina la fine del banco. `reg.view(2, 1)` accede solo
   ai byte 1 e 2. Se l’ISA azzera i byte superiori, emetti un’estensione esplicita.
3. `load(data, architecture)` riceve i byte a partire dall’offset selezionato e un ID facoltativo.
   Verifica il contenitore, rifiuta le scelte ambigue e restituisci
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`.
   `base` è il PC logico di `code[0]` e anche le etichette si riferiscono a PC logici.
   Per una porzione esatta di `data` specifica la posizione relativa con `file_offset=...`.
   L’SDK verifica i byte e deduce zero per l’intero input invariato. Ometti il parametro se
   trasformi il codice. I metadati devono essere compatibili con JSON.
   `regions=(FileRegion(name, offset, size, kind), ...)` indica intervalli ordinati e disgiunti
   rispetto a `data`. La vista `info` aggiunge l’offset del contenitore per mostrare posizioni assolute.
4. `decode(window, pc)` riceve fino a 4096 byte dell’intervallo corrente e restituisce
   `Instruction(size, text, (op(...), ...))`. Le chiamate non sono necessariamente in ordine
   lineare. Per le codifiche adiacenti usa i byte mappati e il PC, non l’ultima chiamata.
   Leggi le istruzioni secondo l’ordine dei byte dell’ISA; il banco di stato è little-endian.
5. `const(value, size)` indica una configurazione di bit senza segno; `temp(byte_offset, size)`
   è un valore temporaneo locale all’istruzione. Un `COND_BR` diretto richiede una destinazione
   di otto byte e una condizione di un byte. `RETURN` termina il percorso. Vedi il
   [contratto delle operazioni](../bytecode-profiles.md#semantic-contract). Se conosci solo la
   lunghezza, restituisci `Instruction(size, text, unsupported=reason)`. Se non conosci nemmeno
   la lunghezza solleva `ValueError`. Non sostituire l’istruzione con un NOP.
6. Per impostazione predefinita una funzione va dall’ingresso alla fine della mappatura.
   Per più funzioni dichiara intervalli disgiunti con estremo finale escluso tramite
   `functions=(FunctionRange(entry, end, name), ...)` e assegna nomi alle chiamate dirette esterne
   con `bindings={pc: name}`. Se scegli un ingresso, le altre funzioni dichiarate diventano
   destinazioni di chiamata con nome.

L’SDK condivide il decodificatore con i [profili di bytecode esterni](../bytecode-profiles.md).
NeverD verifica larghezze, flusso dei temporanei, destinazioni dei salti, sovrapposizioni e associazioni
delle chiamate. Costruisce i blocchi LowIR raggiungibili prima di adattare i registri all’ABI di stato.
Il risultato descrive la semantica del plugin, non ne dimostra la conformità all’hardware.

<!-- i18n-section: interfaces -->
## Viste e interfacce

| Opzione | Risultato |
| --- | --- |
| `--list` | ID, ordine dei byte e capacità di disassemblaggio e traduzione, senza input |
| `--view info` | Regioni, mappatura, campi, etichette, intervalli dichiarati e metadati |
| `--view disasm` | Elenco lineare e motivi del rifiuto per voci di lunghezza nota |
| `--view check` | Verifica nativa e conteggi degli elementi raggiungibili, senza esecuzione |
| `--view lowir` | Istruzioni raggiungibili verificate e operazioni scalari del plugin |
| `--view cfg` | Blocchi semiaperti e PC logici successori prima della conversione all’ABI |
| `--view xrefs` | Salti e chiamate diretti per PC di origine, senza prosecuzione implicita |
| `--view pseudocode` (predefinita) | HighC con i campi dei registri, da leggere e non da compilare |
| `--view report --json` | Pseudocodice, CFG, riferimenti diretti e disassemblato raggiungibile in una visita |
| `--view highc` / `--view llvmc` | C con banco di byte fornito dal chiamante; `--optimize` solo per `llvmc` |

`--arch ID` sceglie l’ISA, `--offset N` la posizione del contenitore e `--entry PC` l’ingresso
logico (decimale o con `0x`). `--entry 0x3a4` seleziona solo il secondo pacchetto. `--json` produce
campi strutturati e `-o PATH` crea solo file nuovi. Un’operazione raggiungibile non supportata
interrompe l’intera ricostruzione senza sorgenti parziali. L’input è limitato a 64 MiB.
Lo strumento non esegue le istruzioni né il C generato. Nel C, `LOAD` e `STORE` usano
**indirizzi dell’host** forniti dal chiamante, non memoria mappata dell’ospite.
Vedi la [semantica dello stato](../bytecode-profiles.md#semantic-contract).

In Python, `plugin.analyze(data, view="report", ...)` restituisce un dizionario. Per `list`,
`probe`, `info` e `disasm` basta l’SDK. Per la ricostruzione usa l’host integrato o importa
`HostAPI` da `neverd_plugin.ffi` e passa `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`.
Con l’[API C](../../include/neverd/sdk/NeverDCAPIPlugin.h) chiama `neverd_plugins_architecture_json_v1`
dopo `neverd_plugins_load_file` e `neverd_plugins_init`. Invia `{"schemaVersion":1,"view":"report"}`
con gli eventuali `architecture`, `entry`, `offset` e `optimize`. Un puntatore nullo indica un errore
dell’host (`neverd_last_error`), altrimenti leggi `ok` e `text` o `error` nel JSON.
Libera la stringa con `neverd_free_string` e termina i plugin.

Per la **sessione di file** dell’interfaccia carica e inizializza il plugin nella stessa sessione.
Passa `{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` a
`neverd_session_set_load_options`, poi chiama `neverd_session_load`. Usa PC logici con
`neverd_function_disasm_json`, `neverd_cfg_json` e `neverd_decompile`. Mantieni il plugin
inizializzato fino al termine di tutte le interrogazioni.

<!-- i18n-section: zenella -->
## Esempio Zenella e limiti

L’adattatore [zenella.py](../../plugins/architectures/zenella/zenella.py) usa il decodificatore incluso di [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) (GPL-3.0-only). Mantieni la cartella [decoder](../../plugins/architectures/zenella/NOTICE) accanto all’adattatore in `plugins/architectures/zenella`. Binary Ninja non è necessario. Se usi una versione installata, imposta `zen` su questo percorso del plugin accanto all’SDK.

Apri gli esempi con **File → Apri**. Per un aggiornamento incorporato indica l’offset dell’intestazione nel file. **Plugin → Zenella** apre i rapporti di sola lettura della sessione. Le tabelle sono mappate come dati e il rapporto si cancella cambiando file.

- `amd_zen1_ucode`, `amd_zen2_ucode`: scegli uno dei 64 pacchetti nell’elenco delle funzioni. Spazio e F5 seguono anche i salti verso pacchetti precedenti. `listing` mostra le direttive ZenUtils e 44 registri logici di confronto. Lo stato di 392 byte contiene 32 registri, 16 basi di segmento e due gruppi di flag. MOVXY condizionale, scorrimenti e rotazioni variabili vengono tradotti in LowIR. Effetti ignoti, SCL/SCR e salti alla ROM esterna interrompono il recupero.
- `amd_prezen_ucode`: per K8/K10 confronta le triadi memorizzate a `0x40` con la copia decodificata a `0x15000`. Spazio mostra diramazioni e percorsi dei gestori. Gli effetti sui dati sono ignoti: niente F5.
- `amd_zen5_ucode`: `layout` e `structure` mostrano CPUID, tabelle di confronto e maschere, operandi ipotizzati, sequenze NOP e finalizzazione. `flow` e `flow-detail` sono rapporti sperimentali sull’ordine delle sequenze, non un CFG o pseudocodice. Il contenuto cifrato non viene interpretato.

Lascia vuote le opzioni del processore per seguire il caricatore (0x8015: 31+31 parole e corpo a 0x420; 0x8010: ricerca di metà uguali). Per confrontare le ipotesi riapri con una delle opzioni sotto. Nella CLI aggiungi la stessa stringa dopo l’ID e i due punti. Gli esempi sintetici non installano né eseguono aggiornamenti.

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$zen/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$zen/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$zen/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --view plugin:listing zen1-demo.bin
"$nd" arch --view cfg prezen-demo.bin
"$nd" arch --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --view plugin:flow zen5-demo.bin
"$nd" arch --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

Nel tuo plugin, `roots` indica gli ingressi con nome di un’area condivisa, `data_base` i dati memorizzati e `reports` i testi. Con `graph_only=True`, una voce assente in `transfers` prosegue, `()` arresta, una coppia indica destinazione e seguito. L’indicazione `configuration` abilita `load_configured`.

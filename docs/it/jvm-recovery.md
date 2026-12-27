**Lingue**: [English](../jvm-recovery.md) | [简体中文](../zh-CN/jvm-recovery.md) | [繁體中文](../zh-TW/jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](../ko/jvm-recovery.md) | [Français](../fr/jvm-recovery.md) | [Deutsch](../de/jvm-recovery.md) | [Español](../es/jvm-recovery.md) | [Italiano](jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← Indice della documentazione](README.md)

# Recupero di classi Java e JAR

Trascina il file nell’[ambiente di lavoro](gui.md) per confrontare il sorgente con le istruzioni originali.

> Questa pagina riassume la [guida in inglese](../jvm-recovery.md). Conserva i comandi, la copertura per versione, la selezione dei membri, gli stati dei risultati, i punti di ingresso dell’SDK e i limiti; le evidenze per versione, le procedure di qualifica e le misure restano nella guida in inglese.

`neverd java` legge file class, JAR e il sorgente Java UTF-8 allegato. Il motore segue la versione del formato class dell’input e non richiede l’installazione di una JVM. CLI, SDK C, worker e ambiente desktop condividono il report `language-recovery-v1` e le stesse diagnostiche per metodo.

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## Copertura per versione

| Profilo di classe | Copertura |
| --- | --- |
| 45.0–45.3 (Java 1.0 / 1.1) | Lunghezze `Code` brevi delle prime versioni e output reale del compilatore, incluso il bytecode precedente alle stack map; l’aritmetica, il flusso di controllo e il catch tipizzato degli esempi vengono recuperati come Java |
| 46–65 (Java 1.2–21) | Una classe di compilatore per ogni versione maggiore, con output nativi 8, 11, 17 e 21; IR tipizzato, sollevamento a Java metodo per metodo e qualifica del comportamento |
| 66–71 (Java 22–27) | Una classe di compilatore per ogni versione maggiore, con lo stesso sottoinsieme e la stessa qualifica |
| Anteprima | Dalla versione maggiore 56, la versione minore 65535 richiede il rilascio runtime corrispondente, indicato in modo esplicito, e `--enable-preview`; la minore 0 seleziona il bytecode ordinario |
| Metadati Kotlin 1.9.0 e 2.4.0 | Due versioni di metadati registrate in classi di versione maggiore 61; la vista del metodo usa la semantica JVM e il rendering Java |

La versione di un file class identifica un formato, non una versione del linguaggio: un’intestazione 45.3 può indicare Java 1.0 o 1.1, e i compilatori recenti possono avere come obiettivo formati più vecchi. Riconoscimento, inventario, decodifica, sollevamento tipizzato e recupero Java hanno esiti distinti, e una versione maggiore futura produce una diagnostica di versione. Le regole formali sono nella [specifica JVM](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html).

## Selezione dei membri ed evidenze

- La vista JAR predefinita seleziona le voci di base. Con un runtime esplicito e l’attributo `Multi-Release` attivo nel manifest principale, ogni percorso logico sceglie la variante idonea più alta, per cui una richiesta Java 17 può selezionare una voce da `META-INF/versions/11/`. Tutte le varianti fisiche restano visibili con percorso del membro ed estensione archiviata, e ogni file leggibile riporta lo SHA-256 dei suoi byte decompressi. Un selettore di componente consente di ispezionare una voce non selezionata. La gestione degli archivi segue la [specifica JAR](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html).
- L’identità di una classe deriva da input, artefatto contenitore, membro fisico, variante, runtime richiesto e nome interno; i metodi usano nome grezzo e descrittore. Le righe di istruzione riportano PC relativi al metodo, offset fisici, successori e righe Java associate. La tabella dei numeri di riga originale, la tabella delle variabili locali e le firme generiche restano disponibili separatamente, mentre i nomi di parametri e variabili locali mostrati sono segnaposto deterministici.
- Opzioni `--dependency` ripetute forniscono file class o JAR locali in ordine. Il grafo dei componenti registra le definizioni mancanti, i candidati ambigui e il loro ordine; se una definizione necessaria manca o è ambigua, il frontend tipizzato lascia irrisolta la questione dell’assegnabilità. Reflection, caricamento di librerie e linking dinamico restano archi espliciti non risolti. I metodi bootstrap, gli inizializzatori statici e i class loader non vengono mai eseguiti.

## Viste del metodo e risultati

- La vista bytecode mostra le istruzioni decodificate, i riferimenti al constant pool, i gestori in ordine di dispatch e le posizioni originali. L’IR tipizzato traccia variabili locali, identità di allocazione e di costruttore, unioni e successori normali ed eccezionali. Un metodo malformato o non supportato conserva la propria diagnostica e l’ultima vista disponibile, mentre gli altri metodi restano accessibili.
- Il renderer Java gestisce espressioni qualificate, effetti sui campi, costruttori, rami e cicli strutturati, regioni switch, singoli catch tipizzati e lambda SAM intere e concatenazioni di stringhe supportate. Regioni monitor generali, subroutine legacy, giunzioni complesse, pulizia con più gestori, try-with-resources e chiamate dinamiche non supportate restano coperti da bytecode o IR.
- Una riga `reconstructed_source` contiene il Java generato per un metodo, `extracted_source` il testo originale allegato e `disassembly_only` le evidenze decodificate, eventualmente con IR tipizzato. Un componente o un job può riportare `partial_reconstruction`, `malformed`, `budget_exceeded`, `unsupported` o `cancelled`, con motivo e offset di input quando disponibili. Le annotazioni Kotlin conservano la propria versione dei metadati e i valori; vedi la [documentazione dei metadati Kotlin](https://kotlinlang.org/docs/metadata-jvm.html).
- Nell’ambiente desktop apri **Palette dei comandi → Esamina classi JVM e archivi JAR…**, scegli una versione e poi un membro fisico e una chiave di metodo grezza. Le schede mostrano Java, bytecode, IR tipizzato ed evidenze dell’artefatto. Selezionare un’istruzione ne localizza la riga sorgente, selezionare una riga sorgente evidenzia le sue istruzioni. La copia agisce sulla scheda attiva, le esportazioni creano un nuovo file e l’esportazione di un report completo include le schede non aperte.

## SDK e limiti

- Il punto di ingresso C è `neverd_jvm_recover_json_v1(path, options_json, stop, context)`; la stringa restituita si rilascia con `neverd_free_string`. L’operazione del worker è `jvm_recover`, con un percorso e le stesse opzioni. I selettori sono `release`, `preview`, `inventory`, `class`, `method`, `component` e `dependencies` (in ordine). Un indice limitato, locale al processo, serve richieste di metodo successive quando coincidono digest del contenuto, nomi e ordine degli input, vista runtime e limiti di ammissione.
- I limiti predefiniti sono 32 MiB di input comprese le dipendenze, 64 MiB di archivi espansi, 4 MiB per membro di classe o sorgente, 4.096 componenti, 32 dipendenze e 4 MiB di report. Le opzioni dell’SDK permettono di ridurre `max_member_bytes`, `max_expanded_bytes`, `max_method_work` e `max_job_items`.
- Il lettore di archivi accetta il framing ZIP32 su singolo disco, voci memorizzate e deflate. I contenitori ZIP64 e multi-disco producono diagnostiche esplicite e gli archivi annidati restano opachi. Un errore globale del contenitore lo respinge, mentre gli errori per membro mantengono risultati indipendenti. L’annullamento viene controllato ai confini di file e di parsing e durante l’analisi del bytecode.
- Le fixture in `unittests/jvm/fixtures` registrano sorgenti proprie, flag del compilatore, hash e osservazioni indipendenti di `javap -v -p -c -s`. `qualify.py` le rigenera dalle toolchain locali (`--jdk8`, `--jdk11`, `--jdk17`, `--jdk21`, `--current`, `--ecj`, `--kotlin` ripetibile), e `qualify_behavior.py` esegue le build originale e recuperata con lo stesso harness. L’analisi in produzione legge solo i byte dell’artefatto.

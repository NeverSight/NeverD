**Lingue**: [English](../python-recovery.md) | [简体中文](../zh-CN/python-recovery.md) | [繁體中文](../zh-TW/python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](../ko/python-recovery.md) | [Français](../fr/python-recovery.md) | [Deutsch](../de/python-recovery.md) | [Español](../es/python-recovery.md) | [Italiano](python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← Indice della documentazione](README.md)

# Recupero degli artefatti Python

Trascina il file nell’[ambiente di lavoro](gui.md) per confrontare il sorgente con le istruzioni originali.

> Questa pagina riassume la [guida in inglese](../python-recovery.md). Mantiene i comandi, gli input supportati, la tabella delle versioni di CPython, i campi e i limiti del report e i comandi di qualifica; il dettaglio della copertura di ogni fixture resta nella guida in inglese.

Usa **Palette dei comandi → Recupera il sorgente Python…** oppure `neverd python` per esaminare un file o una directory PyInstaller. Entrambi usano lo stesso lettore C++ offline e lo stesso report `language-recovery-v1`. Il lettore tratta gli oggetti codice come dati, quindi il recupero non richiede un interprete Python né un packager.

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

Gli ID dei componenti si leggono nell’inventario; gli ID delle funzioni appartengono al report del componente selezionato o degli script di avvio. La vista pacchetto predefinita mostra gli script di avvio e seleziona l’ultimo script nell’ordine di esecuzione. Seleziona un modulo per richiederne le funzioni, oppure un’istruzione per saltare alla sua riga ricostruita, quando disponibile. **Evidenze** espone le stesse diagnostiche e corrispondenze del JSON. Copia ed esportazione del sorgente riguardano la funzione selezionata, l’esportazione del report include l’inventario completo della richiesta e ogni esportazione su file richiede un percorso nuovo. Ctrl+C o **Annulla** arresta il job.

L’esportazione del sorgente Python riesce quando il corpo richiesto è disponibile, e l’esportazione JSON riesce per i report completi di sorgente, disassemblato e inventario. Un job parziale o fallito scrive comunque il proprio JSON diagnostico e restituisce uno stato diverso da zero. Il comando nativo esporta i byte selezionati dopo aver ricontrollato il loro SHA-256, apre una normale sessione di analisi nativa e stampa le funzioni scoperte; **Apri nell’analisi nativa…** esegue lo stesso controllo di identità prima di aprire il file nell’ambiente desktop.

## Input

| File | Evidenze e risultato |
| --- | --- |
| `.py` originale | `extracted_source`. Le esportazioni conservano i byte esatti, inclusi BOM e fine riga. UTF-8, ASCII e Latin-1 hanno una vista testuale; le altre codifiche conservano byte esportabili e una diagnostica di visualizzazione. |
| `.pyc` | Il magic number determina i layout di oggetti codice, opcode e tabella delle righe, e gli header di timestamp o di hash mantengono i propri campi. Stabilire se il file sorgente è aggiornato richiede l’originale corrispondente. |
| Codice marshal grezzo | Un file `.marshal` richiede un profilo CPython qualificato indicato esplicitamente. Il codice impacchettato ricava la versione dal cookie che lo contiene o dal magic number PYZ, e evidenze discordanti producono una diagnostica. |
| PyInstaller onefile, onedir, CArchive e PYZ | Nomi, intervalli e sovrapposizioni dei membri vengono validati prima di espandere i membri zlib. L’inventario copre script di avvio, moduli, pacchetti, dati e immagini native; le dipendenze esterne conservano i nomi di pacchetto e di membro, con `missing_member` per le voci non risolte. |
| Cython, Nuitka e altre immagini native | Gli oggetti Mach-O, ELF e PE validi vengono instradati al backend nativo, e un simbolo `PyInit_` identifica l’evidenza di un’estensione. Le immagini senza simboli possono conservare solo il formato nativo. |
| Ren’Py | Il profilo `renpy` accetta sorgenti Python supportati, bytecode su disco e membri PyInstaller con evidenze di versione. I contenitori di script Ren’Py (`.rpyc`) non sono supportati. |

## Tabella delle versioni di CPython

Ogni riga usa un file di bytecode prodotto dall’interprete CPython indicato. La fixture contiene un modulo, due oggetti codice annidati, aritmetica e una condizione; il disassemblato del compilatore fornisce offset di byte e mnemonici indipendenti, e l’esecuzione del modulo recuperato sullo stesso interprete verifica entrambi i rami e i risultati delle funzioni. Un magic number identifica un layout su disco, e più versioni di patch possono condividerlo.

| CPython | Generatore testato | Byte magici, in ordine di file |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1 e 1.2 condividono la stessa firma su disco e lo stesso layout delle istruzioni: il rilevamento automatico riporta entrambi i candidati e un profilo esplicito seleziona il generatore registrato. CPython 0.9.8 omette i nomi del codice, quindi i nomi delle funzioni derivano da un’assegnazione circostante dimostrata.
- Le funzioni annidate si selezionano in modo indipendente, e i loro report indicano se i valori predefiniti dei parametri derivano da un binding della funzione circostante o se erano disponibili solo i nomi dei parametri dell’oggetto codice. Un operando mancante, un’istruzione non supportata o una regione di pulizia non dimostrata portano una diagnostica propria della funzione, e le funzioni sorelle qualificate restano accessibili.
- CPython 3.11 e successivi conservano gli intervalli della cache su disco, i dati di posizione e le regioni della tabella delle eccezioni. Le funzioni fuori dalle regole sorgente verificate conservano le evidenze delle istruzioni decodificate.

## Leggere il report

- `components` memorizza il nome logico del membro, il padre, l’ID, la dimensione, lo SHA-256 del contenuto e il backend; i membri compressi registrano anche dimensione e hash memorizzati. `stored_offset` è relativo al contenitore immediato, mentre `stored_file_offset` e `data_file_offset` sono presenti quando si conosce la posizione fisica in un file di supporto. La radice onedir calcola l’hash dei nomi ordinati e delle identità dei file.
- `functions` fornisce gli offset dell’oggetto codice e del bytecode nel componente espanso; a decodifica completata, ogni istruzione ha un PC in byte, un offset nel componente, una lunghezza codificata e successori del flusso di controllo validati. `original_line` si riferisce alla tabella delle righe del compilatore e `source_line` alla funzione mostrata. Per 3.11, `opcode_pc` identifica l’opcode dopo eventuali prefissi di operando, `cache_units` conta le celle di due byte finali e `exception_regions` fornisce gli intervalli di byte protetti semiaperti, i target dei gestori, la profondità di unwind e il flag dell’istruzione salvata.
- Un'istruzione il cui operando designa una voce dell'oggetto codice riporta `argument`: la costante scritta in Python, il nome, la variabile locale, di cella o libera, il confronto, oppure l'operatore di `BINARY_OP`, `IS_OP` e `CONTAINS_OP`. Una voce più lunga di 48 byte è indicata dalla sua posizione, ad esempio `constants[6]`. Ogni funzione elenca le tabelle indicizzate dai suoi operandi: `constants` (ciascuna mostrata fino a 1.024 byte e segnata dove è tagliata, `null` oltre i 256 KiB di testo di costanti del lavoro, con `constants_complete: false`), `names`, `locals` e, prima della 3.11, `cells` e `free`.
- `reconstructed_source` e `extracted_source` pubblicano sorgente di provenienza distinta, e `disassembly_only` pubblica le evidenze decodificate. `available` identifica un modulo impacchettato selezionabile e `metadata_only` descrive l’inventario o un percorso nativo. Gli esiti parziali, malformati, non supportati, mancanti, annullati, di I/O e di budget conservano stati espliciti. Nell’estrazione che preserva i byte, `source_base64` ha la precedenza sul testo di visualizzazione facoltativo.
- Un job ammette 256 MiB di input, 32 MiB per membro decompresso e 128 MiB di espansione cumulativa. Gli altri limiti sono 4.096 componenti, profondità 64, 131.072 oggetti e slot marshal, 1.024 oggetti codice, 16.384 parole di istruzione, 1 MiB di budget di lavoro sul sorgente e 4 MiB di report serializzato. Una diagnostica di budget identifica il lavoro che non è stato possibile terminare.

## Riprodurre la qualifica

- I sorgenti propri e i manifest sotto `unittests/python/fixtures` registrano versione del generatore, piattaforma, architettura, flag di build, digest, byte e osservazioni indipendenti delle istruzioni. Il normale CTest usa gli artefatti memorizzati e non richiede alcun generatore; il confronto del comportamento vale solo per questi programmi controllati.
- Con CPython 3.10.16, `python unittests/python/qualify.py --neverd /path/to/neverd` confronta le osservazioni ottenute ricompilando l’originale proprio e il suo testo recuperato con la stessa ottimizzazione. Aggiungi `--check-producer` (con PyInstaller 6.16.0 e Clang) per rigenerare gli input del manifest e `--bundles` per costruire distribuzioni onefile e onedir complete. Con CPython 3.11.11, `python unittests/python/qualify311.py` riproduce il layout su disco e il riferimento di unwind.
- Per ogni voce di `fixtures/releases.json`, esegui `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd`. Rigenera il bytecode proprio, confronta offset e nomi delle istruzioni ed esegue solo il programma di test recuperato.

I layout di bytecode, posizioni, eccezioni e packaging dipendono dalla versione. Riferimenti: [disassemblato di CPython 3.10](https://docs.python.org/3.10/library/dis.html), [disassemblato di CPython 3.11](https://docs.python.org/3.11/library/dis.html), [codifica delle posizioni di 3.11](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md), [tabelle delle eccezioni di 3.11](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt), [PEP 552](https://peps.python.org/pep-0552/), [PEP 626](https://peps.python.org/pep-0626/) e [formati di archivio PyInstaller](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives).

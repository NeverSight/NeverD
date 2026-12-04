**Lingue**: [English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← Indice della documentazione](README.md)

# Scansione nativa della sicurezza della memoria

> Questa pagina riassume la [guida in inglese](../memory-safety-scan.md). Mantiene i comandi, i campi del report, i codici di uscita, i target ELF supportati e i limiti; i contatori dettagliati e le regole di prova di Audit restano nella guida in inglese.

Esegui la scansione statica solo su un binario di tua proprietà o che sei autorizzato a valutare. Per impostazione predefinita controlla durata degli oggetti, inizializzazione, limiti e stringhe di formato.

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

Quando copi una build macOS, tieni insieme `neverd` e la relativa `libneverd.dylib`. La CLI cerca l’SDK nella propria directory, quindi la coppia copiata può essere eseguita direttamente.

Nell’ambiente desktop apri il binario e scegli **Opzioni → Analisi → Analisi della sicurezza della memoria**. Seleziona gli analizzatori e fai clic su **Analizza**. La riga di stato di ogni analizzatore mostra la sua copertura. Seleziona un rilevamento per esaminarne l’ambito, le evidenze e la sorgente. Con gli stessi input e le stesse impostazioni, la CLI e l’ambiente desktop producono lo stesso report.

## Puntatori ai dati

`neverd scan binary --data-ptr` scrive un report JSON `neverd.data-ptr-scan` v1 sull’output standard o in `-o file`. Il loader nativo sceglie ISA, ABI, larghezza dei puntatori e ordine dei byte. PE/COFF ed ELF usano `.data`; Mach-O usa `__data`.

- `code_references` conta le istruzioni distinte con un riferimento recuperato in lettura, scrittura o indirizzo verso `.data`. Un’istruzione che legge e scrive lo stesso oggetto conta una volta. `incomplete_functions` conta le funzioni visitate con una decodifica incompleta o un’istruzione non sollevata; i loro riferimenti recuperati contribuiscono comunque.
- `data_pointers` conta gli slot a larghezza piena di `.data`, supportati dal file, la cui rilocazione si risolve in una sezione dati leggibile e non eseguibile. Slot distinti possono puntare allo stesso oggetto, e rimuovere le rilocazioni può ridurre questo numero anche se i byte memorizzati restano identici.

I riferimenti al codice richiedono un indirizzo recuperabile in una funzione scoperta. I caricamenti attraverso tabelle di puntatori modificabili, come gli accessi basati su GOT nel codice PIC di MIPS e PowerPC, possono lasciare ignoto l’indirizzo finale, e un’immagine strippata può perdere i confini delle funzioni. Consulta `functions_scanned` insieme ai contatori. Per MIPS, RISC-V e PowerPC, analizza immagini ELF collegate.

In caso di successo restituisce 0. Una sezione dati mancante, una scansione annullata o un’opzione di sicurezza della memoria incompatibile restituisce 1. I chiamanti dell’SDK possono usare `neverd_session_data_ptr_scan_json` o, in Python, `Session.scan_data_pointers()`.

## Leggere un report

A livello superiore `schema` è `neverd.memory-safety-scan` e `schema_version` è `1`. Il report registra formato e architettura dell’immagine, un verdetto aggregato, due riepiloghi degli analizzatori e un elenco di rilevamenti raggruppati. Vedi lo [schema JSON](../memory-safety-scan-v1.schema.json).

Ogni osservazione in `findings[].observations` indica il proprio `analyzer` e porta il `finding` completo, con provenienza dei simboli, raggiungibilità ed evidenze. I gruppi identificano una `property`, una `location` nell’immagine caricata e lo `scope` analizzato. Proprietà o ambiti distinti sulla stessa istruzione formano gruppi separati.

| Stato dell’analizzatore | Significato |
| --- | --- |
| `completed` | L’analizzatore ha terminato il proprio inventario. Alcune proprietà possono restare `UNKNOWN`. |
| `disabled` | Il chiamante ha scelto l’altro analizzatore. |
| `canceled` | Un punto di controllo di annullamento ha fermato l’analizzatore. |
| `unsupported` | L’input o il sollevamento recuperato non poteva sostenere l’analisi richiesta. Il riepilogo ne indica il motivo. |
| `budget_exhausted` | Un limite di sollevamento o di analisi ha accorciato la copertura. |
| `failed` | La richiesta o l’analizzatore è fallito. Il riepilogo riporta una diagnostica. |

`coverage_complete` significa che tutti gli analizzatori **selezionati** hanno concluso il proprio inventario entro il budget. `ok` significa che almeno un analizzatore ha concluso il proprio passaggio o ha prodotto osservazioni prima di fermarsi. Qualsiasi rilevamento `UNSAFE` accertato produce il codice di uscita **2**, anche se un altro analizzatore si è fermato. Senza un rilevamento di questo tipo, un’osservazione non conclusiva o un analizzatore selezionato incompleto producono `UNKNOWN` e il codice di uscita **1**. Altrimenti il verdetto è `SAFE` entro i controlli statici selezionati e il codice di uscita è **0**. Anche gli errori di argomenti, di caricamento dei file e di output restituiscono **1**.

Quando Audit raggiunge il passaggio sulla memoria, `analyzers.audit.direct_read_initialization` conta le letture dirette visitate, ciascuna in esattamente una riga. Un `outside_or_unresolved` diverso da zero significa che Audit non ha potuto dimostrare né l’inizializzazione dell’intera lettura da parte dello store precedente né che si tratti di uno slot dello stack locale, per esempio con storage del chiamante o un indirizzo non risolto. Può accompagnare `SAFE` e `coverage_complete: true` e lascia aperta l’inizializzazione di quei byte. Per le letture indicizzate a runtime, `analyzers.audit.indexed_read_output` indica se i byte sono stati scritti prima della lettura e se raggiungono l’output della funzione.

## ELF MIPS, PowerPC e RISC-V

Lo stesso comando `neverd scan` legge architettura, ordine dei byte e ABI dall’ELF. CLI, worker desktop e SDK condividono questa selezione.

| Target ELF | Caso di controllo collegato della lettura dello stack |
| --- | --- |
| MIPS32r2 o32 e MIPS64r2 n64, big- e little-endian | `UNSAFE`: individua la lettura non inizializzata e la sua funzione. |
| MIPS64r2 n32, big- e little-endian | `UNSAFE`: verifica inoltre la condizione di parola con segno a 32 bit sul registro di stack a 64 bit. |
| MIPS III o32, big- e little-endian | Un accesso che richiede la traduzione MMU a runtime produce `UNKNOWN` con `unresolved-memory-translation`. |
| PowerPC32 e PowerPC64 ELFv1/ELFv2, big- e little-endian | `UNSAFE`: individua la lettura non inizializzata e la sua funzione. |
| RISC-V ILP32, LP64, ILP32D e LP64D, little-endian | `UNSAFE`: individua la lettura non inizializzata e la sua funzione. |

Per ricostruire i casi di controllo collegati, esegui `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld` con Clang/LLD 22 e GNU PowerPC64 binutils 2.40. GNU ld fornisce i descrittori di funzione ELFv1.

## Proprietà dell’heap e file di debug associati

Una chiamata a `malloc` può lasciare il suo puntatore nel registro di ritorno dell’ABI anche in una funzione `void`. Una dichiarazione corrispondente permette alla scansione di distinguere questa perdita da una funzione che trasferisce la proprietà al chiamante. Su PE x64 e ARM64, la scansione controlla l’identità del PDB, il contributo di codice della procedura e il tipo di ritorno CodeView. Per un dSYM Mach-O esterno, immagine e file associato devono avere la stessa architettura e lo stesso UUID di build; una mappa da sola fornisce solo i nomi. Se il contratto di ritorno resta non risolto, la scansione riporta `UNKNOWN` per questo schema.

## Limiti ed evidenze

Una scansione usa un’immagine caricata, un sollevamento nativo e un insieme di fatti interprocedurali e di siti risolti nel catalogo. Ogni analizzatore applica i propri budget abituali per percorsi, passi, cicli, profondità delle chiamate, punto fisso e solver, e la scansione accetta opzioni per simboli, catalogo e budget. Ctrl-C nella CLI o **Annulla analisi** nell’ambiente desktop richiede un arresto cooperativo; il passaggio in corso può concludersi prima del checkpoint successivo e le evidenze del lavoro completato restano nel report. Il worker desktop segnala un errore se una risposta supera il proprio limite di trasporto di 8 MiB; per scrivere un report più grande usa `neverd scan program -o scan.json`.

La scansione non richiede né l’esecuzione del target né un’installazione di Lean. Il report della versione 1 contiene solo osservazioni statiche e non emette certificati di prova, quindi gli obblighi non risolti mantengono il verdetto `UNKNOWN`. Vedi [le evidenze condivise e il pilota M3, #1675](https://github.com/NeverSight/NeverD/issues/1675).

## SDK

In C, chiama `neverd_session_scan_json(session, NULL)` per i valori predefiniti. Per scegliere un solo analizzatore, inizializza a zero `neverd_scan_options`, imposta `struct_size` e indica `NEVERD_SCAN_AUDIT` o `NEVERD_SCAN_HUNT` in `analyzers`. Per sostituire catalogo o budget, passa in `analysis` un `neverd_safety_options` preso in prestito. Il callback facoltativo `cancel` e il suo `context` restano in prestito fino al ritorno. Rilascia il JSON con `neverd_free_string`. In Python, `Session.scan(analyzer="both")` restituisce lo stesso report come mappatura, inclusi i risultati parziali. Vedi [limiti dell’analisi e campi delle evidenze](memory-safety.md).

**Lingue**: [English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← Indice della documentazione](README.md)

# Riconoscimento delle librerie e viste del sorgente

> Questa pagina riassume la [guida in inglese](../library-recognition.md); i dettagli delle singole fixture e i casi limite della compressione restano lì.

I pacchetti di caratteristiche delle librerie associano evidenze a funzioni e istruzioni esistenti e offrono identità leggibili e compressioni reversibili del sorgente in HighC e LLVMC. Il riconoscimento non sostituisce alcun corpo di funzione, non aggiunge un chiamato a un’operazione inline, non modifica gli argomenti di una chiamata e non autorizza la riscrittura del binario.

## Profili supportati

L’albero `signatures/features` fissato contiene 59 regole; la sua tabella di copertura (`signatures/features/COVERAGE.md`), i manifest e gli output archiviati del compilatore registrano origini, hash, toolset e configurazioni.

| Profilo | Operazioni (regole) |
| --- | --- |
| libc++ `cc7be199`, Clang 22.1.6, arm64 Mach-O, C++17, O2 | `basic_string<char/wchar_t>` e `vector<uint32_t/uint64_t>`: size, empty, data, capacity (16) |
| MSVC STL 14.44.35207, x64 PE/COFF, `/MT`, C++17, O2 | gli stessi accessor di stringa e di vector (16) |
| Stringhe ATL/MFC sul profilo MSVC, `StrTraitATL<ChTraitsCRT>` | costruzione, copia, assegnazione, GetBuffer, ReleaseBuffer (10 regole di byte per l’intera funzione); length, empty, data (6 regole di espressione) |
| ATL COM sul profilo MSVC, `CComPtr<IUnknown>` | costruzione, copia, assegnazione, rilascio, distruzione (6) |
| musl 1.2.5, Clang 22.1.6, x64 ELF | memcpy, memmove, memset, memcmp, strlen (5 regole di byte per l’intera funzione) |

Ogni regola richiede un’evidenza indipendente: un simbolo di membro o un tipo di ricevente autenticato con layout e flusso di dati (STL, stringhe ATL/MFC), l’identità del ricevente con slot virtuali, guardie, store e ordine di AddRef/Release (COM), oppure pattern di byte interamente verificati (libc). Le regole CString e libc dichiarano solo la copertura dell’intera funzione.

I nomi generici di costruttore, distruttore e assegnazione C++ non identificano da soli alcuna libreria, e una revisione del sorgente indica l’origine di una regola, non la versione usata per compilare un obiettivo. Altri layout, allocatori o trait, `vector<bool>`, configurazioni di debug o di hardening, altre architetture, LTO e le imitazioni strutturali prive di simboli e di un’identità indipendente del ricevente restano non classificati.

## Caricamento e ispezione

Usare un singolo file di caratteristiche o la selezione automatica da un albero di firme:

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` restituisce `schema_version:1` e un array di pagine di sorgente C. Richiede `--func` e il linguaggio C predefinito (con `--llvm` facoltativo) e non si combina con `--no-opt` né con la devirtualizzazione. Limiti: 2 MiB per pagina, 32 MiB per funzione e 64 MiB per il risultato JSON della CLI; superarne uno è un errore.

Nell’ambiente di lavoro aprire il binario, scegliere **File → Carica file → File di firme FLIRT...** e selezionare un pacchetto di caratteristiche `.json` o un file `.pat`. Nei pannelli C e LLVMC l’interruttore **Comprimi codice di libreria** mostra ogni operazione di libreria riconosciuta come riepilogo su una riga; fare clic su un riepilogo o premere + del tastierino numerico ne ripristina il sorgente. Copia ed esportazione conservano il sorgente completo. Caricare un altro pacchetto invalida l’analisi e lo stato di compressione, mentre un pacchetto rifiutato mantiene l’ultimo snapshot valido.

## Contratto di identità e mappatura

La sessione mantiene separati i nomi grezzi, i nomi di linkage, i nomi visualizzati e gli identificatori C emessi. Prevalgono i nomi dell’utente, seguiti da informazioni di debug, simboli, importazioni/esportazioni e dati MAP del linker; una corrispondenza univoca dell’intera funzione diventa il nome visualizzato solo se non esiste un nome autorevole. Il riconoscimento non genera una libreria di tipi STL, quindi le viste basate su PDB che citano tipi di record esterni come `vector` o `basic_string` continuano a non compilare da sole.

`neverd_resolve_addr` espone, facoltativamente, `display_name`, `linkage_name`, le origini di nome e visualizzazione, `recognition_state` e `library_annotations`; elenchi di funzioni, riferimenti incrociati, grafi di chiamata e pagine di sorgente condividono questa identità. Le query precedenti all’analisi restituiscono `pending`, non «nessuna corrispondenza».

`neverd_ir_view_json` aggiunge `function_identity` e `library_regions` alle pagine C. Una regione riporta un ambito (`whole-function`, `inline-expression`, `inline-region` o `call-site`), le occorrenze originali, gli hash di regola, profilo ed evidenza e intervalli di byte UTF-8; le regioni di punto di chiamata riportano anche l’indirizzo `callee` originale e `callee_identity`. Nessuna struttura dell’ABI C cresce e i client esistenti possono ignorare questi campi facoltativi. Vedere il [protocollo del worker](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping).

Riconoscimento e comprimibilità sono risultati distinti. Una compressione richiede che ogni occorrenza mantenuta sia mappata per intero sul sorgente effettivamente emesso e che l’emissione marcata riproduca il C ordinario byte per byte prima di pubblicare qualsiasi intervallo; le osservazioni eliminate o ambigue restano sconosciute e le regioni sovrapposte restano espanse, salvo che un’operazione contenitrice dimostrata possieda una compressione annidata. La gestione delle eccezioni non è rivendicata: destinazioni di cleanup sconosciute, metadati parziali e percorsi di eccezione non supportati non possono dimostrare una policy COM.

## Verifica

Compilare ed eseguire `NeverDLibraryRecognitionTests` e `NeverDSessionCAPITests` come descritto nella [guida ai test](testing.md). Usano gli output originali del compilatore del repository delle caratteristiche e coprono tutti e cinque i profili, i quasi-errori, i conflitti, la priorità dei nomi e la mappatura reversibile del sorgente. La [ricevuta del consumatore](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md) registra la revisione del motore testata, i conteggi esatti, i fallimenti di base e la copertura saltata; una matrice di profili superata non implica né un aggregato di test verde per l’intero repository né il supporto di una configurazione di runtime non testata.

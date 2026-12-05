**Lingue**: [English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← Indice della documentazione](README.md)

# Analisi Web offline

> Questa pagina riassume la [guida in inglese](../web-analysis.md); l’elenco completo dei comandi, le sequenze di chiamate, le regole di ogni profilo e le tabelle dei limiti restano lì.

Il comando `neverd web` e l’API C indipendente ispezionano file ammessi senza eseguirli. Offrono inventario immutabile degli artefatti, query sulla sintassi JavaScript e sui binding lessicali, valori primitivi delimitati, metadati prudenziali sugli effetti, ricevute di riscrittura, evidenza dei moduli, partizioni dei bundle, viste del sorgente riviste e decodifica delle source map. I profili [Bun](web-bun-profile.md), [ASAR](web-asar-profile.md) e [HTML](web-html-profile.md) alimentano la stessa API di analisi con sorgente, asset, source map e cache. Il lavoro più ampio su JavaScript, pacchetti, desktop e protocolli è ancora in corso; vedere il [registro di implementazione](../web-analysis-implementation.md) e la [matrice di supporto](../web-support-matrix.md).

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

La guida in inglese elenca tutte le forme di comando, comprese quelle per pacchetti, archivi, desktop, Bun, ASAR, HTML e nativo. I comandi riusciti emettono JSON delimitato da a capo, e un comando su un sorgente con sintassi rifiutata emette il riepilogo diagnostico e restituisce uno stato di uscita diverso da zero. L’output ordinario contiene identità, hash, dimensioni, tipi di sintassi e posizioni; percorsi, identificatori, valori letterali, URL delle map e testo sorgente incorporato sono omessi sotto `metadata-only-v1`. Il comando esplicito `view` emette una proiezione di visualizzazione strutturale con etichette al posto di nomi, valori e commenti, mai JavaScript trasformato eseguibile. Il comando separato `bun-export` divulga esplicitamente sorgente grezzo e nomi in una nuova directory locale (vedere l’[esportazione Bun locale](web-bun-profile.md)).

`rewrite` e `bun-rewrite` analizzano un passaggio esplicito di riscrittura primitiva o di ridenominazione lessicale e stampano solo metadati. `rewrite-export` e `bun-rewrite-export` richiedono quella ricevuta di anteprima esatta e una nuova directory locale, e nessun candidato grezzo viene esposto tramite il worker o MCP. I controlli di sostituzione locale non stabiliscono l’equivalenza dell’intero programma né della riflessione sul sorgente. Vedere il [profilo di riscrittura primitiva](web-source-rewrite-profile.md), il [profilo di ridenominazione lessicale](../web-scope-rename-profile.md) e il [profilo dei rami booleani](../web-boolean-branches-profile.md).

Tutto il codice di analisi e degli adattatori è C++, e il parsing di JavaScript incorpora un sottoinsieme fissato del parser/AST di Hermes. Non ci sono macchina virtuale JavaScript, valutazione del bersaglio, installazione di pacchetti, caricamento di plugin, analizzatore in sottoprocesso né risoluzione automatica di rete o file. I byte di input sono dati, compresi `eval`, `require`, gli import, i riferimenti alle source map e i file di configurazione eseguibili.

Altri profili, ciascuno con i propri limiti, trattano [stream](../web-stream-profile.md), [interfacce](../web-interface-profile.md), [pacchetti](../web-package-profile.md), [advisory](../web-package-advisory-profile.md), [valutazione e revisione](../web-package-assessment-profile.md), [metadati di attestazione](../web-package-attestation-profile.md), [archivi e integrità](../web-package-archive-profile.md), [ZIP32](../web-zip-profile.md), [manifest desktop](../web-desktop-manifest-profile.md), [traccia di installazione](../web-package-install-profile.md), [confronto del comportamento](../web-package-behavior-diff-profile.md), [funzionalità della sintassi client](../web-client-feature-profile.md), [file di configurazione](../web-configuration-file-profile.md) e l’[adattatore MCP web](../web-mcp-profile.md). Nessuno installa pacchetti né avvia applicazioni, estensioni, runtime o helper nativi, e nessuno emette un verdetto su innocuità, editore o sicurezza.

## Ciclo di vita dell’SDK

Includere esplicitamente [`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h). Il tipo opaco `neverd_web_session_t` è indipendente dalla sessione binaria nativa, e le stringhe restituite si liberano con `neverd_free_string()`. Per questo dominio non si dichiara alcun binding Python. Il worker C++ espone le stesse operazioni con il prefisso `web_` e mantiene separati lo stato del progetto web e quello del progetto nativo (vedere il [protocollo del worker](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)).

1. Creare una sessione e ispezionare `neverd_web_capabilities_json()`.
2. Visualizzare in anteprima un file o una directory scelti esplicitamente; le opzioni non vuote richiedono `schema_version: 1`.
3. Confermare il token di anteprima; il lettore ricattura l’input e confronta l’identità dello snapshot prima della pubblicazione.
4. Interrogare le pagine degli artefatti con la revisione esatta come stringa decimale e inviare un ID di artefatto con un tipo di sorgente esplicito a `source_analyze`, oppure un ID di artefatto di map a `source_map_analyze`.
5. Eseguire `source_bindings_analyze`, `source_semantics_analyze`, `source_modules_analyze` o `source_bundles_analyze` su un sorgente analizzato e scorrerne i record in pagine da 1 a 512 voci.
6. Per visualizzare il sorgente, mostrare in anteprima una policy, ispezionarne i metadati degli intervalli, confermarne il token e leggere blocchi di testo delimitati.
7. Liberare ogni risposta posseduta e distruggere la sessione quando le chiamate in sospeso sono terminate.

Le chiamate di sessione sono sincrone e serializzate, e non esiste alcuna operazione di annullamento attiva. Un hook di allocazione del parser limita la sua arena e verifica una scadenza cooperativa, ma non c’è alcun limite RSS per l’intero processo. Tutte le cache sono limitate alla revisione pubblicata e svuotate a ogni importazione riuscita.

## Viste del sorgente riviste

`javascript-source-view-v1` conserva per impostazione predefinita solo la sintassi fissa e gli spazi ASCII, e sostituisce identificatori, letterali, commenti e hashbang. Le etichette `binding_N` sono alias di visualizzazione, non ridenominazioni che preservano la semantica, e struttura, conteggi, posizioni e hash restano visibili, quindi non è una garanzia di anonimato. Le operazioni `source_view_preview`, `source_view_records`, `source_view_commit` e `source_view_chunk` sono anche operazioni del worker: un’anteprima restituisce solo metadati e un token, ogni tentativo di conferma consuma il candidato in sospeso, e solo un token corretto lo pubblica.

Per divulgare localmente regioni originali, passare una policy di schema 1 con `locally_reviewed: true` e `reviewed_ranges` (fino a 64 intervalli non sovrapposti che coprono regioni lessicali o di layout complete). L’anteprima non divulga nulla, ed è necessaria una conferma successiva. L’SDK tratta la revisione locale come un’**asserzione del chiamante**, non come prova dell’approvazione di una persona né dell’autorizzazione a inviare quel testo a un modello o a un servizio di rete. Il testo restituito è contrassegnato `untrusted_target_source` e deve restare un dato inerte, e la CLI usa solo la policy strutturale predefinita.

## Navigazione del sorgente e ancore di archiviazione

`source_navigation_analyze` costruisce l’indice delimitato `javascript-source-navigation-v1`, e `source_navigation_records` pagina `functions`, `calls`, `references`, `features`, `desktop_bridges`, `config_merges` e `config_files`. Ogni riga conserva la propria identità AST e il proprio intervallo di byte UTF-8 originale. L’inclusione descrive la sintassi del sorgente, non l’attivazione a runtime, e i record riportano `runtime_target: not_proven` e `runtime_call_graph: not_analyzed`.

`source_anchor` restituisce solo metadati: righe e colonne UTF-16 a partire da zero, archiviazione originale e una proiezione facoltativa in una vista confermata. Gli estremi devono cadere su confini di scalari UTF-8 e di CRLF, e non se ne deduce alcuna associazione con source map né l’autenticità del produttore.

| Mappatura di archiviazione | Significato |
|---|---|
| `byte_identity` | Byte esatti nel sorgente originale ammesso, in un membro ASAR disponibile o in un membro client Bun convalidato come UTF-8 |
| `unicode_boundary_conversion` | Intervallo originale esatto ottenuto con lo stesso decoder Latin-1/UTF-16LE dell’estrazione del sorgente Bun |
| `containing_compressed_frame` | Frame Zstd completo di una source map Bun; non esiste un offset compresso per carattere |
| `encoded_member_not_located` | Un membro JSON `sourcesContent` decodificato; gli offset codificati grezzi sono null |

I comandi `bun-navigate`, `bun-view` e `bun-anchor` selezionano un indice di modulo a partire da zero e un tipo di sorgente espliciti nella stessa pipeline in-process, senza file temporaneo né estrattore esterno.

## Evidenza Electron

Le query Electron su manifest e sorgente (`electron-manifest`, `electron-source`, `asar-electron`, `bun-electron`) sono utilizzatori indipendenti che trattano solo metadati. I nomi nel sorgente non autenticano le API, e instradamento a runtime, ruoli dei processi e copertura dell’intera applicazione restano non dimostrati. Comandi, limiti e casi di rifiuto sono nel [profilo Electron](web-electron-profile.md).

## Passaggio esplicito al nativo

`native_open` seleziona un’occorrenza di file originale, una regione di asset Bun estratta o un membro ASAR disponibile. Un runtime Bun va selezionato come intero contenitore originale, perché prefissi nativi, cache JSC, sorgente codificato e regioni delle source map non sono immagini native indipendenti. I byte selezionati vengono copiati dallo spool immutabile in un buffer di input nativo delimitato (limitato a 256 MiB) e lo SHA-256 completo viene confrontato con l’occorrenza acquisita; nessun percorso dell’host viene riaperto. Un Mach-O universale viene rifiutato finché non si può selezionare esplicitamente una slice.

L’ABI C restituisce un nuovo `neverd_session_t` posseduto, distrutto con `neverd_session_destroy`. `native_metadata` riporta provenienza e conteggi senza nomi né stringhe grezze, e `native_analyze` esegue esplicitamente la pipeline nativa statica esistente, il cui `pipeline_status` è distinto dalla copertura dell’intera applicazione. Le sessioni native basate su snapshot non hanno un percorso di file, quindi la persistenza delle annotazioni dipendente dal percorso e il patching binario falliscono esplicitamente. I comandi `native`, `bun-native` e `asar-native` si limitano a caricare e riportare, e le loro varianti `-analyze` richiedono l’analisi statica. Le query dell’SDK nativo possono esporre simboli e stringhe originali, quindi i chiamanti devono applicare la propria policy di divulgazione.

## Archiviazione dei byte originali

Le importazioni POSIX vengono trasmesse in uno spool temporaneo privato per snapshot, creato in modo esclusivo con modalità `0600` e scollegato prima di copiare i byte di destinazione. Non viene esposto alcun percorso né descrittore temporaneo, e le porzioni di byte originali mantengono in vita la propria archiviazione, così modifiche, sostituzioni o cancellazioni successive non possono alterare l’evidenza. I limiti predefinito e massimo sono 512 MiB per snapshot e 256 MiB per membro originale, e una sessione conserva al massimo 1 GiB di byte originali. Lo snapshot è effimero, non è un’esportazione né un archivio persistente di evidenza. Windows implementa il lettore `windows-ntfs-handle-v1` per NTFS locale fisso, seguito nella [linea di prodotto Windows](../web-windows-product.md).

## Binding lessicali ed effetti

Il profilo dei binding risolve le identità delle dichiarazioni attraverso gli ambiti di script, modulo, CommonJS, funzione, blocco, ciclo, catch, switch e classe. `lexical_binding` collega un’occorrenza di identificatore a una famiglia di dichiarazioni e non dimostra alcun valore, inizializzazione o raggiungibilità a runtime, e `external` significa solo che il nome è assente dal sorgente fornito. La ricerca con `with` e le possibili dichiarazioni di un eval diretto producono classificazioni dinamiche. Una semantica di nodo sconosciuta o un errore di budget non pubblicano alcun grafo parziale, e lo stato del binding `ok` non autorizza a riscrivere il sorgente.

`javascript-primitive-values-v1` valuta una lista bianca delimitata di letterali e operazioni primitive; identificatori, proprietà, chiamate e oggetti non vengono valutati, e i valori restano privati. `would_throw` descrive la valutazione di quel nodo, non la prova che l’esecuzione lo raggiunga. `javascript-conservative-effects-v1` riporta i possibili effetti della valutazione immediata separatamente dai corpi di funzione differiti, non è un grafo delle chiamate e dichiara sempre `authorizes_source_rewrites: false`. Per queste analisi la CLI restituisce 0 per risultati completati o parziali e 1 quando l’analisi non è disponibile, non è supportata o è esaurita.

## Moduli, bundle e source map

`javascript-module-evidence-v1` registra import ESM statici, export, re-export, espressioni di import dinamico e candidati sintattici `require(...)` / `require.resolve(...)` con i loro intervalli di byte originali, e nessuna richiesta stabilisce esecuzione o raggiungibilità. `admitted-relative-file-v1` confronta solo specificatori ESM statici letterali `./` o `../` con nomi esatti, sensibili alle maiuscole, già acquisiti in uno snapshot di directory. Una corrispondenza è un `exact_admitted_file_candidate` con `runtime_target_verified: false`, il che non stabilisce la configurazione del loader né la riuscita del linking. Per i sorgenti HTML inline, `html-inline-module-file-candidates-v2` applica il contesto del documento e della base (vedere il [contratto HTML](web-html-profile.md)).

`webpack5-basic-loader-v1` riconosce una IIFE anonima, sincrona e di primo livello con un prefisso di tabella, cache e loader, abbinata come albero sintattico. Intercettazione, dispatch con `.call`, chunk suddivisi e riscritture generali dei minificatori sono fuori dal profilo. I record di factory sono partizioni dell’unità analizzata invariata con intervalli di byte originali e digest SHA-256, e non inventano nomi di file né moduli eseguibili. Nessun risultato di bundle autorizza una riscrittura del sorgente né autentica un produttore.

Il decoder delle source map segue il sottoinsieme ammesso di [ECMA-426](https://tc39.es/ecma426/): map di base di versione 3 e sezioni di indice inline delimitate. Gli URL di sezione esterni vengono rifiutati, e `sourceRoot`, `file`, `sources` e i nomi non autorizzano mai I/O. Decodificare una map dimostra solo il suo formato ammesso: `source_map_lookup` accetta un ID di sorgente generato e una posizione di byte espliciti, e la sua associazione resta una `caller_assertion` con `provenance_verified: false`.

## Build e qualificazione

`NEVERD_ENABLE_WEB_ANALYSIS` controlla il backend e la sua sottoopzione `NEVERD_ENABLE_WEB_JAVASCRIPT` controlla il parser incorporato; se disattivato, l’API C mantiene stub non disponibili. `NEVERD_ENABLE_WEB_ASAR` richiede inoltre un’installazione preparata di ICU4C 77.1 con dati Unicode 16.0 e non ha alcun ripiego su strumenti esterni.

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

I test dell’SDK avviano la CLI C++ con un `PATH` inutilizzabile, esercitano codice bersaglio che non deve mai essere eseguito e verificano che i valori canary sensibili non entrino nell’output ordinario. Non qualificano ogni host, contenitore, funzionalità di sintassi o tetto di risorse; per i limiti vedere la [matrice di supporto](../web-support-matrix.md).

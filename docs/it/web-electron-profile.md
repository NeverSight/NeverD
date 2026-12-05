**Lingue**: [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← Indice della documentazione](README.md)

# Manifesto Electron ed evidenza dai sorgenti

> Questa pagina riassume la [guida in inglese](../web-electron-profile.md); le regole delle espressioni di percorso e la tabella completa dei budget restano lì.

Sono utilizzatori di evidenza in C++ nel processo, per artefatti acquisiti scelti esplicitamente e unità di sorgente analizzate. Integrano il [lettore ASAR](web-asar-profile.md); non autenticano una distribuzione Electron, non deducono la versione di runtime, non eseguono il codice dell’applicazione e non stabiliscono un grafo completo dell’applicazione.

## Candidati di ingresso del manifesto

`electron-40-package-entry-candidates-v1` legge JSON limitato da un file originale o da un membro ASAR disponibile. Un `main` assente, null, false, zero o stringa vuota seleziona il ripiego documentato `index.js`, una stringa non vuota è una dichiarazione e gli altri tipi di valore restano non supportati. `.mjs`, `.cjs` e il campo `type` forniscono un candidato di tipo di sorgente, mai una modalità di runtime verificata.

L’hash del manifesto deve corrispondere alla sua occorrenza acquisita. Un percorso di ingresso viene confrontato solo con membri esatti e disponibili sotto la directory del manifesto nello stesso spazio dei nomi acquisito; i membri ASAR usano lo spazio dei nomi virtuale dell’estrazione, inclusi i file non impacchettati associati. Non c’è ricerca per estensione, indice o pacchetto, né ripiego sull’host né recupero remoto, e i percorsi con componenti padre, assoluti, di dispositivo o non sicuri non autorizzano mai un’altra lettura. I campi di nome, versione e nome del prodotto sono registrati solo per presenza, una dipendenza Electron dichiarata è un metadato e non prova che sia installato un runtime, e la selezione riporta `framework_evidence: caller_selected_profile`.

## Confini visibili nel sorgente

`electron-static-boundaries-v1` si basa sui proprietari condivisi di sintassi, binding, moduli e valori primitivi finiti, e `javascript-module-origin-candidates-v2` fornisce la provenienza sintattica da import ESM e candidati require letterali, attraverso inizializzatori non riscritti, destrutturazione e accesso statico ai membri. Un alias non stabilisce mai inizializzazione, raggiungibilità, contenuto di oggetti, comportamento dei getter né un valore di funzione a runtime. Require oscurati, binding riassegnati, un possibile eval diretto, cicli di alias, membri calcolati e propagazione interprocedurale non inventano origini, e i nomi nel sorgente da soli non identificano un’API Electron.

L’utilizzatore riconosce la sintassi di modulo esplicita `electron`, `electron/main` o `electron/renderer`, inclusi gli import rinominati e la destrutturazione di require, in quattro categorie fisse:

- costruzione di `BrowserWindow`, opzioni preload dichiarate in modo univoco e chiamate a `loadFile` / `loadURL` su finestre costruite;
- candidati `webContents.send` / `postMessage` su finestre costruite;
- candidati `ipcMain` (handle/listen/rimozione) e `ipcRenderer` (invoke/send/listen/rimozione);
- candidati `contextBridge.exposeInMainWorld` e `exposeInIsolatedWorld`.

Ogni confine conserva il nodo e l’intervallo originali, l’indice della richiesta di modulo, l’ID di analisi e i nodi di costruzione, valore e API, così può essere collegato alle pagine dei moduli, alla navigazione, alle ancore di archiviazione del sorgente e alle viste di sorgente riviste. Canali, URL, percorsi e chiavi API esposte non fanno parte dell’output ordinario e i valori dinamici restano espliciti. Ogni riepilogo riporta `analysis_status: partial` e `runtime_targets_verified: false`: un conteggio zero significa nessuna corrispondenza con questo profilo, non l’assenza di IPC, e non viene emesso alcun verdetto su permessi, impostazioni di sicurezza predefinite, sfruttabilità o flusso dei messaggi a runtime.

## Interfacce e budget

L’API C aggiunge `neverd_web_electron_manifest_analyze_json`, `neverd_web_electron_source_analyze_json` e `neverd_web_electron_source_records_json`; le operazioni del worker usano gli stessi nomi senza `neverd_` e `_json`. I campi sconosciuti vengono rifiutati, i risultati usano revisioni web esatte e la politica condivisa `metadata-only-v1`, e l’analisi del manifesto resta disponibile senza il parser JavaScript mentre le operazioni sui sorgenti restituiscono `capability_unavailable`.

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

Gli indici sono indicativi: scegliere la posizione reale dell’artefatto acquisito, del membro o del modulo Bun; `-` lascia non associate le risorse non impacchettate di ASAR. Non viene creato alcun file JavaScript temporaneo, eseguito alcun eseguibile esterno né avviato il bersaglio. I budget, come 1 MiB di byte di manifesto, 2000000 di passi di analisi, 10000 record di confine e pagine da 1 a 512 voci, sono limiti per analisi, non una garanzia di memoria o tempo per l’intero processo.

## Selezione esplicita dei sorgenti e correlazione dei canali

`electron-scoped-channel-candidates-v1` accetta un manifesto analizzato e da 1 a 16 coppie sorgente/evidenza scelte esplicitamente, ciascuna un membro acquisito esatto sotto la directory del manifesto in un unico spazio dei nomi delle occorrenze. Un file non impacchettato e la sua occorrenza ASAR restano identità distinte anche se i byte coincidono, e l’analizzatore non scopre né importa mai sorgenti. I canali costanti privati si confrontano per uguaglianza UTF-16 esatta, e le loro identità derivano dall’intero ambito selezionato e dall’ordinale della prima occorrenza.

Il risultato raggruppa i candidati IPC e conta le coppie compatibili (renderer invoke e main handle, renderer send e main listen, webContents send e renderer listen) senza costruire ogni coppia. Gli argomenti dinamici, assenti o non stringa mantengono endpoint non risolti, e le chiavi ContextBridge non sono nomi di canali IPC. Le opzioni sono `{"schema_version":1,"source_ids":[...]}` più l’ID dell’artefatto del manifesto, passate a `neverd_web_electron_ipc_analyze_json` e `neverd_web_electron_ipc_records_json` oppure a `web_electron_ipc_analyze` / `web_electron_ipc_records` del worker.

Tutti i risultati restano parziali: `scope_evidence` è `caller_selected_manifest_and_sources`, `selection_complete` è false e `runtime_routing_verified` / `process_roles_verified` sono false. Stringhe uguali non dimostrano che le chiamate vengano eseguite, che le loro API siano intatte, che le due estremità si trovino in processi compatibili o che i messaggi raggiungano un gestore attivo.

## Candidati di ingresso preload e renderer acquisiti

`electron-captured-entry-candidates-v1` riusa lo stesso proprietario di ammissione. Richiede evidenza di manifesto e di sorgente in cache ma nessuna analisi IPC, e confronta solo membri esatti e disponibili dello spazio dei nomi acquisito: niente ricerca per nome base, ripiego sull’estensione, consultazione del file system, analisi HTML automatica o chiusura degli import.

`javascript-captured-portable-path-candidates-v1` gestisce le espressioni di percorso private. Le sue radici sono `__dirname`/`__filename` di CommonJS non riscritti, `app.getAppPath()` e `import.meta.url`; alias semplici, concatenazione di stringhe, template, chiamate native a join, resolve, normalize e dirname di `path`/`node:path`, e fileURLToPath e costruttori URL di `url`/`node:url` seguono regole finite in uno spazio dei nomi virtuale della radice acquisita. Letterali assoluti esterni, directory di lavoro sconosciute, uscite dalla radice, componenti non sicuri, ricerca dinamica, eval diretto e risultati interprocedurali vengono rifiutati, e i riferimenti con query, frammento o URL assoluto restano fuori dal profilo.

Le voci rimandano a confine, radice del percorso e operazione e riportano un rifiuto fisso o uno stato di membro esatto, ma percorsi e URL non compaiono mai nell’output. Le operazioni sono `neverd_web_electron_entries_analyze_json`, `neverd_web_electron_entry_records_json`, `web_electron_entries_analyze` e `web_electron_entry_records`. I riepiloghi restano parziali, con `runtime_entries_verified`, `runtime_path_bases_verified` e `selection_complete` false e `html_analysis: not_analyzed`.

## Confini e adattatori correlati

Il [profilo HTML](web-html-profile.md) separato ispeziona candidati HTML e script scelti esplicitamente, e l’associazione degli ingressi non costruisce una chiusura completa di HTML o import. Instradamento dei canali a runtime, wrapper e flussi di dati generali, autenticazione della distribuzione e verifica della versione di runtime restano non qualificati. NW.js/VSIX, Tauri/Wails e CEF/WebView hanno [profili degli adattatori desktop](../web-desktop-adapter-matrix.md) propri; la qualificazione eseguita va nel [registro](../web-analysis-implementation.md) e l’accettazione dell’intero ticket nell’[audit di accettazione](../web-epic-acceptance.md).

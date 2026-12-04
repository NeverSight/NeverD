**Lingue**: [English](../web-html-profile.md) | [简体中文](../zh-CN/web-html-profile.md) | [繁體中文](../zh-TW/web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](../ko/web-html-profile.md) | [Français](../fr/web-html-profile.md) | [Deutsch](../de/web-html-profile.md) | [Español](../es/web-html-profile.md) | [Italiano](web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← Indice della documentazione](README.md)

# Candidati di script nell’HTML acquisito

> Questa pagina riassume la [guida in inglese](../web-html-profile.md); la tabella completa dei budget e l’inventario dei test restano lì.

`html-utf8-script-candidates-v1` è uno scanner di sorgenti C++ limitato per HTML acquisito scelto esplicitamente. Inventaria le dichiarazioni di script e di base, confronta i riferimenti locali con le occorrenze acquisite e fornisce porzioni di byte inline idonee alle API di sorgente JavaScript esistenti. Non costruisce mai un DOM, non recupera alcun URL, non avvia browser o strumenti e non esegue codice del bersaglio; i riepiloghi di inventario e di collegamento riusciti restano `partial`.

## Contratto di sorgente e contesto

Il chiamante sceglie un profilo UTF-8, perché byte validi da soli non stabiliscono la scelta di codifica di un browser. NUL, UTF-8 non valido, dichiarazioni charset in conflitto e dichiarazioni legacy con `http-equiv=content-type` fanno rifiutare il documento, e non si dichiara alcun rilevamento della codifica, transcodifica o pre-elaborazione dell’input. I corpi inline sono i byte originali esatti, con CRLF e grafie delle entità, e gli attributi duplicati mantengono il primo valore e impostano un flag. Il decodificatore degli attributi usa tutti i 2231 riferimenti con nome WHATWG fissati; le [fixture e il recorder](../../unittests/web/fixtures/html/README.md) documentano l’hash dello snapshot e la [licenza](../../LICENSES/whatwg/LICENSE).

La scansione degli script distingue gli stati dati, escape e doppio escape, e un tag di chiusura script HTML termina il corpo a prescindere da come JavaScript usi le virgolette. Commenti, contenitori raw-text e RCDATA, `noscript` sotto l’ipotesi candidata di script abilitati e `plaintext` non inventano script annidati. I record di template e di contenuto estraneo non sono idonei al recupero del sorgente inline né al collegamento degli ingressi, e le strutture di token non supportate svuotano l’inventario. Tipi MIME classici, moduli, mappe di import, regole di speculazione e blocchi di dati sono distinti: i parametri MIME non corrispondono mai a un’essenza MIME JavaScript, gli spazi vengono rimossi solo per il controllo MIME classico (`type=" module "` è un blocco di dati) e `type` ha la precedenza su `language`.

## Candidati di riferimenti locali acquisiti

Ogni script conserva il primo `base href` idoneo che lo precede nella scansione del sorgente, risolto rispetto alla posizione del documento acquisito. È un candidato nell’ordine del sorgente, non la base congelata finale del browser né il suo ordine di preparazione: modifiche del DOM, CSP, verifica di integrità e momento di esecuzione non vengono valutati.

Il sottoinsieme di URL locali supporta componenti relativi, segmenti punto, decodifica percentuale UTF-8 e basi di directory, e i valori di query e frammento restano privati. Separatori codificati, codifica non valida, URL assoluti, di dispositivo o di rete, backslash, nomi non sicuri, caratteri di controllo, componenti di percorso vuoti e risalite oltre la radice di acquisizione vengono rifiutati, e una base non supportata non ripiega mai su una directory locale. Solo membri esatti e disponibili nello stesso spazio dei nomi possono fornire una destinazione; i membri ASAR usano il loro spazio dei nomi di estrazione, inclusi i file non impacchettati associati esplicitamente, e byte uguali non sostituiscono mai un’occorrenza ASAR. Non avviene alcuna ricerca per host, estensione, indice, pacchetto o nome base. Un file HTML autonomo o una risorsa Bun non ha una base di directory acquisita, ma i suoi byte inline idonei restano utilizzabili.

Le identità inline legano occorrenza del documento e profilo, posizione del tag, hash del corpo e tipo di sorgente, e le ancore di sorgente sommano l’offset del corpo all’offset di archiviazione. Gli ID inline non autorizzano né il passaggio al nativo né l’ispezione HTML ricorsiva.

## Candidati di file di moduli inline

`html-inline-module-file-candidates-v2` riusa le regole di URL locale e di membro esatto. Gli import statici letterali, i re-export e gli import dinamici di un sorgente inline idoneo usano la posizione del suo documento e la base precedente, e il sorgente deve essere stato analizzato con il tipo dichiarato dal record dello script. Senza una mappa di import idonea, nomi semplici, URL assoluti, import non letterali e URL locali non supportati non ottengono alcuna destinazione, e basi assenti o remote non possono ripiegare sulla radice di acquisizione.

Il contesto lega documento HTML, occorrenza dello script, sorgente e spazio dei nomi, quindi byte inline uguali sotto documenti o basi diversi mantengono ID diversi e possono selezionare file diversi. Selezionare uno script esterno tramite HTML non associa un contesto di documento all’analisi del modulo di quel file, che mantiene `admitted-relative-file-v1`. Sono confronti di file, con `link_status: partial` e `runtime_base_verified: false`. Senza mappe di import `module_url_identity` resta `not_modeled`, e due grafie di URL dello stesso file non dimostrano la stessa identità di modulo a runtime: il [resolver di moduli HTML](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier) usa una base di script e lo stato della mappa di import, che questo profilo non ricostruisce.

## Candidati di mappe di import acquisite

`import-map-url-evidence-v1` analizza JSON acquisito in C++ e normalizza gli URL con il [sorgente Ada 4.0.0](../../LICENSES/ada/README.md) incorporato e fissato per hash. Non viene eseguito alcun generatore a monte, CLI, browser o runtime JavaScript, e il parser è indipendente dal backend di sintassi JS.

Il proprietario convalida le forme degli oggetti di primo livello `imports`, `scopes` e `integrity`. Le definizioni esatte precedono i prefissi corrispondenti, e l’ambito più specifico precede quelli meno specifici e gli import di primo livello. Gli indirizzi non validi diventano voci bloccanti, e una corrispondenza bloccante o il backtracking sul prefisso termina la risoluzione senza ripiego. Le dichiarazioni di integrità vengono inventariate senza verificare un recupero o un digest, e chiavi JSON decodificate duplicate, surrogati isolati e chiavi che collidono dopo la normalizzazione dell’URL fanno rifiutare la mappa invece di indovinare un ordine perduto.

Per l’HTML, ogni mappa del contesto ordinario deve precedere ogni script classico o modulo ordinario, e le mappe si compongono nell’ordine del sorgente con la prima definizione che prevale. Una dichiarazione successiva o intercalata produce `html_import_map_timing_unverified`, e una mappa non valida, esterna o non chiusa non può sparire in silenzio. È solo un candidato nell’ordine del sorgente: costruzione del DOM, CSP, modulepreload, gestori di eventi e inserimento dinamico non vengono ricostruiti.

Chiavi e indirizzi della mappa usano la base che precede la dichiarazione della mappa, mentre una richiesta usa quella del proprio script. Una chiave o un ambito assoluti, di rete o relativi alla radice potrebbero oscurare una richiesta relativa sotto l’origine reale sconosciuta, quindi l’associazione viene rifiutata con `html_import_map_origin_unverified`, e tali indirizzi mappati non diventano mai file acquisiti. Solo un URL che supera separatamente la proiezione portabile su un file acquisito riceve un `module_url_candidate_id`, assegnato a ogni URL privato distinto nell’ordine delle richieste e legato al suo contesto di sorgente, e tali contesti riportano `module_url_identity: capture_context_url_candidate`. Questi ID non sono identità di modulo del browser e non viene pubblicata alcuna stringa. I contesti di documento per sorgenti esterne, la cronologia di unione del browser e la chiusura completa degli import restano lavoro futuro.

## Interfacce

`neverd_web_html_analyze_json(session, revision, artifact_id)` e `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)` usano la ABI C esistente con lunghezza e le convenzioni delle stringhe possedute. I tipi di record sono `scripts`, `bases` e `import_maps`. Le pagine contengono identità, intervalli, categorie fisse, flag di presenza e ID di artefatti candidati; attributi grezzi, percorsi, URL, testo del corpo, chiavi, ambiti, indirizzi e valori di integrità non compaiono mai sotto `metadata-only-v1`.

Le operazioni del worker sono `web_html_analyze` e `web_html_records`, e i campi sconosciuti vengono rifiutati. L’inventario funziona senza il parser JS, mentre l’analisi di un ID inline restituisce allora `capability_unavailable`. Una volta analizzato un ID inline, `source_modules_analyze` e `source_module_records` selezionano automaticamente il profilo HTML, e il loro `link_context` porta solo ID e stati fissi, mai percorsi o testo della mappa di import.

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

Gli indici sono indicativi: scegliere l’ordinale dell’artefatto o del membro acquisito e poi un ordinale di record di script che parte da zero. Le forme `-source` analizzano nella stessa sessione un candidato inline idoneo o esterno esatto, `-` lascia non associate le risorse non impacchettate, e le forme `-modules` emettono anche il riepilogo dei moduli e le pagine di richieste, import, export e attributi. I confronti parziali completati restituiscono lo stato di uscita 0, e le analisi non disponibili o esaurite restituiscono 1.

## Budget e qualificazione

I limiti principali sono 4 MiB di HTML, 4 documenti in cache per revisione, 10000 record combinati di script e base, 1 MiB per corpo inline e pagine di record da 1 a 512. Gli errori di scansione scartano tutte le dichiarazioni, un errore del budget di collegamento scarta tutti i collegamenti ma conserva l’inventario dei sorgenti, limitato separatamente, e il collegamento dei moduli inline, i confronti tra moduli e la normalizzazione delle mappe di import hanno budget contabilizzati propri. Un inventario non disponibile o un errore precoce di budget non afferma mai che le mappe di import siano assenti. Sono limiti logici cooperativi, non garanzie di CPU o RSS per l’intero processo, e la sostituzione dell’import revoca i record HTML e gli ID inline derivati.

I test C++ verificano la tabella completa dei riferimenti con nome rispetto al JSON fissato, gli stati del tokenizer, gli input malformati, l’esaurimento reale dei budget, gli URL locali, la selezione della base e la risoluzione delle mappe di import; i casi SDK, CLI e worker coprono l’acquisizione immutabile, i valori canary dell’output privato, gli offset ASAR impacchettati e non impacchettati, l’isolamento delle occorrenze e gli errori di cache. I risultati per profilo di build compaiono nel [registro di implementazione](../web-analysis-implementation.md).

Ciò non stabilisce la chiusura completa di ingressi e import Electron, l’equivalenza con il DOM, la raggiungibilità a runtime né il completamento di #716.

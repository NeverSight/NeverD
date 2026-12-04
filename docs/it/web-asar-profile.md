**Lingue**: [English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← Indice della documentazione](README.md)

# Profilo di estrazione ASAR

> Questa pagina riassume la [guida in inglese](../web-asar-profile.md); la politica esatta dei percorsi resta lì.

`asar-pickle-json-v1` è un lettore C++ offline e in-process che legge solo artefatti originali scelti esplicitamente. Il suo riferimento di formato è [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8). La compatibilità con questo layout non stabilisce la versione del produttore, l’identità di Electron né l’autenticità dell’editore.

## Ammissione e integrità

Il lettore convalida i due header Pickle, i limiti, l’allineamento, il riempimento con zeri e l’estensione JSON prima dell’analisi. Gli offset dei file impacchettati sono decimali senza segno canonici relativi a `8 + headerSize`, gli intervalli di file sono controllati senza overflow, gli intervalli impacchettati non vuoti non possono sovrapporsi, e i metadati strutturali sconosciuti e le chiavi JSON duplicate vengono rifiutati. Tutto viene convalidato prima di leggere il payload di un qualsiasi membro, e un errore non pubblica alcuna estrazione.

Directory, file e link hanno record distinti. Le destinazioni dei link restano private e non vengono mai seguite; i permessi di input sono solo metadati. I percorsi dei membri usano `icu-77.1-nfc-casefold-portable-v1` (UTF-8 rigoroso, componenti portabili, chiavi di confronto NFC/case folding completo/NFC, regole dei nomi di dispositivo di Windows); le chiavi di confronto non rinominano mai le evidenze, e i nomi originali restano dati del manifest che non diventano mai percorsi di output.

Le dichiarazioni di integrità SHA-256 sono facoltative. Per l’algoritmo supportato, il digest dell’intero file e ogni blocco dichiarato devono corrispondere, e le dichiarazioni malformate fanno rifiutare l’estrazione. `verified_bytes` significa uguaglianza con un’affermazione dell’archivio, non autenticazione.

| Condizione del membro | Disponibilità | Stato di integrità |
|---|---|---|
| Byte leggibili, nessuna dichiarazione | `available` | `missing` |
| Dichiarazione supportata corrispondente | `available` | `verified_bytes` |
| Dichiarazione supportata discordante | `integrity_mismatch` | `mismatch` |
| Algoritmo sconosciuto presente e byte altrimenti disponibili | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| Nessuna radice estratta selezionata | `unpacked_not_selected` | La dichiarazione resta non verificata |
| Assente/tipo errato/dimensione errata | `missing_member` / `member_type_mismatch` / `size_mismatch` | La dichiarazione resta non verificata |
| Link logico | `link_not_followed` | Nessun payload utilizzabile |
| Directory | `metadata_only` | Nessun payload utilizzabile |

I membri non disponibili non forniscono byte alle operazioni di sorgente, di mappa o native. Un risultato di metadati riuscito mostra le loro limitazioni con `extraction_status:partial`; `complete` copre solo i membri dichiarati e può includere file senza dichiarazione di integrità.

## Associazione del non impacchettato e utilizzatori

L’archivio e l’eventuale directory non impacchettata sono ID di occorrenza opachi in un unico snapshot immutabile. Il backend non cerca mai `app.asar.unpacked` e non riapre alcun percorso dell’host: i nomi relativi esatti selezionano le voci acquisite, e un’altra selezione di directory produce un’altra identità di estrazione.

I membri impacchettati sono porzioni immutabili del buffer di acquisizione originale e quelli non impacchettati fanno riferimento al file acquisito selezionato; nessuno dei due viene scritto come eseguibile. Le chiamate di sorgente, di mappa e native accettano valori `member_id` disponibili, e le ancore del sorgente riportano gli intervalli di byte dell’archivio per i membri impacchettati e quelli del file acquisito per i non impacchettati. I membri di mappa ASAR grezzi restano `unbound` finché non vengono associati esplicitamente. Non viene eseguito alcun campione né addon nativo.

## Interfacce e limiti

L’ABI C aggiunge `neverd_web_asar_extract_json` e `neverd_web_asar_records_json`; le operazioni del worker sono `web_asar_extract` e `web_asar_records`. L’output ordinario omette i nomi dei membri, le destinazioni dei link e il testo sorgente.

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

Gli indici di questi esempi sono illustrativi: usare le posizioni da zero delle pagine `inspect` e il `member_index` delle pagine ASAR; `-` significa nessuna associazione non impacchettata. Gli input devono restare invariati tra esecuzioni indipendenti della CLI, e `asar-native-analyze` richiede inoltre la pipeline nativa statica esistente.

| Risorsa | Limite |
|---|---:|
| Header / profondità JSON / nodi JSON / una stringa | 8 MiB / 64 / 200000 / 4 KiB |
| Membri dichiarati / annidamento delle directory | 10000 / 24 |
| Un percorso / percorsi privati cumulativi (dichiarazioni più indice non impacchettato selezionato) | 4 KiB / 8 MiB |
| Un file / byte di file dichiarati cumulativi | 256 MiB / 512 MiB |
| Dimensione del blocco di integrità / numero di blocchi per file | 8 MiB / 10000 |
| Estrazioni in cache / voci per pagina di record | 4 / 512 |

Questi limiti si sommano ai budget di acquisizione, sorgente, mappa e nativi e non li aumentano mai.

`NEVERD_ENABLE_WEB_ASAR=ON` richiede ICU4C 77.1 nativo (`ICU_ROOT` può indicare un’installazione preparata) e Unicode 16.0 a runtime; senza di essi ASAR viene segnalato come non disponibile, senza ripiego su un programma ausiliario. Il [prodotto Windows](../web-windows-product.md) include il proprio runtime ICU qualificato e le note di licenza.

La qualificazione e i confini di host e di rilascio sono tracciati nella [matrice di supporto](../web-support-matrix.md); la [matrice degli adattatori desktop](../web-desktop-adapter-matrix.md) rimanda agli utilizzatori Electron, NW.js/VSIX, Tauri/Wails e CEF/WebView. L’estrazione ASAR fornisce membri immutabili per l’ispezione e l’analisi a valle; non esporta mai un intero albero applicativo su disco.

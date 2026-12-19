**Lingue**: [English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← Indice della documentazione](README.md)

# Plugin di processo GUI

> Questa pagina riassume la [guida in inglese](../gui-plugins.md). Conserva il gestore dei plugin, il manifest, il protocollo di processo, il ciclo di vita delle attività, le viste dei risultati e i limiti; i moduli GUI nativi, le impostazioni dei menu contestuali, l’importazione del codice generato e la guida all’esempio restano nella guida in inglese.

I plugin di processo GUI aggiungono comandi esterni all’ambiente di lavoro senza collegare il loro codice a NeverD. Un provider può essere scritto in qualsiasi linguaggio che implementi il protocollo descritto sotto. L’ambiente di lavoro esegue i provider tramite [NPH](plugin-host.md), l’host usato anche dalla CLI `neverd-plugin-host`, e nessun oggetto C++ del motore né widget Qt attraversa il confine del provider. Questo è distinto dai [plugin nativi e Python del motore](plugins.md).

## Gestore dei plugin e attività

Scegliere **Plugin → Gestore plugin…**, poi **Importa plugin…** e selezionare il manifest. Il gestore elenca i plugin installati con versione, impostazione di abilitazione salvata e stato di attivazione; selezionando una riga si vedono l’ID stabile, il percorso del manifest e le diagnostiche. **Disattiva** annulla il lavoro attivo e in coda e mantiene l’installazione, **Attiva** collega una nuova generazione del componente, **Riprova attivazione** rilegge un manifest riparato e **Disinstalla** dimentica l’installazione. La lettura dell’elenco non avvia mai un processo provider. Le registrazioni vengono ricordate tra un avvio e l’altro, e `--process-plugin` (o `--plugin`) carica un manifest all’avvio.

**Attività e risultati dei plugin** riapre il riquadro delle attività. Parte nascosto e si apre quando viene eseguito un comando di un plugin. La cronologia delle attività è raggruppata per nome del plugin e ID stabile del plugin, e **Mostra registro** rivela il registro conservato dell’attività selezionata.

Un plugin GUI nativo può invece montare propri Qt Widgets nell’ambiente di lavoro: importare il suo `plugin.json`, selezionarlo e scegliere **Attiva**. L’attivazione carica il modulo, quindi attivare solo moduli affidabili. L’[header dell’SDK GUI](../../pluginsdk/gui/GuiPluginUi.h) dichiara il contratto `neverd.gui-ui.v1`; compilare il modulo con la stessa versione di Qt, la stessa toolchain C++, la stessa architettura e la stessa configurazione di build dell’ambiente di lavoro.

## Manifest v1

Lo schema radice è `neverd.gui-plugin.v1`:

| Campo | Contratto |
| --- | --- |
| `id`, `name`, `version` | ID univoco in minuscolo, nome visualizzato, stringa di versione del provider |
| `program` | Eseguibile con percorso assoluto, file relativo al manifest o nome di eseguibile risolto tramite PATH durante l’importazione |
| `arguments` | Array di stringhe esplicito, mai un comando di shell; la directory di lavoro è la directory del manifest |
| `queries` | Sottoinsieme dichiarato di `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` |
| `icon` | Icona facoltativa del gruppo di plugin: `builtin:extensions` o un file locale relativo al manifest |
| `actions` | Da 1 a 32 voci con `id,title,context` e, facoltativamente, `context_menu,icon,parameters,timeout_ms` |

Il `context` di un’azione è `none`, `project`, `address` o `function`. Le azioni compaiono nel menu Plugin e nella palette dei comandi, e `context_menu:true` le aggiunge ai menu contestuali del disassemblaggio e del codice. Gli ID delle azioni diventano `plugin.<plugin-id>:<action-id>`. I campi dei parametri hanno `id,title,type,default`; i tipi sono `string` (fino a 4096 caratteri), `boolean`, un `integer` limitato e `choice` (fino a 32 stringhe distinte).

Limiti: manifest da 64 KiB, 16 plugin installati, 32 argomenti o definizioni di azione, 16 campi di parametro, 8 job non terminati e 64 righe di cronologia in memoria.

## Contesto acquisito e query

`start.context` porta l’identità del progetto e, quando disponibili, l’indirizzo corrente, la funzione e il testo selezionato. Un provider invia query di sola lettura dichiarate con un ID di richiesta univoco, e l’host le instrada al worker con la revisione esatta acquisita ([protocollo del worker](../../tools/neverd-worker/PROTOCOL.md)). Le operazioni non dichiarate falliscono, non esistono comandi di annotazione, ridenominazione, patch o apertura, e al massimo 16 query possono essere in sospeso. Un cambio di sessione o di progetto rende obsoleti i job non terminati e ferma il loro provider.

## Protocollo di processo v1

I messaggi usano una lunghezza senza segno di quattro byte in big-endian seguita da JSON UTF-8, al massimo 1 MiB per frame. L’output standard porta solo messaggi del protocollo; usare `log` o stderr per la diagnostica. Ogni messaggio include `protocol:1`.

1. Il provider invia `{type:"hello",protocol:1}` entro cinque secondi e non avvia alcun lavoro prima di ricevere `start`.
2. L’host invia `start` con `task_id,action,context,parameters,output_dir`.
3. Il provider può inviare `progress`, `log` o `query`; ciascuno porta `task_id`.
4. Il provider invia esattamente un `result` o un `error` e poi termina. Un risultato viene pubblicato solo dopo un’uscita riuscita, un framing completo, la titolarità della sessione corrente e i controlli sugli artefatti.

| Messaggio | Campi oltre a `protocol,type,task_id` |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`; i contatori sono interi non negativi e `done≤total`; il totale può essere omesso quando è sconosciuto |
| `log` | `text`, fino a 8192 caratteri |
| `query` | `id,operation,payload` |
| `query_reply` dell’host | `id,reply`, dove reply è la busta di risposta del worker |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

Un job può portare al massimo 10000 messaggi, 16 MiB di output del protocollo e 64 KiB di log e stderr combinati. Il timeout predefinito di un’azione è 60000 ms, e un manifest può sceglierne uno tra 100 e 3600000 ms.

## Attività e risultati

I job vengono eseguiti in serie: `queued → starting → running → succeeded/failed`, con gli ulteriori stati terminali `cancelled`, `timed_out` e `stale`. L’annullamento della versione 1 termina il provider, tramite un oggetto Job su Windows e un gruppo di processi separato su Unix; non esiste un messaggio di annullamento cooperativo. Chiudere un dock dei risultati non annulla il lavoro.

Un risultato contiene al massimo 16 viste: `text` (testo semplice fino a 262144 caratteri), `table` (fino a 16 colonne e 512 righe; Invio o doppio clic seguono l’indirizzo facoltativo) e `graph` (fino a 128 nodi e 512 archi). Fino a 16 `artifacts` sono record `{title,path,sha256}` con percorsi relativi alla directory del job. I file pesano al massimo 64 MiB, i loro byte vengono controllati prima della pubblicazione e dell’esportazione, e un’esportazione copia in un nuovo file e ne verifica il digest. Un provider può offrire un `image_addition`, che l’utente importa con **Importa codice nell’immagine**; viene applicato tramite l’[API delle sezioni di analisi](analysis-sections.md).

## Sviluppo e verifica

Helper del provider e sorgente eseguibile: [SDK GUI](../../pluginsdk/gui/README.md) e [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md).

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

I test offscreen non stabiliscono il comportamento reale di tastiera, screen reader e packaging di piattaforma su un desktop vero; per questi serve una qualificazione a parte.

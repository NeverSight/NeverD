**Lingue**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← Indice della documentazione](README.md)

# Host NPH per plugin di processo

> Questa pagina riassume la [guida in inglese](../plugin-host.md). Conserva i confini, i comandi di build e di test, l’estensione delle capacità di processo, la riga di comando e i limiti attuali; le regole di proprietari e lease, la semantica completa di servizi ed eventi e l’inventario dei test interni restano nella guida in inglese.

NPH è il runtime di proprietari e attività, indipendente da Qt, per i plugin di processo esterni. Le interfacce C++ in `include/neverd/plugin` sono interfacce interne dell’host, non un’ABI binaria stabile per i plugin, e i plugin nativi e i plugin Python incorporati del motore mantengono i loro loader attuali.

## Confini

| Target | Responsabilità | Dipendenze |
| --- | --- | --- |
| `neverd_plugin_host` | Albero dei proprietari, attivazione a fasi, identità di registrazione esatte, lease di invocazione, attività, pipe di processo e chiusura dei processi figli | C++20, Threads e API di processo del sistema operativo |
| `neverd_plugin_protocol` | Validazione di manifest e parametri, smistamento delle azioni, framing, artefatti e ricevute | NPH, nlohmann JSON, crittografia del sistema operativo (OpenSSL Crypto su Linux) |

Nessuna delle due librerie carica il motore di analisi, Qt o LLVM. La semantica binaria e le modifiche al progetto restano di competenza dell’SDK e del worker. La validazione del protocollo accetta viste di testo, tabella e grafo, oltre ad artefatti e candidati di sezioni di analisi; non installa alcun candidato nell’immagine di input.

Le attività acquisiscono al momento dell’ammissione il contesto del progetto, i parametri e la configurazione. Il resolver condiviso applica, in quest’ordine, i valori predefiniti del plugin, le preferenze dell’utente, il profilo del progetto e gli override espliciti dell’invocazione, poi valida l’intera configurazione effettiva. Un provider di processo scambia frame JSON UTF-8 limitati e prefissati dalla lunghezza, e i descrittori degli artefatti vincolano percorsi relativi e digest SHA-256 alla directory di output dell’attività.

## Build e verifica

Una piccola build autonoma verifica proprietari e attività senza caricare il motore:

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

La build autonoma della CLI non cerca Qt e non compila il motore di analisi:

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## Servizi ed eventi

`Services` ed `Events` sono registri dell’host indipendenti da Qt, e `HostServices` adatta il contesto del progetto e le operazioni di query esistenti per i chiamanti di GUI, CLI e Tools. Un servizio ha un ID stabile, una versione maggiore esatta intera e positiva e una politica di coerenza: `none`, `project` o `revision`. Le versioni coesistono e la risoluzione non ripiega mai su un’altra versione maggiore. La mappatura delle query integrata è `analysis.<query-name>@1`, per esempio `analysis.functions` e `analysis.disasm`, e `project.context@1` è una lettura esplicita dello stato corrente che funziona anche senza un input caricato.

Gli eventi hanno un ID e una versione maggiore esatta. Le sorgenti integrate, tutte alla versione 1, sono `project.context_changed`, `project.revision_changed`, `selection.changed`, `task.changed` e `plugin.installation_changed`. Le notifiche non offrono alcun contratto di persistenza, riproduzione o conferma di consegna.

### Estensione delle capacità di processo

Il manifest v1 esistente accetta dichiarazioni facoltative `services` ed `events`:

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

Estendono un manifest completo, e ogni voce richiede esattamente `id` e `version`. Le dichiarazioni consentono chiamate e sottoscrizioni, non permessi di sandbox del sistema operativo. I provider inviano frame `type:host` con l’ID dell’attività o della richiesta, un’operazione e un payload oggetto, e le risposte usano `type:host_reply`. Ogni attività può mantenere al massimo 32 sottoscrizioni di eventi attive.

| Operazione | Payload | Payload della risposta in caso di successo |
| --- | --- | --- |
| `services.list` | `{}` | Descrittori `services` e versioni dichiarate in `missing` |
| `services.call` | Stringa `registration`, valore `payload` | Payload del risultato del servizio |
| `events.list` | `{}` | Descrittori `events` e versioni dichiarate in `missing` |
| `events.subscribe` | Stringa `registration` | Stringa `subscription` |
| `events.unsubscribe` | Stringa `subscription` | ID di sottoscrizione e `active:false`; idempotente |

Il `Task` di Python espone `services()`, `service(id, version=1, **payload)`, `events()`, `subscribe(id, version=1)`, `next_event()` e `unsubscribe(id)`. L’[esempio Host Observer](../../pluginsdk/common/examples/host-observer/README.md) autonomo mostra la scoperta, la lettura del contesto, la consegna degli eventi e un rapporto esportato.

## Riga di comando

Preparare l’esempio Workbench Explorer, poi elencare ed eseguire le sue azioni:

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

L’output standard contiene un record JSON; avanzamento, diagnostica e percorso della ricevuta vanno su stderr. I codici di uscita sono 0 per il successo, 1 per un’attività del provider fallita o scaduta, 2 per errori di configurazione o di avvio e 130 per l’annullamento. `--output` deve essere una directory nuova; senza di esso la CLI ne crea una sotto `neverd-plugin-results`. Senza worker e input possono essere eseguite solo le azioni il cui contesto richiesto è `none`. Lo stesso manifest funziona anche nella GUI, con schema dei comandi, parametri e regole di completamento identici.

Il catalogo di installazione si gestisce senza interfaccia:

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

La lettura del catalogo non avvia alcun provider, un’abilitazione fallita salva l’intento richiesto insieme alla diagnostica, e la rimozione conserva i file del provider. `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` accetta operazioni resolve, call, inspect, cancel e release in JSON Lines (vedere [Tools](tools-layer.md)); le scritture nel progetto richiedono `--allow-project-writes` e comandi dichiarati.

## Limiti attuali

Questa serie realizza l’hosting di plugin di processo esterni e la libreria Tools indipendente dai modelli. La negoziazione dei pacchetti nativi, la registrazione dei passaggi LowIR, MedIR e HighIR e i provider di progetto persistenti restano lavoro separato. Il workbench gestisce i manifest di processo ([plugin di processo GUI](gui-plugins.md)) e non scopre ancora i cataloghi Tools.

NeverD Harness e `neverd-harness gateway --stdio` usano la stessa libreria Tools. Nel [Centro strumenti](harness-tools.md) di `neverd-harness-gui`, aggiungi un plugin di processo o un server MCP su stdio e concedi l’accesso separatamente a Harness e ai client esterni. Nessuno dei due consumatori esamina automaticamente i progetti o importa plugin dal pannello delle attività del workbench.

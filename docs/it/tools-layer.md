**Lingue**: [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← Indice della documentazione](README.md)

# Livello Tools: chiamate ai plugin indipendenti dai modelli

> Questa pagina riassume la [guida in inglese](../tools-layer.md). Conserva l’architettura, le regole di registrazione e di chiamata, il registro delle operazioni, il protocollo senza interfaccia e i comandi di verifica; la semantica dettagliata di continuazioni, annullamento e arresto resta nella guida in inglese.

`neverd_tools` è una libreria C++20 posta sopra NPH. Individua gli strumenti, congela un passo del consumatore, invoca registrazioni di azioni esatte, conserva i registri delle operazioni e instrada le chiamate successive esplicite. Non dipende da Qt, da Harness, da un client di modelli né dal motore di analisi, e i comandi `neverd-plugin-host tools` e `neverd-harness` usano il registro.

[Centro strumenti e gateway MCP di Harness](harness-tools.md) — Catalogo comune per server MCP locali e plugin di processo, con autorizzazioni separate per Harness e i client esterni

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## Funzioni implementate

| Funzione | Implementazione attuale |
| --- | --- |
| Registrazione degli strumenti | Risorsa proprietaria di NPH e token di azione esatto; l’attivazione pubblica insieme tutte le registrazioni |
| Individuazione | Schemi, valori predefiniti risolti, servizi richiesti, effetto, idoneità senza interfaccia e motivo di indisponibilità |
| Esecuzione | Azione sincrona o asincrona, avanzamento, ispezione, annullamento cooperativo, dati validati e artefatti |
| Passi congelati del consumatore | Generazioni esatte di strumento e azione, valori predefiniti, configurazione e contesto del progetto |
| Continuazioni | Azione precedente esplicita più un’operazione padre riuscita e conservata |
| Deduplicazione | Una sola operazione attiva per sessione del consumatore, passo e ID di chiamata |
| Provider esterno | Catalogo `tools.json` facoltativo che fa riferimento ad azioni di manifest ordinarie |
| Adattatore di progetto | La CLI legge tramite il worker; i comandi di ridenominazione abilitati esplicitamente usano il journal delle revisioni |

Il pannello delle attività della GUI non individua ancora i cataloghi Tools, e le intestazioni C++ sono interfacce della libreria dell’host, non un’ABI nativa dei plugin congelata.

## Registrazione ed esecuzione

[plugin/Actions.h](../../include/neverd/plugin/Actions.h), [plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h), [tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) e [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) contengono le dichiarazioni delle azioni, l’adattatore dei provider, il registro degli strumenti e l’installazione atomica del catalogo.

Registrare i gestori con `Actions::add(owner, definition, handler, error)` e gli strumenti con `ToolRegistry::add({toolId, actionToken, continuationOf}, error)`. I consumatori non possono individuare né invocare una definizione finché il suo componente non è attivo, e `failActivation` ritira solo le registrazioni di quel componente.

`resolve(session, step, user, profile, error)` acquisisce un insieme di strumenti immutabile. Il resolver di NPH applica valori predefiniti → preferenze dell’utente → parametri del progetto → parametri espliciti della chiamata e controlla ogni livello. Gli input di processo sono i campi v1 esistenti (booleano, intero, stringa e scelta), e le parole chiave non supportate dello schema di output fanno fallire la registrazione.

`call(set, exactToolToken, callId, parameters, parentOperation, error)` controlla la policy corrente, i servizi richiesti, il proprietario e il contesto acquisito prima dell’invocazione di NPH. La policy è una funzione del consumatore, controllata alla risoluzione e di nuovo all’ammissione; l’host non deduce mai l’approvazione di un modello dal testo di un plugin. I token includono l’identità dell’host, quindi una sostituzione con lo stesso nome non può reindirizzare un vecchio insieme. Tutte le modifiche e le callback vengono eseguite sulla sequenza di controllo di NPH, e gli altri thread pubblicano i completamenti tramite il suo dispatcher.

## Operazioni e annullamento

- La chiave `(consumer session, step ID, call ID)` viene registrata prima che giri il codice del provider. Ripeterla con dati identici restituisce l’operazione esistente, dati diversi restituiscono `call_conflict` e una chiave nuova avvia una nuova operazione.
- Gli ID di operazione portano un’identità di runtime nuova che ogni richiesta senza interfaccia deve ripetere, e un record mancante restituisce `outcome_unknown`. Nessuna scrittura incerta viene ritentata automaticamente.
- Una continuazione richiede un’operazione padre riuscita della stessa sessione del consumatore, e il contesto originale deve ancora corrispondere; per questo un rapporto a r0 resta obsoleto dopo una modifica a r1.
- L’annullamento è una richiesta: `cancelling` resta non terminale finché il provider non termina e non arrivano le risposte dei comandi accettati. Un processo annullato può comunque avere una ricevuta di ridenominazione riuscita, e non viene eseguito alcun rollback.
- Ogni job di processo ha un proprio cursore dei comandi, e il worker resta l’autorità per i conflitti di revisione e i commit durevoli.
- `ProcessActions::shutdown(done)` è asincrono: tenere attivi l’host NPH, il dispatcher e l’adattatore dei servizi fino al suo completamento.

## Plugin esterno ed esempio senza interfaccia

Il pacchetto indipendente [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) ispeziona una finestra di istruzioni dell’entry, applica un nome rivisto tramite il comando di ridenominazione durevole del worker e verifica il nome persistito con un nuovo rapporto.

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

Il chiamante dell’esempio abilita le scritture nel progetto, quindi usare una copia usa e getta dell’input: i nomi e la cronologia del progetto cambiano, mentre i byte macchina originali restano invariati. Per incorporare un altro chiamante:

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

La prima riga dello standard output è `event:ready`, con `runtime` e `context`. Inviare righe JSON sullo standard input, ciascuna con `id`, quel `runtime` e `op`:

| `op` | Altri campi della richiesta | Risultato |
| --- | --- | --- |
| `resolve` | `session`, `step` e, facoltativamente, `user` e `profile` | `set`, `tools[]` e `context` |
| `plugins` | Nessuno | Dichiarazioni installate, stato desiderato e diagnostica |
| `call` | `set`, `registration`, `call_id` e, facoltativamente, `parameters` e `parent_operation` | Istantanea dell’operazione in `value` |
| `inspect` | `operation` | Istantanea conservata, o sconosciuta |
| `cancel` | `operation` | Annullamento richiesto |
| `release` | `set` | Insieme invalidato; operazioni conservate |

Le notifiche usano `event:operation` e `value`, e le risposte conservano l’`id` della richiesta. Ctrl+C o l’EOF dello standard input fermano i nuovi input e annullano i provider mentre i comandi accettati vengono smaltiti. Le directory di output devono essere nuove, e le directory delle operazioni contengono artefatti verificati e un `receipt.json` atomico. I provider usano ancora il protocollo v1 con frame; solo l’adattatore delle azioni di processo accetta il risultato `data` o i messaggi `command` dichiarati, e le risposte usano `command_reply`.

## Verifica

Usare il [profilo autonomo di NPH](plugin-host.md):

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` usa il motore reale, un plugin esterno copiato, vere ricevute di ridenominazione e la rilettura dopo la riapertura, e CTest lo registra quando è disponibile un worker reale. Windows è verificato; i percorsi Linux e macOS richiedono ancora una qualificazione di piattaforma.

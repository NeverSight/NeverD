**Lingue**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← Indice della documentazione](README.md)

# Centro strumenti e gateway MCP di Harness

> [Guida in inglese](../harness-tools.md)

Registra ogni programma una sola volta in Harness. A ogni CLI esterna basta una voce MCP per il gateway, senza copiare la configurazione di tutti i server. **Si condivide il catalogo, non i processi né gli ID delle richieste.** Non occorre tenere aperta la finestra Qt.

## Registrare una sorgente

In `neverd-harness-gui` apri **Impostazioni area di lavoro → Generali → Centro strumenti** oppure avvia il programma con `--show-tool-center`. Scegli un eseguibile locale e immetti un argomento per campo, senza virgolette della shell. Per un plugin di processo scegli il manifesto e il [catalogo degli strumenti](tools-layer.md). La registrazione non installa pacchetti né esamina il progetto.

La nuova sorgente è abilitata ma nessuno ha ancora accesso. Seleziona **NeverD Harness** (`agent`), **Client esterni** (`external`) o entrambi. Le modifiche vengono salvate subito. Sostituisci i percorsi nell’esempio: entrambi potranno usare il server di documentazione, ma solo Harness potrà chiamare il plugin di calcolo.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

Il file `tools.json` nella directory dei dati di Harness contiene sorgenti e autorizzazioni. Non è il catalogo del plugin. Per isolare una configurazione, indica la stessa directory tramite `--data-dir` nella finestra, nella CLI di gestione e nel gateway. Ogni autorizzazione vale per l’intera sorgente. I client esterni che usano la stessa directory condividono l’autorizzazione esterna.

## Collegare un client esterno

Apri **Collega client esterni** nel centro strumenti. Ogni riga mostra il percorso del file utente e lo stato della registrazione, senza verificare la connessione. Premi **Aggiorna** dopo modifiche esterne.

Fai clic su **Connetti** accanto al client desiderato e riavvia il client. Viene registrato solo `neverd` per il tuo account. L’operazione non installa la CLI, non avvia strumenti e non approva chiamate. Ad esempio, `codex exec` può ancora richiedere l’approvazione.

- Codex CLI: `~/.codex/config.toml` (o `$CODEX_HOME/config.toml`). Verifica con `codex mcp get neverd`.
- Claude Code: `~/.claude.json` (o `$CLAUDE_CONFIG_DIR/.claude.json`), senza modificare il file `.mcp.json` del progetto. Verifica con `claude mcp get neverd`.

Altri file utente predefiniti:

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

La connessione, il test e la disconnessione usano il percorso mostrato nella riga. Se cambia, aggiorna l’elenco e verificalo. Se per OpenCode esistono sia `opencode.json` sia `opencode.jsonc`, il centro strumenti non sceglie automaticamente. Indica il percorso assoluto del file desiderato in `OPENCODE_CONFIG`.

Usa le stesse variabili d’ambiente per Qt e il client. Il centro strumenti non modifica file non validi (compresi i JSON vuoti o con commenti), file o cartelle raggiunti tramite collegamenti simbolici o file con più collegamenti fisici. Ripetere la registrazione conserva gli strumenti disattivati e le regole di approvazione. Se `neverd` punta altrove, aggiungi manualmente il gateway con un altro nome.

**Disconnetti** appare solo per un gateway registrato dal centro strumenti e non modificato. Prima di rimuoverlo, Harness rilegge il file e verifica il contrassegno `NEVERD_HARNESS_REGISTRATION`, il comando e la directory dei dati. L’altro client, gli altri server e le autorizzazioni degli strumenti restano invariati. Riavvia il client interessato.

Le voci manuali o precedenti senza contrassegno non vengono gestite, anche se coincidono. Sono protette anche le voci personalizzate, disattivate o in conflitto. Usa `codex mcp remove neverd` o `claude mcp remove --scope user neverd` solo dopo aver verificato la voce che desideri rimuovere manualmente.

### Cronologia backup e anteprima

Prima di modificare il file con **Collega**, **Disconnetti** o **Ripristina**, Harness salva l’intero file o annota che non esisteva. Per impostazione predefinita conserva le ultime 10 versioni per registrazione in `client-backups` nella directory dei dati di Harness. Riconosce anche il vecchio backup singolo. Se il backup non riesce, il file resta invariato. Aggiornamento, anteprima, test e azioni senza modifiche non creano versioni.

Apri **Cronologia backup** accanto al client e scegli per data e azione, dalla più recente. Ogni versione mostra lo stato **prima** dell’azione. Controlla l’aggiunta (`+`) o la rimozione (`-`) di `neverd`, premi **Ripristina** e riavvia il client. L’anteprima esclude le altre impostazioni e le variabili di ambiente. I server aggiunti e le modifiche successive restano intatti. Per annullare un ripristino, scegli «Prima del ripristino».

Se il file cambia dopo l’anteprima, aggiorna e verifica di nuovo. Nessuna scrittura se lo stato coincide, la voce è protetta, il file è stato eliminato manualmente o il backup non è valido. Solo annullando l’ultima modifica senza altri interventi sul file si ripristinano i byte originali o si elimina il file creato dal Centro strumenti.

In **Cronologia backup**, imposta **Backup da conservare** su un valore da 1 a 50 e premi **Salva**. Se riducendo il limite si eliminano versioni precedenti, controlla il numero prima di confermare. **Elimina versione…** rimuove solo il backup scelto, anche se è l’ultimo. **Rimuovi vecchi backup…** conserva solo il più recente senza cambiare il limite. L’eliminazione è definitiva. Queste operazioni riguardano solo i backup della registrazione, non le impostazioni del client o gli altri client. Se l’elenco cambia, ricontrollalo.

**Mantieni privato il backup.** Il file può contenere credenziali. Base64 non è una forma di crittografia. Non caricare il backup online e non usarlo per sovrascrivere le impostazioni correnti.

### Panoramica backup

Apri **Collega client esterni → Panoramica backup**. Per ogni registrazione corrente trovi numero di backup, data e ora locale dell’ultimo, limite e spazio usato. Il totale comprende l’indice e gli archivi elencati, non i file estranei o le registrazioni non disponibili. Anche senza backup, i criteri possono occupare un po’ di spazio.

Scegli i client o **Seleziona tutto**. **Imposta limite…** permette di scegliere da 1 a 50 versioni anche prima del primo backup. **Rimuovi vecchi backup…** conserva solo il più recente per client senza cambiare i limiti. Verifica quanti backup verranno conservati ed eliminati e lo spazio che si prevede di liberare. Annullare non scrive nulla. **Applica modifiche** ricontrolla la selezione. Se la cronologia è cambiata, aggiorna l’anteprima. L’eliminazione è definitiva e non modifica le impostazioni dei client.

**Ripristinare più client.** Seleziona i client e scegli una versione per ciascuno (per impostazione predefinita, la più recente). **Anteprima ripristino…** mostra insieme le modifiche a `neverd`. I client senza backup sono esclusi. Usa **Annulla** per rivedere le scelte. **Ripristina** ricontrolla ciascun client e salta i conflitti, le voci già corrispondenti e i file o backup modificati dopo l’anteprima, senza bloccare gli altri client. Prima di ogni scrittura viene salvata una versione **Prima del ripristino**. Le modifiche successive alle altre impostazioni restano intatte. Controlla il risultato e riavvia solo i client ripristinati.

**Annullare un lotto.** Apri **Cronologia ripristini**, scegli un lotto per data e client e premi **Anteprima annullamento…**. Esamina insieme le modifiche inverse a `neverd`. **Annulla lotto** riguarda solo i ripristini riusciti e non ancora annullati. Conflitti, backup mancanti, operazioni successive sul gateway o file cambiati dopo l’anteprima fanno saltare solo il client interessato. Gli altri server e le preferenze modificate in seguito restano intatti. Risolto il conflitto, riapri l’anteprima del lotto per riprovare i client rimanenti. Riavvia solo i client modificati.

La cronologia mostra gli ultimi 50 lotti con modifiche, dal più recente. Registra gli esiti, non il contenuto delle configurazioni. Eliminare un backup può impedire l’annullamento. Per ripristini precedenti a questa cronologia usa **Cronologia backup** del singolo client.

**Annullamento selettivo e ripresa.** Prima dell’anteprima deseleziona i client da lasciare invariati. Puoi selezionare solo modifiche riuscite e non ancora annullate. Se un ripristino o un annullamento si interrompe, riavvia Harness e controlla la cronologia. Gli ultimi 50 gruppi possono includere tentativi interrotti. Harness confronta l’operazione in sospeso con il file e il backup senza riscrivere le impostazioni del client. Verifica i risultati non confermati. I passaggi non avviati vengono saltati.

**Cifra i backup…** è facoltativo. Conferma per cifrare i backup esistenti dei profili attuali e tutti i nuovi backup in questa cartella dati di Harness. Fino ad allora i vecchi backup sono leggibili senza conversione. Sono esclusi le impostazioni attive, la cronologia e i vecchi backup di altri profili. Conserva la credenziale di sistema e `client-backups/protection`: perderne uno può rendere illeggibili i backup. Se necessario sblocca l’archivio credenziali e aggiorna. Un’interruzione può lasciare file in chiaro. Completa la conversione con **Verifica cifratura…**. Senza chiave le modifiche sono bloccate, non si salva in chiaro.

Dopo aver attivato la cifratura, apri **Chiavi e trasferimento** nella panoramica dei backup.

- **Crea chiave di recupero**: finché hai accesso, salva un nuovo file `.ndkey` fuori dalla cartella dati di Harness. Tienilo al sicuro e separato dai backup. Chi possiede entrambi può leggerli. Se perdi la credenziale di sistema, scegli **Recupera accesso** con la chiave corrispondente e il file di protezione intatto. Dopo aver perso l’accesso non puoi creare una chiave per decifrare i dati. In Windows puoi digitare direttamente un percorso locale come `D:\Offline keys\recovery.ndkey`. Usa un nuovo nome di file ed evita `..`.
- **Ruota chiave di cifratura** cifra di nuovo le cronologie protette e crea un nuovo file di recupero. In caso di interruzione conserva il nuovo file e scegli **Riprendi rotazione**. Le esportazioni precedenti richiedono ancora la chiave originale.
- **Esporta backup cifrati** crea una nuova cartella `client-backups` per i profili attuali. Trasferisci separatamente l’intera cartella e la chiave. Attiva la cifratura sul nuovo dispositivo e controlla l’anteprima in **Importa da un altro dispositivo**. Le cronologie esistenti vengono ignorate. L’importazione cifra di nuovo le versioni con la chiave locale senza cambiare le impostazioni. Esamina e conferma il ripristino separatamente: viene aggiunta o rimossa solo la voce gestita `neverd` con i percorsi locali. I conflitti vengono ignorati.

**Cambio di sistema.** Harness usa il Portachiavi di macOS, DPAPI su Windows o Secret Service su Linux. Su macOS, quando cambi il percorso di un profilo client, non modificare la variabile `HOME` dell’account. Su Linux verifica che il servizio sia attivo e sbloccato nella sessione desktop corrente. Su Windows copiare la cartella `credentials` non concede l’accesso a un altro account. In entrambe le direzioni usa l’esportazione cifrata e il file `.ndkey` corrispondente, non la credenziale di sistema. Dopo l’importazione crea una chiave di recupero per la destinazione se non ne ha già una. Conserva l’originale fino alla verifica del ripristino.

**Verificare il ripristino nell’interfaccia.** Il file `.ndkey` di origine sblocca l’esportazione, non la cronologia locale di destinazione. Per provare la procedura senza modificare i tuoi profili, esegui `gh workflow run harness-native-backups.yml --ref dev`. Sui tre sistemi il test usa `neverd-harness-gui` con profili temporanei, crea copie di backup, ruota la chiave e recupera l’accesso dopo un riavvio senza la credenziale di sistema. Per tutte e sei le direzioni di trasferimento verifica che l’importazione lasci invariate le impostazioni, poi visualizza l’anteprima e conferma separatamente il ripristino.

**Finestre di selezione di sistema.** In «Chiavi e trasferimento» scegli dove salvare un nuovo file `.ndkey` o aprine uno esistente. Per esportare seleziona la cartella superiore, per importare seleziona la cartella `client-backups` stessa. Il test verifica i percorsi restituiti e controlla che riaprendo la finestra e annullando si conservi la scelta precedente. Richiede AppKit su macOS, la finestra di dialogo comune di Windows o GTK 3 su Linux. La finestra alternativa di Qt Quick non basta per superare il test.

**Se il sistema chiede di sostituire il file della chiave**, annulla per tornare alla finestra di salvataggio e scegli un nome libero. Anche se confermi la sostituzione, la finestra restituisce solo il percorso. Quando crei una chiave di recupero o ruoti la chiave di cifratura, Harness blocca la sovrascrittura al momento di applicare le modifiche e lascia intatta la chiave esistente.

**Se l’operazione è bloccata.** Verifica che la chiave corrisponda al backup. Salva la chiave con un nome libero ed esporta in una cartella scrivibile che non contenga già `client-backups`. I test dell’interfaccia usano nomi di file con caratteri cinesi, spazi, `#` e la sequenza letterale `%23`, oltre a percorsi di esportazione di oltre 300 caratteri. Verificano che una chiave errata non sblocchi la cronologia e che un nome già in uso o la mancanza dei permessi di scrittura non modifichino i file esistenti, la cronologia o le impostazioni dei client.

### Test connessione

Seleziona **Test connessione** nella riga corrispondente al gateway. Harness avvia un nuovo gateway, completa la negoziazione MCP e legge `tools/list` per mostrare i nomi pubblici e l’origine (server MCP o plugin di processo). Si avviano solo fonti attive con accesso esterno. Non vengono inviati prompt al modello né richieste `tools/call`.

Il risultato indica se i nomi sono stati confermati dal client, dal suo modulo MCP o solo dal gateway. Harness cerca il client in `PATH` e utilizza un profilo temporaneo con il solo gateway in esame. Non installa pacchetti e non copia le credenziali.

- **Codex CLI, Claude Code, Grok Build, Cursor, GitHub Copilot CLI e Qwen Code** restituiscono direttamente i nomi degli strumenti. Copilot usa una sessione offline; Qwen legge l’evento di inizializzazione del comando locale `/about`.
- **OpenCode** passa le definizioni degli strumenti a un provider locale temporaneo che restituisce solo i nomi. Se non sono disponibili nomi, Harness verifica la connessione con `mcp list`.
- **OMP (Oh My Pi)** usa il modulo MCP ufficiale. Sia `bun` che `omp` devono essere in `PATH` e `omp` deve puntare al pacchetto installato `@oh-my-pi/pi-coding-agent`. Con il solo eseguibile autonomo senza modulo si vedono i risultati del gateway.
- **Gemini CLI** usa Node.js e `@google/gemini-cli-core` installato accanto alla CLI. Senza il modulo, `mcp list` verifica solo la connessione.
- **VS Code** apre una finestra temporanea con un profilo e una cartella delle estensioni separati. Harness avvia solo `neverd` e legge i nomi pubblicati da `vscode.lm.tools`. Serve una versione desktop compatibile (`code` nel `PATH` o l’app nella posizione predefinita di macOS). Anche la versione portatile usa un profilo temporaneo separato.
- **Kiro, Windsurf (Cascade) e Claude Desktop**: aggiorna `neverd` nel client abituale o riavvia il client. Ripeti il test senza disconnetterti. Per le registrazioni del centro strumenti, Harness controlla se una connessione attiva ha richiesto lo stesso elenco tramite `tools/list`. Il controllo funge anche da alternativa per VS Code. I dati di accesso non vengono letti né copiati. Si conferma l’elenco inviato dal gateway, **non** quali strumenti il client abbia selezionato o approvato. In assenza di corrispondenze si vede solo il risultato del gateway.

**Verifica i nomi nel client desktop.** Accedi dal client se richiesto. Espandi `neverd` nel pannello dei server MCP di Kiro, nelle impostazioni MCP di Cascade in Windsurf o nel menu dei connettori di Claude Desktop. Confronta i nomi con il centro strumenti e verifica quali sono abilitati. Se Harness elenca `lab__stamp` e `math__square` ma il client disabilita il secondo, conta solo `lab__stamp`. Lo stato della connessione o il numero di strumenti non confermano i nomi. Non cambiare i permessi per far coincidere gli elenchi.

Per un test temporaneo, salva una copia della configurazione del client **prima di avviare l’app**. Usa un profilo separato e verifica la directory effettivamente utilizzata. Su macOS, modificare solo `HOME` non isola Claude Desktop. All’avvio l’app può riscrivere le preferenze anche prima dell’accesso.

Se non è possibile verificare il client o il test non riesce, la finestra indica che i risultati provengono dal gateway. Se la connessione riesce ma l’elenco è vuoto, controlla l’accesso esterno e ripeti il test. Nella sessione effettiva restano valide le regole del progetto e le approvazioni.

### Configurazione manuale

Seleziona **Collega client esterni → Copia configurazione**. La voce generata include il percorso effettivo della CLI e la directory dei dati. Esempio per il formato `mcpServers` con la directory predefinita:

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

Per altri formati usa lo stesso eseguibile e lo stesso elenco di argomenti. Non usare `serve --stdio`, il protocollo privato del desktop. [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) pubblica solo strumenti MCP. Non espone conversazioni, azioni del progetto, credenziali del modello o la sessione di lavoro collegata. Non inoltra risorse, prompt o traffico HTTP.

## Percorso di una chiamata

```text
neverd-harness-gui ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. La finestra chiama [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml) sulla connessione esistente. Come la CLI, usa [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) e [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) per convalidare e salvare le impostazioni in modo atomico. Visualizzare l’elenco non avvia i programmi e non mostra gli argomenti.

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) seleziona le sorgenti abilitate e autorizzate per ciascun utilizzatore e le registra nella relativa istanza di [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp). [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) fissa le registrazioni esatte per ogni passo del modello o connessione al gateway. Lo strumento `search` del server `docs` compare come `docs__search`. Ai nomi lunghi o non portabili viene aggiunto un suffisso hash. Usa il nome pubblicato.

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) inizializza il processo, scorre le pagine di `tools/list` e inoltra `tools/call` mantenendo lo schema di input. Il fornitore convalida gli argomenti. Gli strumenti contrassegnati come distruttivi o esplicitamente non limitati alla lettura sono esclusi. L’adattatore ND separato [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) continua a verificare l’identità del file e a leggere le risorse.

4. Per un [plugin di processo](plugin-host.md), [`installProcessTools`](../../lib/tools/ProcessTools.cpp) associa le azioni tramite [`ProcessActions`](../../lib/plugin/ProcessActions.cpp). Sono disponibili solo azioni `read` indipendenti, senza interfaccia, con `context: "none"` e senza servizi obbligatori dell’host. Il valore 9 viene restituito come `{"data":9}`. NPH gestisce l’annullamento; la chiusura di un client termina solo i suoi fornitori.

## Autorizzazioni e risoluzione dei problemi

**Verifica l’eseguibile, non solo le annotazioni.** I programmi vengono eseguiti con i tuoi privilegi e senza sandbox. Anche uno strumento MCP senza annotazioni può essere disponibile. Gli argomenti vengono salvati in locale: non includere segreti. I risultati possono entrare nell’input del modello e nella cronologia.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **Strumento assente:** controlla la directory, l’abilitazione e le autorizzazioni. Dopo un’aggiunta o una nuova autorizzazione, avvia un’altra esecuzione di Harness o ricollega il client. Revocare, disabilitare o modificare la voce blocca le chiamate successive al momento della verifica, anche se il vecchio elenco mostra ancora il nome. Il lavoro già avviato non viene annullato.

- **Inizializzazione non riuscita:** `doctor` controlla i file locali e le intestazioni del catalogo, non la negoziazione della connessione. Correggi o disabilita la sorgente indicata e riprova. `remove` elimina solo la voce, non i file.

- **Test di regressione:** dopo aver compilato la CLI e i programmi di supporto con i test abilitati, verifica in locale il protocollo, i fornitori e l’area di lavoro. Non serve un modello a pagamento.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

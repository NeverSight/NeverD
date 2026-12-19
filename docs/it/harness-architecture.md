**Lingue**: [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Indice della documentazione](README.md)

# Architettura di NeverD Harness e dell’ambiente di lavoro

> [Guida in inglese](../harness-architecture.md)

**Proposta, senza modifiche alle impostazioni predefinite.** Mantenere un’unica distribuzione desktop con due punti di accesso. Inizia un’indagine in Harness quando la domanda riguarda più file o sessioni. Apri direttamente l’ambiente di lavoro se conosci già il punto da esaminare o vuoi modificare un progetto. Per lavorare in autonomia in una delle due finestre non dovrebbe essere necessario tenere aperta l’altra.

## Componenti disponibili oggi

| Punto di accesso | Compito | Limiti |
|---|---|---|
| `neverd-harness-gui` e `neverd-harness run` | Gestire indagini su più oggetti, con obiettivi, conversazioni, riscontri e proposte sottoposte a revisione. | Il [runtime di Harness](../../tools/neverd-harness/README.md) gestisce il progetto. Entrambi usano la conversazione selezionata, ma non condividono un processo in esecuzione. |
| `neverd-gui` e `neverd-harness-ui` | Esaminare codice, grafi, riferimenti e tipi. Interrogare Harness sulla selezione corrente e risalire da una risposta a un indirizzo. | Il [plugin](gui-plugins.md) è un client, non il runtime. Ha una chat separata. Cambiare progetto annulla la richiesta associata alla sessione. |
| `neverd`, `neverd-worker` e `libneverd` | Fornire l’analisi da riga di comando, le sessioni dei worker e la semantica del codice binario. | Di norma Harness legge i dati tramite un worker per oggetto. Il plugin dell’ambiente di lavoro consulta la sessione attiva tramite un ponte locale. Non è il modello a definire la semantica delle istruzioni. |

Il [pacchetto desktop](../../tools/neverd-gui/PACKAGING.md) può essere distribuito senza Harness. Entrambi i client grafici avviano `neverd-harness serve --stdio` con modalità di sessione diverse. Usare lo stesso eseguibile non significa condividere una conversazione, un blocco di scrittura o un’autorizzazione.

## Condividere gli strumenti non significa condividere il progetto

Nel [Centro strumenti](harness-tools.md) registri una sola volta i server MCP locali e i plugin di processo idonei. `ToolHub` seleziona le sorgenti separatamente per Harness e per i client esterni tramite il [livello degli strumenti](tools-layer.md) esistente. All’inizio entrambe le autorizzazioni sono disattivate. Installare un plugin nell’ambiente di lavoro non concede nessuna delle due.

I client esterni usano `neverd-harness gateway --stdio` senza dover tenere aperta una finestra. Condividono un catalogo, non i provider in esecuzione, le credenziali o le conversazioni. Per esaminare uno specifico file di input o una sessione dell’ambiente di lavoro condivisa esplicitamente, usa [NeverD MCP](../../tools/neverd-mcp/README.md) con `--file` o `--attach`. Entrambe le modalità di registrazione usano per impostazione predefinita il nome `neverd`. Se le usi entrambe nella configurazione di uno stesso client, assegna alla connessione diretta un nome distinto con `--name`.

## Passaggio proposto tra le due interfacce

1. **Aprire un riscontro alla fonte.** Oggi il [pulsante nella vista dei riscontri](../../tools/neverd-harness-gui/ui/EvidenceView.qml) passa solo l’ID dell’oggetto. Individua il riscontro salvato nel progetto di analisi previsto. Riutilizza i [collegamenti dell’ambiente di lavoro](gui.md) con l’hash del file di input, un indirizzo relativo verificato e la vista richiesta. Rifiuta una build diversa. Se il progetto non è univoco, chiedi all’analista di scegliere. Se non puoi verificare la posizione o la revisione, mostra la registrazione storica anziché tentare di indovinarla.
2. **Proseguire in un’indagine.** Consenti all’analista di scegliere la destinazione e di vedere in anteprima la domanda, la selezione e i riscontri da trasferire. Conservane l’origine e l’ambito. Non unire mai conversazioni private o autorizzazioni solo perché due oggetti hanno lo stesso hash. L’annullamento deve lasciare invariata la destinazione.
3. **Esaminare le modifiche senza chiudere l’ambiente di lavoro.** Oggi una chat collegata alla sessione non può usare `propose_change` e un processo di scrittura autonomo deve attendere che l’ambiente di lavoro rilasci il blocco. Riutilizza la procedura di ridenominazione con revisione descritta in [#2206](https://github.com/NeverSight/NeverD/issues/2206). Mostra entrambi i nomi, la motivazione e i riscontri. Non salvare modifiche estranee alla ridenominazione. Dopo l’approvazione, il processo che detiene il blocco di scrittura ricontrolla l’input, la revisione e il valore precedente, salva una sola volta e restituisce una ricevuta. Rifiuta le modifiche basate su uno stato superato. Non ripetere una scrittura dall’esito incerto e non annullare una modifica se nel frattempo ne sono state apportate altre.

Per esempio, il fatto che una funzione accetti solo i valori 1 e 2 per un byte non dimostra che quel byte indichi una «versione». Distingui il controllo osservato dalla sua interpretazione. Un riferimento valido conferma la fonte, non la conclusione dell’analista.

## Criteri di accettazione e decisione sul prodotto

Prova il percorso di andata e ritorno con un file di input rinominato, una build diversa, due progetti con byte identici, una modifica intervenuta nel frattempo e una risposta persa. Verifica che una modifica rifiutata lasci intatto il progetto, che una modifica accettata possa essere annullata se si trova ancora in cima alla cronologia e che un client del gateway non ottenga accesso all’indagine.

Confronta l’analisi nel solo ambiente di lavoro, l’assistente integrato, un agente esterno che usa lo stesso motore e l’area di lavoro di Harness collegata all’ambiente di lavoro. Misura il tempo necessario per ottenere una risposta corretta e verificata in modo indipendente, il numero di modifiche errate accettate, il tempo necessario per riprendere il lavoro il giorno dopo e il costo del modello. Presenta separatamente i risultati delle attività su una sola funzione e di quelle che riguardano più oggetti. Cambia il punto di accesso predefinito solo se i risultati lo giustificano. La proposta non richiede un nuovo motore, un demone globale, un secondo processo di scrittura per il progetto o un programma di installazione separato.

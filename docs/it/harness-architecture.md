**Lingue**: [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Indice della documentazione](README.md)

# Architettura di NeverD Harness e dell’ambiente di lavoro

> [Guida in inglese](../harness-architecture.md)

**Architettura implementata. Il punto di accesso predefinito non cambia.** Un unico pacchetto desktop offre due punti di accesso indipendenti. Avvia l’indagine in Harness se riguarda più file o sessioni. Apri direttamente l’ambiente di lavoro per esaminare una posizione nota o modificare un progetto. Ogni finestra funziona anche da sola.

## Componenti disponibili oggi

| Punto di accesso | Compito | Limiti |
|---|---|---|
| `neverd-harness-gui` e `neverd-harness run` | Gestire indagini su più oggetti, con obiettivi, conversazioni, riscontri e proposte sottoposte a revisione. | Il [runtime di Harness](../../tools/neverd-harness/README.md) gestisce il progetto. Entrambi usano la conversazione selezionata, ma non condividono un processo in esecuzione. |
| `neverd-gui` e `neverd-harness-ui` | Esaminare codice, grafi, riferimenti e tipi. Interrogare Harness sulla selezione corrente e risalire da una risposta a un indirizzo. | Il [plugin](gui-plugins.md) è un client, non il runtime. Ha una chat separata. Cambiare progetto annulla la richiesta associata alla sessione. |
| `neverd`, `neverd-worker` e `libneverd` | Fornire l’analisi da riga di comando, le sessioni dei worker e la semantica del codice binario. | Di norma Harness legge i dati tramite un worker per oggetto. Il plugin dell’ambiente di lavoro consulta la sessione attiva tramite un ponte locale. Non è il modello a definire la semantica delle istruzioni. |

Il [pacchetto desktop](../../tools/neverd-gui/PACKAGING.md) può essere distribuito senza Harness. Entrambi i client grafici avviano `neverd-harness serve --stdio` con modalità di sessione diverse. Usare lo stesso eseguibile non significa condividere una conversazione, un blocco di scrittura o un’autorizzazione.

Ogni client ripristina la propria chat. [HarnessProcess](../../tools/neverd-harness/client/HarnessProcess.cpp) ricompone tutti i frammenti degli aggiornamenti voluminosi prima di mostrarli. Il plugin riceve solo i campi della chat destinati alla visualizzazione. Il protocollo privato del desktop non è MCP. Il gateway e `neverd-mcp` condividono la [negoziazione della versione](../../tools/common/transport/McpProtocol.h), non gli strumenti o le autorizzazioni.

**Sforzo di ragionamento automatico.** In modalità automatica, inizia la richiesta con `ultrathink` per richiedere il livello confermato più alto per quel turno. Una citazione non è un comando. Altrimenti Harness valuta localmente il compito, il contesto e i risultati degli strumenti. Più vincoli possono giustificare uno sforzo elevato senza richieste aggiuntive, mentre una traduzione lunga può richiederne poco.

Solo se la difficoltà è incerta e sono disponibili almeno due livelli è possibile **una valutazione aggiuntiva per turno, potenzialmente a pagamento**. Di norma valuta il modello attuale. Per usarne un altro sullo stesso server, apri `/advisor`, seleziona «Usa il consulente per valutare lo sforzo automatico» e salva. La scelta è indipendente dalla consultazione automatica. Risponde sempre il modello principale. I livelli manuali saltano la valutazione; i tentativi successivi e gli strumenti non la ripetono.

La valutazione riceve solo estratti della domanda attuale e, se disponibile, della precedente domanda dell’utente. Non usa strumenti ed è limitata a 128 token di uscita e 8 secondi. Se il livello restituito non è valido, si applicano le regole locali. L’orologio mostra tempo e token della valutazione, già inclusi nei totali. Per usare solo le regole locali, imposta `NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` all’avvio.

Se il primo passo richiede espressamente `read_project_file` e sono disponibili sia lo strumento sia il livello di conversazione abituale, un compito altrimenti ambiguo parte dal livello di conversazione abituale senza valutazione aggiuntiva. L’interfaccia indica il motivo. Il livello si adatta poi ai risultati e agli errori.

Se il percorso è noto, Harness consiglia di leggere direttamente il file senza cercarlo in parallelo. Nella chat ordinaria, se per la richiesta sono stati solo letti file del progetto e tutte le letture sono riuscite, Harness invita il modello a rispondere direttamente se i dati sono sufficienti. Rimangono possibili le ricerche dei dati mancanti e le verifiche richieste. Non viene imposto un limite alle chiamate e si può riprovare. Aggiungendo `--baseline-cli PATH --paired-rounds 3` alla prova a pagamento qui sotto si confronta la modalità automatica ibrida di due versioni per tre cicli, alternando l’ordine. `toolSteps` registra le categorie degli strumenti per ogni richiesta al modello, senza argomenti.

Il test facoltativo a pagamento [`ChatEffort.py --study`](../../tools/neverd-harness/README.md#opt-in-text-quality-trials) confronta le modalità automatiche locale e ibrida con quattro livelli fissi su problemi di ragionamento e letture successive di file. Verifica risposte, contenuti e ordine di lettura e include tempo e token della valutazione. Si valuta la risposta così come viene mostrata. Se si richiede solo un valore, al modello viene chiesto di non aggiungere i calcoli nelle note. Le note eventualmente fornite restano visibili.

Nei confronti a coppie, verifica prima la risposta visualizzata e la sequenza delle letture, poi la velocità. Esamina separatamente `judgeMs`, `answerMs` e `toolMs`. Saltare la valutazione non sempre riduce i token o i tempi delle richieste più lente: uno sforzo maggiore può prolungare la risposta.

Oltre alla mediana, confronta `p90Ms` e `p95Ms`. `atOrAboveP90` include tutti i turni che raggiungono o superano la soglia. `answerAfterProgressMs` include la generazione e la trasmissione, non solo il ragionamento. Nei confronti a coppie `byWorkload` separa le attività di testo e quelle sui file. Non sommare `p90AnswerQueueMs` e `p90AnswerAfterProgressMs`: possono riferirsi a turni diversi.

In `auto.vsBaseline` confronta i nuovi errori e le risposte corrette rispetto a prima. Un valore positivo di `tokenDelta` indica un consumo maggiore.

**Budget di ragionamento basato sui risultati precedenti (disattivato per impostazione predefinita).** [`EffortBudget.py`](../../tools/neverd-harness/README.md#historical-effort-budget) confronta offline prove già valutate, senza leggere le chat private. Solo una prima domanda ambigua senza strumenti può usare `medium` o `high` al posto della valutazione del modello. Modello, endpoint e limite di output devono coincidere. Restano invariati il livello manuale, il consulente attivo, le richieste esplicite di ragionamento approfondito e le sequenze di strumenti. L’app mostra livello e motivo. Il confronto a coppie con `--history-budget` è a pagamento. Scarta la proposta se una risposta è errata, manca una lettura richiesta oppure non diminuiscono sia la latenza P90 sia i token totali. Imposta `NEVERD_HARNESS_EFFORT_BUDGET` sul contenuto JSON convalidato per un solo processo. Riavvia senza la variabile per disattivare la funzione.

In quattro serie di confronti con `morph-dsv41flash-1214`, entrambe le varianti hanno ottenuto 20/20 nei turni in cui la decisione è cambiata. In questi turni la latenza P90 è scesa del 20,1% e i token del 16,2%. Su tutte le 80 coppie i token sono diminuiti del 4,1%, ma la P90 è salita del 7,4%. Entrambe le differenze nel punteggio rigoroso (78/80 contro 80/80) riguardano turni con strumenti in cui la politica non è cambiata. L’esperimento resta disattivato.

**Latenza con ragionamento elevato.** [`--high-budget`](../../tools/neverd-harness/README.md#high-effort-latency-study) ricava offline un obiettivo indicativo dalle esecuzioni precedenti riuscite. Mantiene `high`, il limite di output e le verifiche. Solo la prova testuale isolata riceve l’indicazione, non le chat normali o le sequenze di strumenti. Le attività lente sono definite in base alla misurazione precedente e sono le stesse per entrambe le varianti.

In quattro serie con `morph-dsv41flash-1214`, entrambe le varianti hanno ottenuto 7/8 nelle attività prima lente, ma una risposta corretta è diventata errata e viceversa per un’altra. La latenza P90 (il massimo su otto misure) è salita da 17,730 a 37,861 s e il consumo da 18.584 a 24.669 token. La prova non ha superato i criteri. Auto resta invariato.

Nella chat principale e in quella laterale, sotto la risposta compaiono il livello inviato con l’ultima richiesta e il motivo. Se la prima scelta era diversa, fai clic sull’orologio per confrontarle. Il valore predefinito del fornitore indica che non è stato specificato un livello. Non è una misura del ragionamento interno del modello.

## Condividere gli strumenti non significa condividere il progetto

Nel [Centro strumenti](harness-tools.md) registri una sola volta i server MCP locali e i plugin di processo idonei. `ToolHub` seleziona le sorgenti separatamente per Harness e per i client esterni tramite il [livello degli strumenti](tools-layer.md) esistente. All’inizio entrambe le autorizzazioni sono disattivate. Installare un plugin nell’ambiente di lavoro non concede nessuna delle due.

I client esterni usano `neverd-harness gateway --stdio` senza dover tenere aperta una finestra. Condividono un catalogo, non i provider in esecuzione, le credenziali o le conversazioni. Per esaminare uno specifico file di input o una sessione dell’ambiente di lavoro condivisa esplicitamente, usa [NeverD MCP](../../tools/neverd-mcp/README.md) con `--file` o `--attach`. Entrambe le modalità di registrazione usano per impostazione predefinita il nome `neverd`. Se le usi entrambe nella configurazione di uno stesso client, assegna alla connessione diretta un nome distinto con `--name`.

L’ispettore delle evidenze usa il worker o il fornitore MCP selezionato dalla lettura successiva. Una lettura in corso mantiene la propria origine. Nella chat del plugin un indirizzo nella domanda non basta per la navigazione. Serve una lettura completa e riuscita con un indirizzo risolto dallo stesso worker ancora collegato. Il banco di lavoro ricontrolla progetto, sessione e revisione. Le evidenze precedenti restano consultabili. Un disassemblato vuoto non fornisce una destinazione. Si può comunque passare a una funzione priva di riferimenti incrociati se il worker ne conferma l’indirizzo nella stessa revisione.

Harness verifica che le pagine dell’istantanea siano consecutive fino alla fine dichiarata. In caso di salti o di fine anticipata conserva solo la parte iniziale verificata, contrassegnandola come parziale. L’ispettore consente di aprire l’ambiente di lavoro e proporre una rinomina solo per una [posizione salvata e verificata](../../tools/neverd-harness/runtime/WorkbenchLink.cpp). Il runtime rilegge le evidenze a ogni azione. Per un progetto aperto, l’utente approva la modifica nell’ambiente di lavoro corrispondente, che la esegue.

Anche senza il plugin di chat, il banco di lavoro indica in `get_info` le operazioni `handoff` supportate. Prima di registrare l’intenzione di scrivere, Harness verifica che siano supportate l’operazione e la consultazione della ricevuta. Se l’apertura offline restituisce `project_locked` prima della scrittura, la proposta di rinomina resta `pending` per la revisione nel banco di lavoro. Se si perde la risposta a una scrittura nella sessione attiva, consultare la ricevuta senza ripetere la scrittura.

## Passaggio tra finestre senza modello

1. **Aprire la prova.** Nell’[ispettore](../../tools/neverd-harness-gui/ui/EvidenceView.qml), cercare una funzione per nome con il processo nativo e aprirla nell’area di lavoro NeverD. Il [collegamento](gui.md) usa l’indirizzo relativo risolto e la vista, non la ricerca. Dopo uno spostamento o con progetti dai byte identici, scegliere la destinazione. Una build diversa viene rifiutata. Se posizione o revisione non sono verificabili resta la prova storica.
2. **Restituire un’osservazione.** Selezionare il codice, scrivere la domanda nel plugin e premere ↗ invece di Invia. Controllare indagine, conversazione, indirizzo, selezione e ID della prova. La conferma aggiunge alla bozza senza contattare il modello. Annullare o cambiare progetto non trasferisce nulla. Chat private, credenziali e autorizzazioni restano separate.
3. **Esaminare una rinomina.** Proporre un nome dalla prova all’ingresso della funzione. In Modifiche scegliere la revisione nell’area di lavoro. La chat collegata non offre `propose_change`. Il [comando con revisione](https://github.com/NeverSight/NeverD/issues/2206) richiede il progetto corrispondente salvato accanto al file e senza modifiche in sospeso. Confrontare i nomi e le prove prima di approvare. Gestire le note separatamente e aggiornare la prova. Se si perde la risposta, la verifica della ricevuta legge solo cronologia e nome. Si annulla solo se l’ultima voce coincide.

Per esempio, il fatto che una funzione accetti solo i valori 1 e 2 per un byte non dimostra che quel byte indichi una «versione». Distingui il controllo osservato dalla sua interpretazione. Un riferimento valido conferma la fonte, non la conclusione dell’analista.

## Criteri di accettazione e decisione sul prodotto

Prova il percorso di andata e ritorno con un file di input rinominato, una build diversa, due progetti con byte identici, una modifica intervenuta nel frattempo e una risposta persa. Verifica che una modifica rifiutata lasci intatto il progetto, che una modifica accettata possa essere annullata se si trova ancora in cima alla cronologia e che un client del gateway non ottenga accesso all’indagine.

Confronta l’analisi nel solo ambiente di lavoro, l’assistente integrato, un agente esterno che usa lo stesso motore e l’area di lavoro di Harness collegata all’ambiente di lavoro. Misura il tempo necessario per ottenere una risposta corretta e verificata in modo indipendente, il numero di modifiche errate accettate, il tempo necessario per riprendere il lavoro il giorno dopo e il costo del modello. Presenta separatamente i risultati delle attività su una sola funzione e di quelle che riguardano più oggetti. Cambia il punto di accesso predefinito solo se i risultati lo giustificano. L’architettura non richiede un nuovo motore, un demone globale, un secondo processo di scrittura per il progetto o un programma di installazione separato.

Copia il [modulo CSV vuoto](../../tools/neverd-harness/tests/fixtures/handoff-study-template.csv) per ogni partecipante e assegna a ciascuno un numero di blocco anonimo distinto. Usa [HandoffStudy.py](../../tools/neverd-harness/tests/HandoffStudy.py) per riepilogare i dati. Le misure mancanti sono indicate con `NA`. Non sono inclusi risultati di prove con utenti.

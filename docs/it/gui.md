**Lingue**: [English](../gui.md) | [简体中文](../zh-CN/gui.md) | [繁體中文](../zh-TW/gui.md) | [日本語](../ja/gui.md) | [한국어](../ko/gui.md) | [Français](../fr/gui.md) | [Deutsch](../de/gui.md) | [Español](../es/gui.md) | [Italiano](gui.md) | [Русский](../ru/gui.md) | [العربية](../ar/gui.md)

[← Indice della documentazione](README.md)

# Ambiente di lavoro desktop di NeverD

> Questa pagina riassume la [guida in inglese](../gui.md); la tabella completa delle scorciatoie, il comportamento delle finestre di dialogo e i casi limite restano lì.

L’ambiente di lavoro desktop è un’applicazione Qt Widgets con processi `neverd-worker` separati per la navigazione e per le analisi onerose. Si avvia con il layout di un disassemblatore interattivo classico e ne mantiene i nomi delle finestre, i menu e le scorciatoie predefinite, con i colori Visual Studio Code Dark+ (predefinito), Light+ e ad alto contrasto. La maggior parte delle icone sono Codicons, le icone di Visual Studio Code (CC BY 4.0, citate in «Informazioni su NeverD»), ciascuna dipinta in un solo colore pieno per il tipo di comando e adatto al tema; i formati degli operandi sono contorni di JetBrains Mono NL; il chrome dei controlli, i glifi di avvio rapido e il logo sono di NeverD. I worker collegano la stessa libreria condivisa `libneverd` della CLI tramite la sua ABI C pubblica, quindi analisi e decompilazione restano nella libreria e Qt si limita a presentare i risultati e a coordinare le richieste. Le richieste di sorgente e di grafo usano un worker usa e getta in sola lettura, così una decompilazione lunga non trattiene le richieste dell’elenco delle funzioni né del disassemblato. La GUI non collega né LLVM né la CLI, e la navigazione non richiede alcun servizio di modelli.

## Compilazione

Qt è facoltativo e viene cercato solo quando `NEVERD_BUILD_GUI=ON`:

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

Per uno sviluppo desktop rapido, compilare rispetto a un motore condiviso esistente e della versione corrispondente:

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| Uso | Riga di comando (CLI) | GUI |
| --- | --- | --- |
| Analizzare un binario | `neverd` | `neverd-gui` |
| Lavorare con progetti Harness | `neverd-harness` | `neverd-harness-gui` |

Comandi brevi in `bin/`: `nd` e `nd-gui` per NeverD, `ndh` e `ndh-gui` per Harness (rispettivamente CLI e GUI). Windows usa script `.cmd` e macOS usa script per le interfacce grafiche. Gli altri comandi brevi sono collegamenti simbolici relativi. Per ometterli, configurare con `-DNEVERD_COMMAND_ALIASES=OFF`.

Su Windows ogni nome riceve l’estensione `.exe`. Su macOS aprire `bin/neverd-gui.app` o `bin/neverd-harness-gui.app` nella directory di compilazione; i pacchetti `NeverD.app` e `NeverD Harness.app` portano il proprio worker nel bundle e tengono i due comandi CLI in `bin/`. Per Windows è disponibile uno ZIP e per Linux un archivio tar.xz; Debian e Ubuntu offrono inoltre un `.deb` facoltativo e Arch Linux un `.pkg.tar.zst` nativo. Su Linux eseguire `build-gui/bin/neverd-gui FILE` oppure usare la voce desktop installata.

La compilazione richiede C++20, CMake 3.24+, Qt 6.12+ (Core, Gui, Widgets, Network, Svg, Sql con il suo driver SQLite, Concurrent e LinguistTools, più gli header GuiPrivate e WidgetsPrivate) e Python 3.10+ per i test e l’adattatore MCP. La prima configurazione scarica nlohmann/json 3.11.3 e KDDockWidgets 2.4.1 verificando digest SHA-256 fissati. La CI desktop fissa Qt 6.12.0; per le patch di sicurezza necessarie vedere la [guida al packaging](../../tools/neverd-gui/PACKAGING.md#qt-baseline) e distribuire esattamente la build di Qt usata per compilare gli header privati. Su Windows impostare `NEVERD_ENGINE_LIBRARY` sulla DLL di runtime e `NEVERD_ENGINE_IMPLIB` sulla relativa libreria di importazione `.lib`. Il solo worker si compila senza Qt con `NEVERD_BUILD_WORKER=ON` oppure configurando `tools/neverd-worker` in modo autonomo.

## Apertura dei file

Aprire un binario o un progetto con **File → Apri**, oppure trascinare un file sull’avvio rapido, sull’ambiente di lavoro o su una vista flottante. Il file di origine resta dov’è. Gli URL web non sono accettati. **File → Nuova istanza** avvia un altro ambiente di lavoro con il proprio worker. Un file già aperto in un altro ambiente di lavoro non viene aperto due volte, perché il suo lock di scrittura lo limita a un solo ambiente di lavoro. Se un programma è già aperto, aprirne un altro con **File → Apri**, dai file recenti o per trascinamento avvia in modo predefinito un ambiente di lavoro separato, come in IDA. L’ambiente attuale conserva le modifiche non salvate; **Apri gli altri file in una nuova istanza** in **Opzioni → Generale** lo disattiva.

Nell’ambiente di lavoro scegli **Visualizza → Strumenti di revisione**. Da **Avvio rapido**, scegli **Vai** o premi **Esc** per accedere all’ambiente di lavoro senza aprire un file. Si aprono in schede ancorabili, senza sostituire il programma corrente né aprire finestre separate. Chiudere una scheda la nasconde soltanto. Per ritrovarla usa lo stesso menu. Puoi anche trascinare file o cartelle locali sull’avvio rapido o nell’ambiente di lavoro:

- **Ispettore oggetti**: se non ci sono progetti aperti, trascina un singolo file `.o`, `.obj`, `.a` o `.lib` oppure una cartella di artefatti. Per caricare un file oggetto come programma, usa **File → Apri**.
- **Revisione offline dei pacchetti**: trascina `package.json`, `package-lock.json`, `npm-shrinkwrap.json` o un archivio TAR, TGZ o ZIP per vederne l’anteprima, senza salvataggio automatico. Un file `.ndreview` permette di consultare una revisione salvata. Le decisioni vengono applicate solo dopo la conferma del ripristino.
- **Confronta binari**: trascina insieme due file distinti, anche due file `.o`. Il primo compare nel campo **Primario**, il secondo in **Secondario**. Verifica l’ordine e premi **Confronta** per avviare il confronto.
- **Grafo di confronto delle versioni**: trascina uno o più rapporti `.nddiff` o un singolo grafo `.ndlineage`. Per ripristinare un singolo confronto, scegli i due input originali nella scheda **Confronto binario**, trascina lì un file `.nddiff` e premi **Riapri confronto**.

**Scambia lati** scambia percorsi, formati e indirizzi di base. Negli elenchi, **F8** e **Shift+F8** scorrono ciclicamente le modifiche della coppia di funzioni. **Solo differenze** confronta i valori completi e nasconde i campi identici su entrambi i lati.

**Aggiungi al grafo delle versioni** apre il confronto salvato senza inviare le bozze.

Nella scheda di revisione offline i controlli per selezionare le evidenze appaiono dopo l’acquisizione dell’anteprima. Il nome del file suggerisce il formato del contenitore o del manifesto. Verifica la selezione prima di ispezionare un archivio o valutare un manifesto. La sola anteprima di un altro pacchetto non modifica il rapporto corrente.

Dopo il confronto dei binari, seleziona una coppia di funzioni. I due elenchi di istruzioni scorrono insieme. Per i rapporti salvati, **Confronta istantanee** mostra entrambi i lati del rapporto selezionato. Nella valutazione di un pacchetto, seleziona un risultato per vedere **Dettagli** o il JSON. **Ingressi** mostra di nuovo le impostazioni.

I dettagli della revisione si aprono nella stessa scheda del confronto. Seleziona **Indietro** o premi Esc per tornare indietro di una pagina. La bozza viene conservata senza essere inviata.

Trascina un file [Lua](lua-recovery.md), [Java](jvm-recovery.md) o [Python](python-recovery.md) nell’avvio rapido o nell’ambiente di lavoro. Per i JAR e i pacchetti Python scegli un elemento sopra il disassemblato. Seleziona una funzione a sinistra: **Bytecode** mostra le istruzioni originali della macchina virtuale e **Pseudocodice** il sorgente ricostruito. Se le righe sono associate, la selezione in una vista porta alla riga corrispondente nell’altra. I file sorgente vengono mostrati senza generare bytecode. Alla chiusura del documento viene ripristinata la disposizione precedente.

Trascina moduli WebAssembly e assembly .NET CLI nella finestra principale. Seleziona la funzione o il metodo a sinistra: al centro trovi le istruzioni originali, a destra il codice C recuperato (non C#) o la diagnostica. Le DLL native si aprono ancora come immagini native.

Per i file Web locali UTF-8 (`.js`, `.mjs`, `.cjs`, `.html`, `.htm`, `.css`, `.jsx`, `.tsx`), al centro trovi il testo originale e a destra il frammento selezionato. Il lettore offline può isolare le funzioni JavaScript di primo livello e gli script incorporati nell’HTML. Senza un risultato attendibile resta leggibile l’intero file. Non esegue pagine né scarica script. Rimuovi l’etichetta nella chat per omettere la selezione. Premi il numero della citazione per l’anteprima, poi aprila nell’area di lavoro per raggiungere la riga senza perdere la bozza.

Se la sintassi di un file `.js` non è valida per uno script classico, il lettore prova la sintassi dei moduli ES. A destra appare la prima sezione disponibile con i numeri di riga originali. Seleziona il nome del file per leggerlo per intero.

Premi `G` in uno dei due riquadri e inserisci un numero del margine. Per il sorgente indica la riga visualizzata, che per una sezione Web è quella del file originale. Per le istruzioni della VM inserisci il PC decimale esatto di un’istruzione della funzione corrente. Filtra le funzioni con `Ctrl+P`, scorri i risultati con le frecce e premi Invio per aprire la selezione. Con `Ctrl+F` puoi filtrare i nomi nell’elenco delle funzioni o cercare testo nel riquadro del codice attivo. Indietro e Avanti ripristinano entrambi i cursori anche passando da una voce all’altra nello stesso JAR o pacchetto Python. Se non è possibile verificare la voce di destinazione, la vista e la cronologia restano invariate.

Aprendo un riferimento al codice, solo la scheda o il riquadro mobile di destinazione passa in primo piano. Se sono disponibili solo i sorgenti o solo le istruzioni, la chat dell’area di lavoro usa la posizione nel riquadro che contiene il codice.

In **Avvio rapido**, l’icona indica il formato del file. Tranne che per i progetti, il formato viene riconosciuto dall’intestazione. Se è sconosciuto, compare `BIN`. Nel menu **File** e nella finestra di selezione dei file, le icone si basano solo sull’estensione.

Fare clic con il pulsante destro su un file recente e scegliere **Cancella cronologia**. Dopo la conferma vengono rimossi solo i percorsi e le date di apertura, non i file.

Se l’elenco è vuoto, Invio sceglie **Nuovo**. Il segno Invio indica l’azione predefinita; passare il puntatore su un’altra azione non lo sposta.

**Applica automaticamente le firme incluse quando apri un file** è disattivato per impostazione predefinita in **Opzioni → Generale**. Se attivo, usa l’albero risolto: prima `signature/` accanto all’eseguibile, poi `NEVERD_SIGNATURE_DIR` e, solo per i pacchetti macOS firmati con certificato, la directory dati utente. Un errore di caricamento non impedisce di aprire il file. Il caricamento manuale rimane disponibile.

**File → Carica file → Applica le firme incluse** applica subito lo stesso albero al file aperto, senza scegliere una directory. Anche il menu contestuale della finestra delle funzioni lo offre, su una riga o sotto le righe. Se la libreria manca, la finestra mostra la destinazione prima del download: `signature/` accanto al programma o alla `.app`, oppure Application Support dell’utente solo per i pacchetti macOS firmati con certificato. Indica la fase, i byte ricevuti e la percentuale se la dimensione totale è nota. Si può annullare il download, riprovare dopo un errore o continuare l’estrazione in background.

Un’acquisizione PE senza i dati TLS o di certificato finali viene caricata segnalando i metadati non disponibili; metadati di ingresso o di importazione inutilizzabili sono segnalati in **Output**, e un punto di ingresso sconosciuto si apre su una regione di codice mappata per la navigazione, senza ricostruire l’OEP del programma. I percorsi locali usano UTF-8 su ogni piattaforma, quindi nomi in cinese, spazi e altri caratteri Unicode funzionano senza cambiare la tabella codici di Windows. Menu ed elenchi usano le famiglie Noto incluse alla dimensione predefinita della piattaforma, le viste di codice usano JetBrains Mono NL incluso, Ctrl più la rotellina (Command su macOS) cambia il carattere del codice e **Ripristina dimensione carattere** ripristina il valore predefinito della piattaforma.

Su Windows la dimensione minima è di 13 pixel logici. Il testo latino dell’interfaccia usa Noto Sans SemiBold e il codice usa JetBrains Mono NL Bold. Prova il carattere incluso per una sessione con `neverd-gui --default-code-font` senza modificare la preferenza salvata.

Un doppio clic sul nome di una funzione in una vista di codice la segue nella stessa finestra. Indietro e Avanti restano nella finestra di codice attiva e tornano dove si trovava: ogni salto aggiunge una tappa alla cronologia, i clic e i tasti successivi a un salto non ne aggiungono, e la freccia accanto al pulsante della barra degli strumenti elenca le tappe raggiunte. Un doppio clic su un’etichetta goto passa al blocco che essa etichetta, e Indietro torna al goto.

Nello pseudocodice, fare doppio clic sul nome di una funzione ausiliaria incorporata in NeverD, come `neverd_x86_write_mxcsr`. Nello stesso riquadro si espande la sezione delle dichiarazioni e la vista passa alla definizione. Premere **Esc** per tornare al punto esatto della chiamata e ripristinare la posizione di scorrimento e lo stato della sezione (espansa o compressa). Per rivedere la definizione, scegliere **Vai alla posizione successiva** nella barra degli strumenti o premere **Ctrl+Enter**.

Nel grafo le frecce tratteggiate indicano i trasferimenti per eccezione al codice di recupero del kernel, non i salti ordinari o la prosecuzione sequenziale.

## Layout

Un avvio senza file mostra solo l’avvio rapido, e **Mostra all’avvio** decide se l’avvio successivo lo mostra di nuovo; **File → Avvio rapido** lo mostra in qualsiasi momento. Ogni file recente mostra il formato (ELF, PE, Mach-O, database NeverD o binario semplice), il nome, la cartella e l’ora dell’ultima apertura. Posizione, dimensione e stato di massimizzazione della finestra vengono ripristinati una sola volta all’avvio, il tutto schermo con F11 dura per l’esecuzione corrente e **Finestre → Carica desktop** ripristina anche la geometria salvata della finestra. Il desktop predefinito contiene:

- una barra del titolo disegnata dall’ambiente di lavoro stesso: l’icona dell’applicazione, i menu, un centro comandi che indica il file aperto e apre il riquadro comandi (**Ctrl+Shift+P**) e i pulsanti della finestra;
- la banda di navigazione in alto: l’intero spazio di indirizzi colorato per funzioni di libreria, funzioni normali, istruzioni, dati, byte inesplorati e simboli esterni. Il puntatore giallo indica la posizione corrente. Al passaggio, brevi segni sopra e sotto la banda mostrano l’anteprima e si accende la voce di legenda corrispondente, senza spostarsi. Fare clic o trascinare per navigare. Se resta spazio accanto alla legenda, l’indirizzo di anteprima resta visibile durante il trascinamento. Il nome del segmento cede prima dell’indirizzo;
- **Funzioni** a sinistra, paginata dal worker, così un milione di funzioni costa solo le sue righe visibili;
- **Vista NeverD-A** al centro, con **Vista esadecimale-1**, **Importazioni** ed **Esportazioni** come schede;
- **Output** in basso, con una riga di comando per espressioni e comandi dell’ambiente di lavoro;
- la barra di stato con l’indicatore di analisi (`AU: idle`, `AU: loading`, `AU: finding functions`, `AU: indexing references` e `AU: analysis finished`), il verso di ricerca e lo spazio libero su disco. Il riepilogo del file all’altra estremità resta visibile durante i messaggi temporanei. Quando la finestra si restringe, il riepilogo perde prima l’icona e poi si accorcia al centro. Passare il puntatore per il testo completo e il percorso.

In **Output**, selezionare il testo del registro e fare clic su **Copia** accanto alla riga di comando per copiare solo quel testo. Un segno di spunta conferma la copia. Copiare e cancellare l’output non modificano il comando in digitazione. Freccia su scorre la cronologia; se il riquadro è troppo stretto, passare il puntatore sul campo mostra la posizione corrente. Esc ripristina la bozza.

L’apertura di un file non blocca mai l’ambiente di lavoro con una finestra di attesa: una scheda sopra **Vista NeverD-A** indica il file, il passo corrente del motore, i secondi trascorsi e una barra sottile, e **Output** registra quanto è durata l’analisi iniziale. Ogni finestra è un dock: trascinare le schede per dividerle, impilarle o renderle flottanti, e trascinare la barra del titolo interna di una finestra flottante su una destinazione di aggancio per riportarla. **Finestre → Salva desktop** memorizza una disposizione e **Ripristina desktop** torna a quella predefinita.

Ogni gruppo ha una scheda selezionata; il gruppo con il titolo più marcato ha il focus da tastiera. In contrasto elevato, una linea in alto segna anche la scheda corrente di ciascun gruppo. La scheda corrente e quella sotto il puntatore mostrano il pulsante di chiusura. La sua croce resta centrata al passaggio e alla pressione. Un’evidenziazione neutra la distingue dal pulsante Chiudi rosso di una finestra.

Le nuove sottoviste, come quelle delle stringhe e dei tipi locali, si aprono nel gruppo di schede del disassemblato in uso. Se la vista del disassemblato è chiusa, viene riutilizzato un altro gruppo di documenti, se disponibile. Se il desktop lo consente, le finestre di salto, riferimenti incrociati e ricerca si aprono sopra il riquadro da cui sono state richiamate.

Se dopo il ripristino del desktop le stringhe compaiono sotto il disassemblato, fai clic sul pulsante delle stringhe nella barra degli strumenti o premi Shift+F12. Al primo richiamo la scheda torna nel gruppo del disassemblato, anche se era chiusa al salvataggio. Il menu delle finestre cambia vista senza spostarla.

Premere F5 o Tab nel disassemblato. Il primo documento di pseudocodice o IR si apre a destra, anche se nella disposizione salvata si trovava in basso. I successivi si aprono in schede della stessa colonna.

Le attività dei plugin si aprono in una scheda dello stesso gruppo. I risultati della ricerca appaiono sotto il documento, così il disassemblato rimane visibile mentre si scorrono le corrispondenze.

## Viste

L’[Ispettore oggetti](object-inspector.md) mostra il programma principale o lo script aperto nell’ambiente di lavoro. Al ripristino della disposizione compare il file corrente. La vista si aggiorna quando cambi file e si svuota alla chiusura del progetto. Gli intervalli di file, membri e indirizzi virtuali sono disponibili prima dell’analisi.

Se non ci sono progetti aperti, trascina sulla scheda un singolo file oggetto o una cartella. Puoi anche scegliere **Ispeziona file oggetto…** o **Ispeziona cartella di artefatti…** dalla palette dei comandi. La scheda non contiene pulsanti per scegliere file o cartelle.

Fai clic con il pulsante destro sulla riga da modificare e scegli **Modifica valore**. Puoi anche fare doppio clic sulla riga o selezionarla e premere F2 o Invio. Premi Invio per confermare o Esc per annullare. **Salva con nome…** salva una copia verificata in un nuovo file senza modificare l’originale.

**Disassemblato** è l’intera immagine come un unico listato ordinato per indirizzo nel formato classico: intestazioni dei segmenti, intestazioni delle funzioni con i loro attributi e le variabili dello stack, `proc`/`endp`, etichette `loc_`, elementi di dati, allineamento e commenti dei riferimenti incrociati, e la grafia classica delle istruzioni (`retn`, `[rbp+var_30]`). La barra delle frecce disegna i salti, un clic su un identificatore evidenzia ogni occorrenza e **Cerca → Blocca evidenziazione** mantiene evidenziate fino a otto parole, ciascuna con il proprio colore. Premere **Shift+V** su un’istruzione per aprire l’ispettore di istruzioni: spiega cosa fa l’istruzione e, per un’istruzione nativa, mostra i suoi byte, le sue operazioni LowIR ordinate e le operazioni MedIR che ne derivano (vedere la [guida alla navigazione per istruzioni](../gui-instruction-navigation.md#inspect-one-instruction)). La **vista a grafo** (Space) dispone la funzione corrente a livelli, con archi condizionali verdi e rossi e una panoramica del grafo.

L’apertura di un file avvia solo il disassemblato. **F5** apre una finestra di pseudocodice indipendente per la funzione corrente e **Tab** passa all’ultima finestra di codice; all’interno di una finestra del sorgente, F5 ricostruisce l’analisi di quella funzione. I cursori si seguono a vicenda, come in Hex-Rays: uno spostamento in una delle viste seleziona le righe corrispondenti nell’altra senza aggiungere cronologia, e **Sincronizza con il disassemblato** nel menu della finestra di codice lo disattiva. Cambiare scheda lascia che una decompilazione avviata finisca in background, e **Annulla richieste in sospeso** ferma esplicitamente il lavoro.

Nella vista F5 normale, HighC e LLVM C mostrano direttamente le variabili locali e nascondono la struttura di memorizzazione generata e il riempimento senza riferimenti. Se più variabili condividono la memoria, i puntatori locali possono riferirsi a elementi dello stesso array. In caso di dubbio viene mantenuta la struttura. Se l’allineamento del campo successivo può aumentare la dimensione della struttura o se la dimensione finale è ignota, i byte di riempimento necessari restano sulla riga del campo precedente. Attivare **Layout dello stack** per vedere il layout originale nelle finestre della sessione senza ripetere l’analisi. La copia del testo completo e l’esportazione conservano il layout originale.

I valori adiacenti possono comparire come `p[0]` e `p[1]`. Lo scalare che precede l’array viene mostrato separatamente solo se né la funzione chiamante né quella chiamata possono accedervi tramite l’array. La lunghezza dell’array copre tutto lo spazio rimanente, non solo i byte scritti durante una chiamata. F5 omette `_Alignas` se l’allineamento naturale dell’array è sufficiente per entrambe le funzioni.

Lo pseudocodice si legge nel linguaggio in cui è stata scritta la funzione, C++, Rust o Go quando il suo simbolo lo indica e C altrimenti, e **C** nel menu della finestra legge ogni funzione come C. `neverd decompile --language=rust`, `go` o `source` stampa le stesse viste dalla CLI. L’interruttore **Veloce** mostra il testo del percorso di decompilazione rapido per una lettura veloce; è meno esatto, e Ctrl+F5 scrive comunque la decompilazione completa. I numeri sono stampati in esadecimale a meno che il decimale sia la loro lettura naturale; un clic destro su un numero ne offre le basi e **H** alterna esadecimale e decimale. I blocchi tra parentesi graffe si comprimono con la freccia accanto al numero di riga o con Ctrl+Shift+[ e Ctrl+Shift+], e la copia include sempre il codice nascosto.

Nella finestra **F5**, attivare **Solo assembly** accanto a **Veloce**. La firma della funzione resta visibile e ogni istruzione recuperata occupa una riga. Selezionare un’istruzione per passare al suo indirizzo nel disassemblato. Gli avvisi segnalano le istruzioni mancanti. L’opzione vale solo per questa finestra e non modifica il codice esportato. Disattivarla per tornare alla vista precedente.

La vista include il prologo e l’epilogo originali. In C e C++ i blocchi Intel iniziano con `__declspec(naked)` e i blocchi GNU con `__attribute__((naked))`. Rust usa `#[unsafe(naked)]` e `core::arch::naked_asm!`. In Go la dicitura `naked` compare solo nel blocco di commenti. Se anche una sola istruzione non ha una rappresentazione in assembly Go, tutto il blocco usa la sintassi nativa indicata, così da mantenere lo stesso ordine degli operandi. La dicitura `naked` riguarda la visualizzazione: non dimostra che la funzione originale avesse questo attributo e non garantisce che il testo sia compilabile.

I nomi risolti delle destinazioni delle chiamate, delle importazioni e dei dati compaiono nei commenti accanto agli operandi originali. I colori delle istruzioni e delle etichette restano visibili anche nelle stringhe e nei commenti Go. La copia conserva solo il testo.

In **Solo assembly**, un salto diretto a un’istruzione verificata di questo elenco nomina un’etichetta locale, come loc_11EC5. Un doppio clic sul riferimento, o Enter su di esso, porta alla definizione. Indietro torna al salto. Copiare la funzione include le definizioni. Una selezione copia solo il testo scelto. I modelli GNU usano nomi locali che iniziano con .L. Rust usa etichette numeriche direzionali e lascia il nome dell’indirizzo in un commento. Salti indiretti, chiamate, costanti e destinazioni non verificate conservano gli operandi.

Nel normale pseudocodice le chiamate C per accedere alle porte e ai registri MSR restano brevi e modificabili. Se corrisponde una sola istruzione, la vista Intel la mostra in un commento, ad esempio `value = __inbyte(port); /* in al, dx */`.

L’HighC nativo salta per impostazione predefinita la semplificazione simbolica facoltativa delle espressioni; il menu **Ottimizzazione** della finestra del sorgente la abilita e **Semplificazione simbolica di tutte le funzioni** la rende predefinita. Il C tramite LLVM usa per impostazione predefinita il recupero del flusso di controllo e O2 e offre anche O0, O1, O3 e una selezione personalizzata dei passi. Gli equivalenti CLI sono `--llvm-opt=O2`, `--llvm-control-flow=true` e `--symbolic-simplify`. La vista **LLVM IR** mostra l’IR sollevato, con gli slot temporanei promossi a SSA, come modulo autonomo che si legge e si assembla da solo, e `neverd export --format ir --func` scrive lo stesso modulo.

Le stringhe vengono trovate per impostazione predefinita in ASCII, UTF-8, UTF-16LE e UTF-32LE, e le stringhe C nelle tabelle codici comuni (windows-1252, GBK, Big5, Shift-JIS ed EUC-KR) in un solo passaggio; **Opzioni → Letterali stringa** sceglie le codifiche, una tabella codici preferita e la lunghezza minima. **Cerca → Riferimenti a stringhe** (Ctrl+Shift+F12, oppure `strref [text]` nella riga di comando) elenca ogni istruzione che fa riferimento a una stringa. **Vista esadecimale-1** segue il cursore del disassemblato e **Codifica del testo** nel suo menu contestuale legge la colonna di testo con un’altra codifica.

**Importazioni**, **Esportazioni**, **Nomi**, **Stringhe**, **Segmenti** e **Segnalibri** sono selettori con filtro rapido e colonne ordinabili, e un filtro in corso può essere annullato e ripreso. La freccia di ordinamento e la sua intestazione identificano la colonna attiva. Solo le intestazioni cliccabili rispondono al passaggio e alla pressione. **Vai a** (G) accetta un indirizzo, un nome o un’espressione come `main+0x10` e mostra in anteprima dove porta Enter. I riferimenti incrociati (X, Ctrl+X, Ctrl+J) elencano i riferimenti di chiamata (`p`), salto (`j`), lettura (`r`), scrittura (`w`) e offset (`o`) dall’indice dei riferimenti del worker. **Visualizza → Apri sottoviste → Librerie di tipi** (Shift+F11) elenca le librerie di sistema i cui tipi si aggiungono a quelli del programma, e il progetto conserva la scelta in `libraries.json`. **Visualizza → Apri sottoviste → Percorsi di chiamata** trova percorsi di chiamata tra funzioni: Shift+F9 avvia un percorso nella funzione sotto il cursore e Ctrl+Shift+F9 aggiunge la tappa successiva. La riga di comando della finestra di output valuta le espressioni in esadecimale ed esegue `g`, `x`, `n`, `c`, `d`, `f`, `graph`, `hex`, `strref`, `analyze` e `save`; `help` li elenca.

## Link

Nel filtro di **Tipi locali** digitare un nome; l’elenco evidenzia il testo corrispondente. Usare Su, Giù, Page Up o Page Down per anteporre un altro tipo senza lasciare il filtro. Continuare a digitare per affinare i risultati oppure premere Tab per entrare nell’elenco. Un filtro senza corrispondenze lascia intatte le larghezze delle colonne, anche filtrando solo per origine.

**Modifica → Copia link** copia un link `neverd://` al punto che mostra la vista con il focus (un indirizzo, una funzione o riga di pseudocodice, una riga di elenco o un tipo locale). Ha la forma di quello di IDA, `neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`, con l’indirizzo relativo alla base dell’immagine e le prime cifre dello SHA-256 dell’input, così NeverD può rifiutare i link a un’altra build. **Vai → Vai al link** segue un link `neverd://` o un link `ida://` di IDA. `neverd-gui --list-instances` elenca gli ambienti di lavoro in esecuzione, `neverd-gui neverd://…` (o `--link URL`) invia un link all’ambiente di lavoro che ha il suo programma e `neverd-gui --register-link-handler` fa aprire così questi link da qualsiasi posto. I server risiedono nella directory di runtime dell’utente e rifiutano le connessioni di altri utenti.

## Tastiera

I comandi seguono per impostazione predefinita lo schema classico di IDA più F5, Tab e Ctrl+F5 del decompilatore; **Opzioni → Scorciatoie** elenca ogni comando con il suo tasto. Le scorciatoie a tasto singolo si applicano solo quando una vista di analisi ha il focus della tastiera.

| Tasto | Azione |
| --- | --- |
| G | Andare a un indirizzo, un nome o un’espressione |
| Esc / Ctrl+Enter | Posizione precedente / successiva |
| Enter / Alt+Enter | Seguire l’operando / seguirlo in una nuova vista |
| Space | Alternare vista a grafo e vista testo |
| F5 / Tab | Aprire lo pseudocodice / passare tra il disassemblato e l’ultima finestra di codice |
| X / Ctrl+X / Ctrl+J | Riferimenti all’operando / all’elemento / dall’elemento |
| N | Rinominare il nome sotto il cursore, o l’indirizzo |
| P | Creare una funzione all’indirizzo |
| D / A / U | Trasformare l’elemento in dati / stringa / byte |
| T / Y | Mostrare l’operando come offset di struttura / impostare un tipo |
| ; o / | Inserire o modificare il commento all’indirizzo corrente |
| Alt+M / Ctrl+M | Marcare una posizione / saltare a una posizione marcata |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | Cercare testo / byte e ripetere |
| Ctrl+Shift+Up / Ctrl+Shift+Down | Funzione precedente / successiva |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | Funzioni, Nomi, Segmenti, Stringhe |
| Ctrl+F | Filtro rapido in un elenco; cercare testo in una finestra di codice |
| Ctrl+W | Salvare il progetto |
| Ctrl+Shift+P | Riquadro comandi |

Il centro comandi mostra «Riquadro comandi» finché non si apre un file, poi ne mostra il nome. Se c’è spazio, accanto compare la scorciatoia. Fare clic sul centro comandi, oppure raggiungerlo con Tab e premere Invio o Spazio, per aprire il riquadro sotto di esso. **Ctrl+Shift+P** apre il riquadro sopra il pannello attivo. Nel riquadro comandi e nell’elenco delle scorciatoie, usa ↑, ↓, **Pag su** e **Pag giù** per scorrere i risultati senza uscire dal campo di ricerca.

Nel riquadro comandi e nell’elenco delle scorciatoie, due etichette di tasto affiancate sono alternative. Per esempio, `;` o `/` apre lo stesso editor di commenti. In una finestra di dialogo, Return preme il pulsante predefinito, di solito **OK**, come in IDA e su Windows. **Modifica → Copia** (Ctrl+C) copia la selezione della finestra con il focus e, in una finestra di disassemblato o di codice senza selezione, la parola sotto il cursore. **Modifica → Esporta dati** (Shift+E) esporta gli elementi selezionati o i byte esadecimali come testo esadecimale, stringa C o array C. `scripts/compare_gui_with_ida.py --ida <installation>` verifica la tabella delle scorciatoie rispetto a un’installazione di IDA.

In **Cerca → Cerca nella vista**, disattivare **Ricomincia** mostra insieme l’avviso di inizio o fine e la posizione della corrispondenza. Cambiare la lingua dell’interfaccia aggiorna l’avviso sul posto e lascia la selezione invariata.

## Caricamento di un nuovo file

Un binario senza progetto mostra prima **Carica un nuovo file**, come IDA. L’elenco riporta ogni modo in cui il motore può leggere il file, come `ELF64 for x86-64 (Shared object) [elf]` e `Portable executable for AMD64 (PE) [pe]`, con `Binary file` per ultimo. Una riga che NeverD non può caricare è disattivata, con il motivo nel suggerimento, e viene scelta la prima riga caricabile. **Binary file** legge qualsiasi file come codice di un solo processore, come servono a firmware e dump di memoria: NeverD deduce il processore dai byte con modelli statistici di 28 set di istruzioni, dice che cosa hanno mostrato i byte e lascia la scelta all’utente quando non chiariscono nulla. **Base dell’immagine**, **Offset nel file**, **Dimensione da caricare** e **Punto di ingresso** sono esadecimali, e **Piattaforma**, per impostazione predefinita **Rileva dal codice**, seleziona le convenzioni di chiamata e le dimensioni dei tipi C. La scelta è conservata in `load.json`; la CLI la riceve come `--loader binary --processor aarch64 --load-base 0x80000` (più `--load-offset`, `--load-size`, `--load-entry` e `--platform`) e `neverd identify <input>` elenca le stesse righe. **File → Carica file → Ricarica il file di input** rilegge l’input con un worker nuovo e conserva le annotazioni salvate.

Se un valore non è valido, il banco di lavoro marca il primo campo da correggere e ne spiega il motivo appena sotto i campi. Cambiare formato e tornare indietro conserva i valori già inseriti.

In **Plugin → Gestore plugin… → Registra processore…**, scegli un
[plugin di architettura](architecture-plugins.md) Python attendibile. Lo script può essere eseguito
con i tuoi privilegi nel processo di analisi già durante il riconoscimento del file. Se il contenuto
non viene riconosciuto, scegli il processore a mano. L’ingresso è un PC logico, non un offset di file.
Nel disassemblato, **Spazio** mostra il grafo e **F5** lo pseudocodice, salvo per i semplici
disassemblatori. Il progetto ricorda la scelta ma non installa lo script.

Le informazioni di debug vengono proposte prima del caricamento del file, solo per un input appena aperto, e il progetto conserva ogni risposta:

- Un PE che indica un PDB nel suo record CodeView chiede **Carica file PDB**. Se la copia corrispondente si trova altrove, i due percorsi si allineano per il confronto. Passare il puntatore per leggere per intero un percorso abbreviato. Le descrizioni accessibili dei pulsanti di risposta includono i percorsi completi. **Carica PDB** usa la copia locale corrispondente. Se manca, **Scarica PDB** recupera il file dal primo server di simboli del percorso di ricerca che lo contiene (`_NT_ALT_SYMBOL_PATH` e `_NT_SYMBOL_PATH`, per impostazione predefinita il server pubblico di Microsoft), inviando solo il nome e l’identità di build del PDB; la CLI usa `--symbol-path` e `--download-symbols`.
- Un’immagine ELF o Mach-O con DWARF chiede **Trovate informazioni DWARF**. La finestra di dialogo indica il file che le contiene, trovato nell’ordine di GDB (`.dSYM`, la directory build-ID, `.gnu_debuglink` e i file `.debug` separati); la CLI le rifiuta con `--no-dwarf`.
- Una MAP del linker viene caricata solo per un’immagine che nessun PDB né DWARF descrive, dopo aver chiesto **Trovato un file MAP**; `--map`, `--no-map` e `--map-unchecked` la controllano. Se la build è diversa, la finestra confronta le marche temporali o le posizioni della sezione oppure indica quante funzioni sono fuori dal codice. **Ignora MAP** apre per impostazione predefinita il file senza questi nomi. **Carica comunque** li importa senza verificarli.
- Un’immagine con tabella dei simboli statica chiede prima **Trovata una tabella dei simboli**, dato che chiunque può scrivervi nomi fuorvianti; `--no-symtab` salta la tabella.

**File → Carica file** carica in seguito un **File PDB**, un **File DWARF** o un **File MAP** nell’immagine aperta, e **File di intestazione C** (Ctrl+F9) apre l’editor dei tipi locali con le dichiarazioni di un header. Un PE senza identità CodeView può far confermare per l’analisi un PDB scelto dopo controlli su macchina e layout delle sezioni, e `--pdb <file> --pdb-unverified` fa lo stesso dalla riga di comando.

## Salvataggio e condivisione di un progetto

Il progetto di un binario è una cartella accanto a esso, con lo stesso nome: `ls` tiene il proprio progetto in `ls.neverd/`. Rinominazioni, modifiche alle funzioni, elementi di dati, formati degli operandi, modifiche al codice, tipi locali, segnalibri, file di debug e librerie di tipi vengono scritti man mano, mentre i commenti restano in sospeso fino a **File → Salva** (Ctrl+W). La cartella contiene una tabella JSON per tipo di modifica (`project.json`, `annotations.json`, `renames.json`, `functions.json`, `items.json`, `operands.json`, `code.json`, `types.json`, `load.json`, `bookmarks.json`, `debug.json` e `libraries.json`), i propri `.gitignore` e `.gitattributes` e una directory `local/` con la cronologia di annullamento, il journal, il desktop e il lock di scrittura di ciascun utente, che resta fuori dal controllo di versione. Le tabelle sono scritte con chiavi ordinate e righe ordinate per indirizzo, così un diff mostra solo le modifiche. `project.json` registra nome, dimensione e SHA-256 del binario, e un progetto aperto con un’altra build lo segnala nella finestra di output.

Un team condivide la cartella tramite git, senza server di progetto. Eseguire `neverd setup-git` una volta in ogni clone: configura il driver di merge `neverd merge-project`, che unisce ogni tabella riga per riga e campo per campo, così le modifiche a indirizzi diversi non vanno mai in conflitto e solo una riga modificata in modo diverso da entrambe le parti viene marcata come conflitto. L’ambiente di lavoro monitora la cartella e carica le modifiche apportate da git o da un altro strumento mentre è aperto. Script e agenti IA possono modificare direttamente i file JSON, oppure usare la CLI (`neverd annotate`, `rename`, `function-edits`, `items`, `operands`, `bookmarks`) finché nessun ambiente di lavoro detiene il progetto, o la connessione MCP dell’ambiente di lavoro finché ne esiste uno che lo detiene.

## Database

**File → Impacchetta database** scrive il progetto e il suo binario in un unico file SQLite, `ls.nddb` per `ls`, salvando prima i commenti in sospeso; ogni impacchettamento è una transazione, quindi un database non resta mai scritto a metà. Aprire direttamente un file `.nddb` per proseguire un progetto ovunque, anche senza il binario originale: l’input viene estratto in una directory di lavoro e verificato rispetto al suo SHA-256, e **File → Salva** riscrive le modifiche nel database, chiedendo prima se il progetto al suo interno è cambiato nel frattempo. Un binario in una cartella in cui non è possibile scrivere, come `/usr/bin`, si apre comunque, con database, file dei commenti e lock di scrittura conservati nella directory dei dati dell’utente. Ogni database porta l’application id SQLite `NDDB`, quindi uno rinominato si apre ancora, e il file SQLite di un’altra applicazione non viene mai letto né scritto.

## Modifiche, cronologia e analisi

I commenti restano in sospeso e vengono salvati esplicitamente, mentre rinominazioni, modifiche alle funzioni ed elementi di dati vengono confermati subito. Aprire un altro file, riavviare il worker o uscire con modifiche non salvate propone Salva, Scarta e Annulla. I comandi di annotazione, rinominazione, modifica di funzione ed elemento di dati hanno una cronologia limitata di annullamento e ripristino legata all’hash dell’input, un journal write-ahead recupera un salvataggio interrotto e un solo worker possiede un input scrivibile tramite un lock consultivo del sistema operativo.

- **Modifica → Funzioni → Crea funzione** (P) avvia una funzione al cursore ed **Elimina funzione** smette di trattarla come funzione; **Modifica funzione** (Alt+P) apre la finestra di dialogo di IDA con nome, colore e **Non ritorna**. Le modifiche sono conservate in `functions.json`, che anche `neverd function-edits <input>` legge e scrive.
- **Modifica → Rinomina** (N) assegna un nome a qualsiasi indirizzo come lo mostrano il listato e lo pseudocodice. Un nome non contiene spazi e non è mai un nome automatico come `sub_1234`. I nomi risiedono in `renames.json` e `neverd rename <input> --addr <address> --to <name>` li scrive.
- **Modifica → Codice** (C) definisce istruzioni native dal byte selezionato fino a un blocco base, **Dati** (D) scorre byte, word, dword e qword, **Stringa** (A) fa della stringa presente un elemento e **Rimuovi definizione** (U) mostra i byte come byte. Gli elementi risiedono in `items.json` (`neverd items <input> --data <address> --size 4`).
- **Modifica → Tipo di operando** mostra il numero di un operando come esadecimale (Q), decimale (H), binario (B), carattere (R), offset (O), con segno cambiato (`_`) o negato bit a bit (`~`). **Offset di struttura** (T) ordina i tipi locali in base agli accessi che la funzione compie tramite lo stesso puntatore e applica il membro a ogni istruzione che lo usa.
- **Modifica → Imposta tipo** (Y) assegna a una funzione, un parametro, una variabile locale o globale una dichiarazione C tratta dai tipi locali del programma, verificata durante la digitazione. I menu dello pseudocodice offrono anche **Dividi variabile**, **Associa a variabile** e **Dissocia variabile**. Ogni modifica è un singolo passo di annullamento e le asserzioni di tipo risiedono in `code.json`.

L’apertura di un file non avvia mai l’analisi dell’intero programma: listato, elenco delle funzioni, riferimenti e grafo provengono dal loader e dal lavoro per funzione, e il worker inattivo aggiunge le funzioni trovate dal suo rilevatore e poi costruisce in parallelo l’indice dei riferimenti. **Opzioni → Analisi → Analisi dell’intero programma** esegue la pipeline completa quando serve e aggiunge al listato le tabelle di salto degli switch recuperate. Con l’analisi nei tempi morti attiva, il primo worker di analisi renderizza anche lo pseudocodice prima della prima visita, partendo dalla funzione più piccola, e conserva il testo compatto in `local/render-ahead` e i fatti del listato in `local/listing-facts`, che si possono eliminare in qualsiasi momento.

## Tipi nei siti di chiamata

HighC segue i puntatori ai record attraverso copie locali, salvataggi privati dello stack e unioni di rami, così gli accessi ai membri mantengono i nomi dei campi quando i percorsi concordano sul tipo. Per le vtable primarie Itanium ordinarie in ELF e Mach-O, un ricevitore tipizzato e slot rilocati validati identificano il metodo virtuale dichiarato: la chiamata mostra un commento `virtual` e acquisisce riferimenti `vcall` e `vslot`. Questi descrivono la dichiarazione del tipo statico e non provano la destinazione dell’override a runtime. In **Pseudocodice** o **LLVM C** posizionare il cursore su una riga di chiamata e scegliere **Imposta il tipo di chiamata**: inserire una dichiarazione C completa come `int log(const char *format, ...);` ed elencare i tipi finali effettivi, uno per riga. Il prototipo si applica a quella chiamata in entrambe le viste C. La funzione accetta ABI C scalari e a puntatori su x64 e AArch64 per PE, ELF e Mach-O, e un valore di registro, una scrittura di stack in uscita o un portatore a virgola mobile variadico non dimostrati fanno rifiutare la modifica, senza inventare un argomento.

## Lingue, query e MCP

L’interfaccia parte in inglese e include tutte le 11 lingue del progetto; **Opzioni → Lingua** cambia subito senza ricaricare l’analisi e l’arabo riflette la cornice della finestra mentre codice e indirizzi restano da sinistra a destra. **Opzioni → Generale** sceglie il tema (Dark+, Light+, Scuro a contrasto elevato, Chiaro a contrasto elevato o Sistema, che segue la modalità chiara o scura del desktop e la sua impostazione di contrasto elevato).

Il cambio di lingua aggiorna sul posto la barra F5, lo stato, i riepiloghi compressi, l’avvio rapido e la finestra di salto, conservando vista, selezione e testo digitato. Se il riquadro F5 si restringe, spariscono prima le etichette dei pulsanti; icone e descrizioni al passaggio restano. Se non ci stanno nemmeno le icone, i pulsanti passano sotto il selettore della vista. Allargare il riquadro ripristina le etichette.

**Visualizza → Apri sottoviste → Query di analisi** esegue le query integrate su metadati dell’immagine, funzioni e stringhe. I risultati usano il carattere di codice dell’ambiente di lavoro. Cambiarne la dimensione conserva la selezione del testo. **Importa query** aggiunge definizioni di query di sola lettura da un file JSON con versione; non possono eseguire script (vedere lo schema del manifest nel [protocollo del worker](../../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests)). La CLI espone le stesse categorie, ciascuna con `--json`:

All’apertura il cursore è nell’elenco delle query. Usa i tasti freccia per selezionarne una. L’elenco si allarga per mostrare i comandi se lo spazio lo consente. Trascina il divisore per regolare la larghezza.

| Operazione di query | Esempio CLI |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

Per riutilizzare una query, salvare il suo comando e le sue opzioni in un file di argomenti di testo come `functions.args`:

```text
funcs
--json
```

Eseguirlo su qualsiasi input con `neverd @functions.args binary`. **Visualizza → Apri sottoviste → Connessioni MCP** avvia connessioni solo su richiesta: programmi stdio locali con un elenco di argomenti esplicito e Streamable HTTP con verifica TLS, credenziali bearer facoltative e un file CA personalizzato. Qui MCP è un client di interoperabilità, non un fornitore di modelli. Il server MCP nativo di NeverD, `neverd-mcp`, parla il JSON-RPC delimitato da righe di MCP 2025-11-25 ed esegue il motore nel proprio processo:

```sh
neverd-mcp --file /absolute/path/to/binary
```

Per condividere il progetto GUI aperto, abilitare la condivisione della sessione in Connessioni MCP e collegarsi con il suo file di credenziali:

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

Il collegamento interroga lo stesso worker e la stessa revisione, non avvia mai un altro scrittore del progetto e termina quando la condivisione o la GUI si chiude o il progetto cambia. Vedere i [dettagli MCP](../../tools/neverd-mcp/README.md).

## Packaging e qualificazione

`cmake --install build-gui --prefix dist` invoca lo script di deploy di Qt per i plugin Widgets, Svg e Sql, e il motore corrispondente con le sue dipendenze deve essere incluso in un pacchetto distribuibile. macOS può creare un bundle di sviluppo firmato ad hoc:

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

Questa è un’applicazione di sviluppo, non una release notarizzata. Prima di una pubblicazione, testare su ogni piattaforma di destinazione le finestre di dialogo native, gli IME, l’accessibilità, gli schermi a DPI misti e il packaging di piattaforma, perché i test offscreen non le dimostrano. `--startup-benchmark` scrive i traguardi di avvio dall’ingresso in main al primo listato dipinto (vedere l’[harness di benchmark](../../tools/neverd-gui/benchmarks/README.md)). Vedere la [guida al packaging](../../tools/neverd-gui/PACKAGING.md) per dipendenze e licenze e il [registro di qualificazione](gui-qualification.md) per le prove misurate e i criteri di rilascio rimanenti.

## Patch interattive dei byte

Premere **J** in una vista di analisi o in Hex per aprire Patch; un secondo tasto sceglie l’azione: J (NOP), A (assemblare), B (byte), F (riempire un intervallo di istruzioni selezionato), G (saltare sempre), N (non saltare mai), I (invertire), S (saltare la chiamata), K (saltare con un valore di ritorno), C (immediato), W (riscrivere la funzione), R (ripristinare), P (byte modificati) ed E (esportare). Le stesse azioni compaiono in **Modifica → Patch** e nel menu contestuale. Nel disassemblato e in Hex, **JJ** applica subito NOP, **JG**, **JN**, **JI** e **JS** applicano la loro modifica di una sola istruzione dopo la validazione del motore, e Ctrl+Z e Ctrl+Shift+Z la annullano e la ripristinano. Le modifiche di assembly mostrano un’anteprima dal vivo della codifica in sintassi Intel o AT&T e riempiono con NOP le codifiche più corte; in Hex, **F2** modifica il byte corrente.

Le righe del listato modificate portano un indicatore e una tinta e i byte esadecimali modificati sono sottolineati; **Ctrl+Alt+P** apre la tabella **Byte modificati** e **Output** registra ogni modifica confermata. Il file di input resta invariato e l’overlay risiede in `patches.json`. **Riscrivi funzione in C** compila una sostituzione con clang, NeverC o GCC in un nuovo binario e una ricevuta. **Produci binario modificato** riproduce l’overlay dall’input immutabile in un nuovo file, rifiuta le destinazioni esistenti, ricalcola i checksum PE e rimuove le firme del codice solo su richiesta esplicita. La CLI mostra in anteprima, applica, ripristina ed esporta le patch dei byte:

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python espone `preview_byte_patch`, `apply_byte_patch`, `revert_byte_patch`, `byte_patches`, `save_byte_patches`, `load_byte_patches`, `assemble` ed `export_byte_patches`.

## Plugin di processo esterni

**Plugin → Gestore plugin** importa un manifest di processo, modifica l’abilitazione salvata, ritenta l’attivazione, mostra le diagnostiche e disinstalla le registrazioni. Comandi e cronologia delle attività sono raggruppati per nome del plugin e ID stabile, e i provider girano fuori dalla GUI, quindi il loro runtime delle attività sopravvive alla chiusura del pannello delle attività. Vedere i [plugin di processo della GUI](gui-plugins.md), [NPH](plugin-host.md) e gli [esempi di SDK indipendente](process-plugin-sdk.md).

Vedere le [correzioni del frame di stack](../gui-stack-frame.md) e [array, allineamento e operandi enum](../gui-data-presentation.md).

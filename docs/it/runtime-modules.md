**Lingue**: [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← Indice della documentazione](README.md)

# Moduli binari espliciti e informazioni di debug

> Questa pagina riassume la [guida in inglese](../runtime-modules.md); i contratti completi, i limiti e tutte le operazioni restano lì.

`NeverDModules` gestisce un catalogo, indipendente dal formato, di file binari e di debug forniti dal chiamante, e i file di sistema e i moduli costruiti in privato usano la stessa interfaccia. La preparazione è immediata o differita, l’identità di debug è verificata in modo rigoroso, i mapping guest sono transazionali e le risorse possono essere riparate agli arresti CPU convalidati. L’SDK C, il binding Python e la CLI JSON Lines condividono un contesto di esecuzione persistente per `buffer` e `linux-kernel`. Gli adattatori per i driver Windows e per Ring3 rimangono separati.

## Dichiarare e preparare gli input

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

Lo [schema di configurazione](../../resources/modules/schema/modules.schema.json) regola questo file. Una directory di base assoluta esplicita risolve i percorsi relativi. La registrazione non accede ad alcun file, quindi i file possono essere forniti più tardi, e campi sconosciuti, ID duplicati, policy non valide e dichiarazioni eccessive falliscono prima che venga letto qualsiasi file.

`prepareEager()` prepara tutte le dichiarazioni immediate come un unico aggiornamento del catalogo e non ne pubblica nessuna se un input fallisce. Il `load` di un modulo sostituisce il valore predefinito, `eager`, e `lookupSymbol(id, name)` prepara il suo modulo su richiesta; nulla di tutto ciò mappa uno spazio di indirizzi guest né esegue un’inizializzazione. `reviseUnprepared(id, image, optionalDebug)` corregge una dichiarazione il cui input non ha mai pubblicato un’osservazione, `attachDebug` aggiunge informazioni di debug a un’osservazione esistente, e `moduleOptionsFromFile(path)` legge un file JSON limitato il cui `base_directory`, o in mancanza la sua directory padre, risolve i percorsi relativi.

## SDK C e CLI dei moduli

Includere [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h). `neverd_module_set_t` è un’identità opaca a 64 bit locale al processo (zero non è valido e non viene mai riutilizzato) che non richiede una sessione del decompilatore né l’emulazione CPU. `neverd_module_set_create_v1` accetta una struttura versionata di dimensione esatta, `neverd_module_set_from_file` legge una configurazione con nome, e le altre operazioni (`add_json`, `revise_unprepared_json`, `prepare`, `prepare_eager`, `attach_debug_json`, `inspect_json`, `lookup_symbol_json`, `destroy`) hanno tutte il prefisso `neverd_module_set_`. Un errore restituisce zero o NULL con una diagnostica UTF-8 di proprietà del chiamante (al massimo 64 KiB), anche i risultati JSON appartengono al chiamante (al massimo 64 MiB), e `neverd_free_string` libera entrambi. Le operazioni concorrenti sullo stesso catalogo segnalano «occupato».

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

La CLI si limita a chiamare queste funzioni: `inspect` segnala le dichiarazioni senza preparare gli input, `validate` prepara gli input immediati e `lookup` prepara solo la sorgente interrogata. Il codice di uscita 0 indica successo o trovato, 1 una configurazione non valida o un’operazione fallita, e 2 una query riuscita senza corrispondenza; il JSON va su stdout e le diagnostiche su stderr.

## Identità e durata dei file

La preparazione legge byte sorgente limitati e conserva copie private di sola lettura, così analisi, letture differite dei simboli ed esecuzione futura condividono un unico snapshot. Sostituire i file del chiamante non modifica alcuna osservazione già preparata, e le copie vengono rimosse insieme all’ultima osservazione. `ModuleImage` espone i byte originali, il `BinaryImage` immutabile, le identità SHA-256 e il provider di debug, e non possiede alcun oggetto guest, processo, sessione, CPU o SO, mentre `ModuleInstance` fornisce i binding specifici dell’esecuzione. I chiamanti serializzano le operazioni; non viene eseguita alcuna libreria dell’host né scaricato alcun file.

## File di debug espliciti

`debug.kind` sceglie `pdb`, `dwarf` o `map`. Senza dichiarazione il modulo è solo immagine, e i percorsi di build e i file vicini non vengono mai cercati. Un file complementare dichiarato è autorevole e non ripiega mai su un altro formato: PDB usa il loader di identità PE/PDB condiviso, DWARF separato mantiene la fiducia nel file complementare, e MAP fornisce nomi senza dichiarazioni autenticate di ABI o di layout. `attachDebug(id, input)` pubblica una nuova osservazione che condivide lo snapshot binario, e un collegamento fallito non cambia nulla. `lookupSymbol()` restituisce un indirizzo di immagine originale e il tipo di simbolo, mai un indirizzo guest scelto implicitamente, e i nomi ambigui falliscono. I nomi dei simboli e la presenza di debug non autorizzano mai l’esecuzione nativa.

## Ispezione e limiti

`inspect()` e `moduleSetJSON()` non materializzano mai gli input differiti e riportano percorsi, policy di caricamento, stato di preparazione, dimensioni, hash, formato, base originale, identità CodeView e capacità del provider. `debug_loaded` significa che il provider è stato caricato, mentre `debug_identity_verified` attualmente si applica solo a un PDB corrispondente. I valori predefiniti sono 256 moduli, 256 MiB per immagine, 512 MiB per file di debug, 1 GiB di byte sorgente conservati e 1000000 osservazioni di simboli per query; `limits` può impostare limiti finiti fino ai tetti dello schema, e il JSON di configurazione è limitato a 2 MiB.

## Istanze dei moduli di esecuzione

`NeverDEmulationModules` fornisce `ModuleBindings`, `ModuleBinding`, `ModuleInstance` e il percorso condiviso delle richieste di risorse, senza dipendenze da Windows. Un binding indica una risorsa, un ID di istanza, un nome guest, un ambito, uno spazio di indirizzi e una base e un’estensione facoltative; dichiararlo non legge alcun file. `materialize(batch, builder)` prepara ogni osservazione e ogni piano di mapping prima di pubblicare insieme RAM, stato delle istanze ed export, e `adopt(batch, validator)` consente a un ambiente di fissare osservazioni su mapping che possiede già. Non esiste un loader di SO predefinito: il builder del chiamante gestisce rilocazione, import, privilegi e conoscenza dei dati di esecuzione. Un indirizzo di export ottenuto con `lookupSymbol(instance, name)` o `lookupExport` è solo metadato e non concede alcun permesso di lettura o di esecuzione.

## Richieste di risorse e pubblicazione

`requestModule`, `requestDependency` e `requestAddress` creano una richiesta in sospeso per ogni proprietario dei binding. Solo un intervallo dichiarato ma non mappato che copra l’accesso indica un ID di modulo, un indirizzo sconosciuto resta un `UnmappedCandidate` senza nome di file ipotizzato, e la memoria completamente mappata, errori di protezione inclusi, non viene mai riclassificata come modulo mancante. `supply(token, batch, builder)` verifica proprietario, versione e sequenza prima di qualsiasi I/O su file; una fornitura fallita conserva richiesta e stato, una riuscita consuma il token una sola volta, e le istanze mappate non vengono mai sostituite. `resolveModuleRequest` esegue un resolver una sola volta a un confine di arresto e non avvia mai l’esecuzione, non scarica file e non cerca nelle directory dell’host. `ModulePublicationPreparer` e `ModuleMappingFinalizer` consentono a un adattatore di preparare i metadati e collegare l’intero lotto, `ModuleExport::Forwarded` contrassegna una destinazione esterna risolta dall’ambiente, e `AddressSpace::prepareMappings` pubblica i diritti finali senza un mapping scrivibile temporaneo, mentre una preparazione fallita di sorgente, collegamento o patch non pubblica nulla.

## Arresti CPU di risorse convalidati

`BackendHooks::ResourcePause` è una policy di ammissione facoltativa e pura che non deve eseguire I/O su file, risolvere moduli né eseguire CPU. Solo un `ExecutionExitKind::ResourcePause` tipizzato, che arriva dopo, pubblica la convalida finale del backend, e `ResourcePause` registra l’errore, l’accesso, l’effettivo `ResumePC`, il tipo di ripartenza e la maschera completa dei permessi richiesti. L’adattatore software Unicorn x64 ammette i confini di fetch delle istruzioni, i caricamenti interi scalari MOV/MOVZX/MOVSX/MOVSXD e le iterazioni esatte di `REP MOVSB`, e le altre forme mantengono il comportamento esistente. Finché una pausa è in sospeso, le modifiche alla CPU e gli snapshot sono rifiutati, e `ExecutionSession::acknowledgeResourcePause()` conserva un PC di continuazione obbligatorio che l’esecuzione successiva deve usare. `ExecutionEnvironment::prepareExecution` completa i metadati dell’adattatore, `ExecutionEnvironment::prepareCPUEntry` aggiorna le proiezioni di SO della RAM confermata prima di ogni ingresso nella CPU, e `SessionModelHooks` aggiunge un confine di ammissione di SO separato con `Stop`, `Emulate` e `Defer`.

Su ARM64, Unicorn può riprendere il prelievo di un’istruzione a un indirizzo allineato o ripetere un singolo caricamento intero delle famiglie LDR e LDUR con allineamento naturale e senza aggiornare il registro di base.

## Policy temporale attraverso le pause

`ExecutionBudget::create()` mantiene la policy a scadenza assoluta, e `createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` conta il lavoro attivo cumulativo tramite ambiti `enterWork()`, così gli intervalli fermi non costano nulla. I crediti di istruzioni ed eventi persistono e non vengono mai ripristinati. Non è un limite rigido di orologio a muro per callback arbitrarie dell’host.

## API C di esecuzione persistente

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) fornisce 15 export di esecuzione indipendenti dalle sessioni di analisi. La struttura `neverd_execution_options_v1`, di dimensione esatta, contiene `struct_size`, un handle `module_set` valido e il `configuration_json` obbligatorio, e un’esecuzione conserva il proprio stato sorgente dopo che il chiamante ha distrutto quell’handle. La configurazione ha un `environment` esplicito e controlli `run` e `bindings` facoltativi. Il tipo `buffer` accetta byte di istruzioni e di dati forniti dal chiamante senza loader di SO. Con [`linux-kernel`](../linux-kernel.md) si possono eseguire funzioni del kernel e moduli. I tipi sconosciuti generano un errore.

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

Le regioni sono intervalli RAM non vuoti, allineati alla pagina e disgiunti, entro il limite di memoria; i loro `permissions` contengono lettere `r/w/x/u` uniche, e `bytes_hex` inizializza un prefisso limitato. La creazione mappa la RAM iniziale ma non esegue nulla. Raggiungere `stop_pc` produce la fase `stopped` quando è selezionata, e il piano facoltativo di chiamata finita richiede `stack_base`, `stack_size` e `return_pc`.

| Operazioni | Contratto |
|---|---|
| `create_v1`, `destroy` | Trattenere o rilasciare un carico di lavoro; le identità obsolete o di tipo errato falliscono |
| `run_json` | Portare l’esecuzione al suo prossimo evento; un guest fallito è un rapporto valido, mentre un errore dell’API restituisce NULL |
| `state_json`, `request_pause` | Possono essere chiamati durante un’esecuzione; la pausa è cooperativa |
| `resume` | Da Paused a Ready, senza esecuzione né ripristino della quota |
| `inspect_json`, `instances_json` | Snapshot da fermo di stato e istanze pubblicate |
| `declare_binding_json`, `supply_json` | Dichiarare un’istanza o fornire il token trattenuto |
| `invoke_json` | Installare una chiamata limitata con ABI esplicita |
| `read_memory`, `write_memory` | Buffer limitati del chiamante; le esecuzioni terminate rifiutano le scritture |
| `lookup_symbol_json` | Restituire l’indirizzo guest di un’istanza mappata; l’assenza di corrispondenza è comunque un successo |
| `command_json` | Convalidare una busta di comando e smistarla attraverso le stesse primitive |

Tutti i nomi delle operazioni hanno il prefisso `neverd_execution_`. Gli input sono presi in prestito durante la chiamata, e errori e risultati JSON sono stringhe di proprietà del chiamante rilasciate con `neverd_free_string`. Le altre operazioni concorrenti, compreso un destroy durante una chiamata, restituiscono «occupato», mentre `state_json` e `request_pause` saltano la protezione di occupato. Aggiungere una sorgente tramite l’API dei moduli non cambia alcuna istanza guest e non riprende alcuna CPU. Il mapper del buffer accetta solo immagini a indirizzo di link fisso, senza import, rilocazioni o richieste di rebase, e la policy di SO per rilocazioni, import e modelli appartiene ad adattatori registrati separatamente. Con l’emulazione CPU disattivata gli export restano collegabili e segnalano che l’esecuzione è disattivata (vedere le [istruzioni di build senza la funzionalità](../testing.md#runtime-module-resources-and-persistent-buffers)).

## CLI di esecuzione interattiva

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

La CLI emette un record `created` con il suo snapshot iniziale da fermo, poi legge un comando JSON per riga di stdin; `--modules` è facoltativo. Ogni comando richiede un `id` non vuoto e un `op`, e la risposta porta quell’ID, `schema_version: 1`, `ok: true` e un oggetto `result`. Gli ID servono solo a correlare le risposte e non sostituiscono mai il token della richiesta di risorsa. Un’operazione fallita emette `ok: false` e una stringa `error` e conserva il carico di lavoro. La CLI inoltra i byte originali a `neverd_execution_command_json`, così solo l’SDK gestisce ammissione e smistamento.

| `op` | Campi aggiuntivi |
|---|---|
| `state`, `pause`, `resume`, `run`, `inspect`, `instances`, `modules`, `quit` | Nessuno |
| `declare` | `binding`: un oggetto istanza di modulo |
| `supply` | `supply`: il `token` trattenuto e il lotto `bindings` |
| `invoke` | `invocation`: l’oggetto di chiamata finita descritto più avanti |
| `read` | `address`, `size` |
| `write` | `address`, `bytes_hex` |
| `lookup` | `instance_id`, `symbol` |
| `module_add`, `module_revise` | `module`: lo stesso input sorgente dell’API C dei moduli |
| `module_debug` | `module_id`, `debug`: il descrittore esplicito del file complementare |

Inviare ogni comando dipendente dopo aver ricevuto la risposta precedente:

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

Con la configurazione precedente, la funzione scalare Win64 grezza somma i suoi due argomenti e restituisce 42. A un evento `awaiting_resource`, aggiungere o correggere la sorgente, inviare `supply` con il token esatto dell’evento e binding espliciti, quindi inviare un altro `run`.

Un `run` viene eseguito su un worker affinché `state` e `pause` restino disponibili, il che significa che le risposte possono arrivare fuori ordine e vanno abbinate tramite ID. `quit` o EOF richiede una pausa cooperativa e rilascia entrambi gli handle, senza ripresa né nuovo tentativo impliciti. Il codice di uscita 0 indica una sessione di trasporto riuscita, quindi il risultato del guest va letto da `result.state`; gli errori di avvio o di I/O terminano con 1, e gli errori di comando recuperabili fanno terminare la sessione con 2 alla fine.

## Protocollo JSON di esecuzione condiviso

Il codec C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) in `NeverDEmulationWorkload` è il confine di protocollo comune dell’API C persistente e della CLI, e `executionRunOptionsFromJSON` decodifica solo le opzioni di controllo.

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

La policy temporale è `active_work` o `absolute_deadline`, e decodificarla non crea né reimposta alcun budget. `executionSupplyFromJSON` accetta esattamente `token` e `bindings`, con il token composto da `owner`, `version` e `sequence`. `guestInvocationFromJSON` richiede un punto di ingresso esplicito e un’ABI scalare, cioè `win64`, `linux_kernel_i386`, `linux_kernel_i386_cdecl` (tutti gli argomenti sullo stack), `sysv_amd64` o `aapcs64`: un `instance_id` vuoto seleziona un indirizzo guest assoluto, un valore non vuoto rende `entry` una RVA, e i puntatori a buffer usano `buffer` con un `offset` facoltativo. Tutti gli input sono al massimo di 2 MiB; campi sconosciuti o duplicati, numeri frazionari e overflow di uint64 falliscono esplicitamente, e i campi senza segno accettano interi JSON o stringhe decimali/`0x`. Gli encoder restituiscono `schema_version: 1` e scrivono ogni valore uint64 come stringa esadecimale.

Nel kernel i386 ogni indirizzo guest e ogni posizione degli argomenti occupano 32 bit. Usa `{"u64":"0x1234567800000001"}` per passare un intero a 64 bit e `"return_u64":true` nell’oggetto di chiamata per combinare le due parole del risultato. Il limite di 64 parole include anche il registro eventualmente saltato per collocare entrambe le parole sullo stack.

## Carico di lavoro persistente e ambiente

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) conserva una CPU, una `ExecutionSession`, il budget, la tabella delle istanze dei moduli e un [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h). L’ambiente possiede gli oggetti di SO canonici e lo stato di fase, e solo l’oggetto di esecuzione esegue la CPU, quindi un ambiente non deve sostituire hook, avviare un altro ciclo CPU né riconoscere gli arresti di risorse. L’oggetto di esecuzione convalida alla creazione l’inventario delle fasi e i `PauseStages` del chiamante, e uno `StageBoundary` mette in pausa solo se selezionato. Il ciclo di vita sincrono è:

- `create` inizializza l’ambiente una volta e restituisce `Ready`.
- `run` richiede `Ready` e restituisce un evento `Paused`, `AwaitingResource`, `Completed` o `Failed`.
- `resume` fa passare `Paused` a `Ready`.
- `supply(token, bindings)` o un `resolve` riuscito fa passare `AwaitingResource` a `Ready` senza eseguire istruzioni guest.
- `Completed` e `Failed` rifiutano ripresa, fornitura e modifica della memoria guest.

Una preparazione di file fallita conserva l’azione in sospeso e la richiesta, così correggere l’input non ripete lavoro già completato. Una riparazione riuscita riconosce l’arresto e riprende da `ResumePC`, un input o un token non validi conservano la richiesta per un nuovo tentativo, e i fallimenti irrecuperabili e i budget esauriti terminano l’esecuzione. `state` e `requestPause` sono thread-safe, e ogni altra chiamata richiede la serializzazione da parte del chiamante.

## Chiamate guest finite in una fase scelta

`ExecutionRun::invoke(GuestInvocationRequest)` avvia una chiamata mentre si è in pausa in una fase scelta e restituisce `Ready` senza eseguire istruzioni; `run`, la fornitura di risorse, la pausa dell’utente e `resume` la fanno poi avanzare. La richiesta indica una `IntegerCallingConvention` esplicita, una `Entry` guest assoluta o una `InstanceID` più una RVA, argomenti scalari, buffer limitati e limiti finiti, e non viene ipotizzato alcun indirizzo di file né ABI. `planInvocation` dell’ambiente fornisce uno stack RAM privato, già mappato, e un confine di ritorno eseguibile, `beginInvocation` entra in un frame annidato e, al ritorno riservato, `finishInvocation` ripristina la proprietà. L’oggetto di esecuzione restituisce quindi `Paused` con `InvocationComplete` e un `GuestInvocationResult` che contiene il ritorno scalare, i buffer e la contabilità. Un errore dopo l’installazione, un ritorno sbilanciato, un limite esaurito o un errore terminale del guest terminano il carico di lavoro invece di ripristinare uno snapshot CPU più vecchio.

## Verifica

Compilare con `NEVERD_ENABLE_CPU_EMULATION=ON` e `NEVERD_ENABLE_DRIVER_EMULATION=OFF` per esercitare il confine CPU indipendente. `NeverDModuleTests` e `NeverDModuleCAPITests` coprono le risorse di file e il confine C puro, `NeverDExecutionRunTests`, `NeverDExecutionRunJSONTests` e `NeverDExecutionCAPITests` coprono ripresa, chiamate finite e ammissione JSON rigorosa, e `NeverDExecutionCAPIDisabledTests` e `NeverDExecutionSDKDisabledTests` coprono le build disattivate. Questi controlli non stabiliscono un ambiente di SO né un runtime Ring3.

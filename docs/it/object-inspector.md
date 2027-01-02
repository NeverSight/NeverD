**Lingue**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Indice della documentazione](README.md)

# Ispettore oggetti

> La guida descrive l’ispezione e la modifica controllata. Consulta la [guida in inglese](../object-inspector.md) per la matrice completa, le specifiche di riferimento e i dati delle misurazioni.

L’ispettore oggetti legge la struttura memorizzata di un artefatto locale prima dell’analisi del programma. La CLI, l’API C versione 1 e l’ambiente Qt condividono interrogazioni, identificatori di campo, coordinate, diagnostica e regole di convalida. (`neverd_object_inspector_json_v1`)

## Prove di versione Unreal Engine

Aprire un asset o `Build.version` in **Ispettore oggetti → Intestazioni**. Per un modulo Windows, scegliere **Informazioni sulla versione**. Le stesse righe sono disponibili nella CLI e tramite l’API C dell’ispettore oggetti.

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` identifica una corrispondenza esatta di file SHA-256 nel [database delle impronte](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json). I controlli UE1 e UE2 sono contrassegnati come `out_of_scope`. La corrispondenza di un file non identifica mai gli altri file nella sua directory.
- `summary.unreal_serialization` elenca le serie candidate per un prefisso di versione del pacchetto little-endian. Un valore condiviso da più rilasci o contestato dalle tabelle sorgente resta ambiguo. Un tag da solo non può stabilire l’identità UDK. Questo lettore non convalida il resto dell’asset.
- `summary.unreal_build` registra una dichiarazione di manifesto, incluso JSON compatto che inizia con una chiave di oggetto. Un elenco modifiche pari a zero appare come null. `summary.unreal_module` nella pagina versione PE confronta la versione file fissa con il ramo di rilascio in una sola risorsa di versione. Un disaccordo è un conflitto. Le sole stringhe numeriche di prodotto non possono identificare Unreal.

- Le righe di importazione PE possono portare `evidence.unreal_symbol`, e quelle di esportazione `evidence.unreal_symbols`, quando un nome decorato inizia con un prefisso di classe o nome MSVC catalogato nella tabella dei simboli Unreal. Una corrispondenza `import_prefix` prova solo che questo modulo fa riferimento al simbolo tramite la propria tabella di importazione. Una corrispondenza `export_prefix` prova solo che il modulo pubblica quel nome. Nessuno dei due risultati individua un’implementazione in un binario stripped, sceglie un ABI o crea un modello di codice macchina.

Inizializzare il sottomodulo `signatures` fissato prima di configurare CMake per incorporarne le tabelle nell’ispettore. Riconfigurare dopo aver inizializzato un sottomodulo mancante. Senza di esse, i rapporti di pacchetto e manifesto mostrano `unreal_database: false` e conservano i campi memorizzati senza inferire una serie. Questi risultati in sola lettura non scelgono mai un ABI e non applicano nomi di funzione.

## Ispezionare un artefatto

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

Il riepilogo elenca le tabelle disponibili. Usa `--section` o `--segment` per limitare la struttura, `--range=KIND:START:SIZE` per cercare intervalli di memorizzazione o di destinazione e `--bytes=START:SIZE` per leggere un intervallo fisico limitato. In JSON le coordinate sono stringhe esadecimali a precisione intera.

Seleziona **Visualizza → Strumenti di revisione → Ispettore oggetti**. Quando ripristini la disposizione, l’ispettore mostra il programma principale o lo script aperto nell’ambiente di lavoro. La vista si aggiorna quando cambi file e si svuota alla chiusura del progetto. Finché il progetto è aperto non puoi scegliere un altro file o un’altra cartella per il solo ispettore. Quando riapri la scheda nascosta, ritrovi la tabella e i filtri. Il ripristino della disposizione non apre automaticamente i file recenti.

Se non ci sono progetti aperti, trascina sulla scheda un singolo file oggetto o una cartella. Puoi anche scegliere **Ispeziona file oggetto…** o **Ispeziona cartella di artefatti…** dalla palette dei comandi. La scheda non contiene pulsanti per scegliere file o cartelle.

Filtra le tabelle, inserisci un filtro per i campi e premi Invio, oppure fai clic sull’intestazione di una colonna per ordinare. A parità di nome, senza distinzione tra maiuscole e minuscole, o di valore numerico, le righe seguono l’ordine lessicografico crescente degli identificatori di campo anche quando l’ordinamento principale è decrescente. **Byte del campo (hex)** mostra la codifica del campo e **Byte di destinazione (hex)** i dati referenziati. La vista **Disassemblato** richiede una posizione di istruzione associata in modo univoco all’input aperto nell’ambiente.

Per le cartelle normali la scheda elenca solo il livello corrente. Filtra per nome e fai doppio clic o premi Invio per aprire una voce. **Torna alla cartella** ripristina l’elenco filtrato. I pacchetti di applicazioni (`.app`) si aprono ancora come un unico artefatto.

**Trova campo modificabile** controlla la pagina corrente e la prima di ogni tabella visibile. Altri campi possono trovarsi nelle pagine successive.

Fai clic con il pulsante destro sulla riga desiderata e scegli **Modifica valore** per intervenire direttamente nella tabella. Puoi anche fare doppio clic sulla riga o selezionarla e premere F2 o Invio. Per i testi a lunghezza fissa mantieni lo stesso numero di caratteri ASCII stampabili. Con **Modifica in esadecimale**, due cifre rappresentano un byte e il numero totale di byte deve restare invariato. Premi Invio per confermare o Esc per annullare. Puoi annullare e ripetere le modifiche o scegliere **Ripristina valore originale** dal menu contestuale.

Ogni voce di 8 byte della directory dei dati PE contiene due valori di 4 byte: la RVA (un offset nel file per la tabella dei certificati) e la dimensione in byte. Ad esempio, `00 50 00 00 b0 01 00 00` indica la RVA `0x5000` e una dimensione di `0x1b0` (432 byte). Fai doppio clic sull’indirizzo o sulla dimensione per modificare solo quel valore. Per modificare l’intera voce, fai clic con il pulsante destro su una riga modificabile e scegli **Modifica tutti gli 8 byte**. Fino all’apertura della copia, gli intervalli di destinazione si riferiscono al file originale.

Nei dettagli del campo, `−` indica i byte originali e `+` quelli modificati. Puoi selezionare ciascun valore senza il segno. **Salva con nome…** salva una copia verificata in un nuovo file senza sovrascrivere l’originale. Anche se la scheda è nascosta, all’uscita compare un avviso se ci sono modifiche non salvate.

Puoi filtrare l’albero per nome visualizzato, nome inglese o ID della tabella. Nei file Mach-O, «Librerie dinamiche», `Dynamic Libraries` e `dylibs` portano alla stessa tabella.

Quando applichi un filtro ai campi, l’ispettore cancella le righe e i dettagli precedenti. Se applichi un altro filtro durante la ricerca, vedrai solo i risultati dell’ultimo filtro. Il riquadro dei dettagli mostra il primo campo corrispondente e rimane vuoto se non ci sono corrispondenze.

| Posizione | Significato |
| --- | --- |
| File | Byte fisici dell’input o di un membro con nome e memorizzazione separata |
| Sezione di architettura, membro | Offset relativo all’elemento selezionato nel contenitore |
| Decodificato | Offset nel membro decodificato o nella rappresentazione sorgente |
| RVA, VA, VM | Indirizzo relativo a PE, virtuale o virtuale specifico del profilo |
| PC | Coordinata dell’istruzione nell’area di bytecode selezionata |

Un intervallo ELF azzerato ha una posizione virtuale. La codifica della voce della directory dei certificati PE e i dati del certificato hanno intervalli fisici distinti. Un membro compresso ha un intervallo di memorizzazione fisico e i suoi campi possono avere offset decodificati. Lo stesso offset in due slice Mach-O corrisponde a posizioni fisiche diverse.

## Piani di modifica ed esportazione da riga di comando

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Un piano versione 1 associa l’hash SHA-256 dell’originale, il profilo e, se presenti, la slice, il contratto EVM e l’hard fork. Un’operazione con larghezza invariata contiene `field` e le stringhe esadecimali `old_bytes` e `new_bytes`. `mapped_bytes` specifica `va` e usa i controlli di associazione e rilocazione dell’overlay di byte esistente.

La CLI e il processo di lavoro usano ancora il protocollo dei piani di modifica. Nell’ambiente di lavoro modifichi direttamente i campi, senza una fase di preparazione né comandi per importare, esportare o visualizzare in anteprima i piani. L’esportatore rilegge l’output temporaneo e conserva il file originale. `changes` elenca le differenze precise, anche un checksum PE diverso da zero ricalcolato. Un piano vuoto che preserva i byte copia anche riempimento e dati in coda.

Nei file PE non firmati che consentono la modifica, `MajorImageVersion` e `MinorImageVersion` dell’intestazione facoltativa accettano numeri interi da 0 a 65535. Nelle risorse di versione supportate puoi modificare i campi fissi `FileVersion` e `ProductVersion` nel formato `a.b.c.d`. Per ogni componente vale lo stesso intervallo. I campi di testo con lo stesso nome restano invariati.

I campi con `copy_edit` si modificano a larghezza costante. Inserisci i numeri in decimale o con il prefisso 0x. Si mantiene l’ordine dei byte. Per un PE con tabella dei certificati occorre confermare ogni salvataggio perché la firma della copia potrebbe non essere più valida. L’originale e i dati del certificato non cambiano. **Confronta con originale** apre le coppie supportate.

Le modifiche native strutturate riguardano metadati PE e Mach-O non firmati e qualificati, sezioni di metadati COFF rimovibili dal linker e note ELF non allocate. Per una nota SBF v0 l’esportazione confronta l’immagine VM precedente, l’ingresso, le funzioni e le rilocazioni. Le annotazioni locali EVM ammesse conservano il bytecode di creazione e di esecuzione e lo stato dell’impegno crittografico.

Un GGUF autonomo sceglie esplicitamente `gguf_reconstruction` con `keep`, `remove` o `replace`. Il rapporto di layout mostra vecchi e nuovi offset, riempimento e intervalli senza riferimenti. L’esportazione verifica i metadati e gli hash dei payload dei tensori. L’elenco ordinario legge i metadati. JavaScript riusa la verifica della riscrittura offline ed esporta in una nuova directory.

## Supporto e limiti

`neverd objdump --capabilities` indica ispezione, estrazione, anteprima e scrittura per famiglia di input, contenitore, profilo, architettura e tipo di file. Il profilo determina la portata delle modifiche strutturate. I GGUF divisi e SBF v1–v4 sono di sola lettura per queste modifiche.

L’input raw richiede una mappatura esplicita. Seleziona un membro incorporato univoco di un archivio. Gli archivi thin elencano i riferimenti esterni. È possibile esaminare un DEX di un APK e un Mach-O da una `.app` o da un IPA ammesso. I pacchetti Web richiedono il profilo esatto del produttore e una nuova directory per gli export qualificati. Le tabelle di unwinding e debug, l’export autonomo dalla cache dyld, i contenitori esterni di firmware e il riassetto delle sezioni native hanno voci distinte.

[Matrice della versione](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## Qualifica

La qualifica Release usa il vero processo di lavoro Qt e verifica coordinate, export transazionale e regressioni dei caricatori. Su macOS ARM64 sono riusciti 125 test. Diciotto piani sono stati riprodotti in entrambe le direzioni fra Qt e CLI e riletti con lettori indipendenti. Restano da verificare le esecuzioni native su Windows, Linux e macOS Intel.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## Misurare il tempo di risposta

Il corpus fisso contiene PE, ELF e Mach-O, ciascuno con 24.000 simboli. Qt offscreen misura tramite il processo reale la prima tabella, la latenza del filtro a regime e il picco di RSS. I comandi seguenti riproducono la misura. Gli hash degli input e i risultati storici sono nella base di riferimento inglese. [Riferimento per i tempi di risposta](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```

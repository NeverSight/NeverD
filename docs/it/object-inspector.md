**Lingue**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Indice della documentazione](README.md)

# Ispettore oggetti

> La guida descrive l’ispezione e la modifica controllata. Consulta la [guida in inglese](../object-inspector.md) per la matrice completa, le specifiche di riferimento e i dati delle misurazioni.

L’ispettore oggetti legge la struttura memorizzata di un artefatto locale prima dell’analisi del programma. La CLI, l’API C versione 1 e l’ambiente Qt condividono interrogazioni, identificatori di campo, coordinate, diagnostica e piani di modifica. (`neverd_object_inspector_json_v1`)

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

Seleziona **File → Ispeziona file oggetto…** o **Visualizza → Apri sottoviste → Ispettore oggetti**. Filtra le tabelle, inserisci un filtro per i campi e premi Invio, oppure fai clic sull’intestazione di una colonna per ordinare. A parità di nome, senza distinzione tra maiuscole e minuscole, o di valore numerico, le righe seguono l’ordine lessicografico crescente degli identificatori di campo anche quando l’ordinamento principale è decrescente. **Byte del campo (hex)** mostra la codifica del campo e **Byte di destinazione (hex)** i dati referenziati. La vista **Disassemblato** richiede una posizione di istruzione associata in modo univoco all’input aperto nell’ambiente.

Quando applichi un filtro ai campi, l’ispettore cancella le righe e i dettagli precedenti. Se applichi un altro filtro durante la ricerca, vedrai solo i risultati dell’ultimo filtro. Il riquadro dei dettagli mostra il primo campo corrispondente e rimane vuoto se non ci sono corrispondenze.

| Posizione | Significato |
| --- | --- |
| File | Byte fisici dell’input o di un membro con nome e memorizzazione separata |
| Sezione di architettura, membro | Offset relativo all’elemento selezionato nel contenitore |
| Decodificato | Offset nel membro decodificato o nella rappresentazione sorgente |
| RVA, VA, VM | Indirizzo relativo a PE, virtuale o virtuale specifico del profilo |
| PC | Coordinata dell’istruzione nell’area di bytecode selezionata |

Un intervallo ELF azzerato ha una posizione virtuale. La codifica della voce della directory dei certificati PE e i dati del certificato hanno intervalli fisici distinti. Un membro compresso ha un intervallo di memorizzazione fisico e i suoi campi possono avere offset decodificati. Lo stesso offset in due slice Mach-O corrisponde a posizioni fisiche diverse.

## Piani di modifica ed esportazione

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Un piano versione 1 associa l’hash SHA-256 dell’originale, il profilo e, se presenti, la slice, il contratto EVM e l’hard fork. Un’operazione con larghezza invariata contiene `field` e le stringhe esadecimali `old_bytes` e `new_bytes`. `mapped_bytes` specifica `va` e usa i controlli di associazione e rilocazione dell’overlay di byte esistente.

Prepara un campo ammesso in Qt e usa Annulla o Ripristina per cambiare le operazioni preparate. Dopo aver importato un piano, aggiorna l’anteprima prima di esportare in un nuovo percorso. L’esportatore rilegge l’output temporaneo e conserva il file originale. `changes` elenca le differenze precise, anche un checksum PE diverso da zero ricalcolato. Un piano vuoto che preserva i byte copia anche riempimento e dati in coda.

Le modifiche native strutturate riguardano metadati PE e Mach-O non firmati e qualificati, sezioni di metadati COFF rimovibili dal linker e note ELF non allocate. Per una nota SBF v0 l’esportazione confronta l’immagine VM precedente, l’ingresso, le funzioni e le rilocazioni. Le annotazioni locali EVM ammesse conservano il bytecode di creazione e di esecuzione e lo stato dell’impegno crittografico.

Un GGUF autonomo sceglie esplicitamente `gguf_reconstruction` con `keep`, `remove` o `replace`. Il rapporto di layout mostra vecchi e nuovi offset, riempimento e intervalli senza riferimenti. L’esportazione verifica i metadati e gli hash dei payload dei tensori. L’elenco ordinario legge i metadati. JavaScript riusa la verifica della riscrittura offline ed esporta in una nuova directory.

## Supporto e limiti

`neverd objdump --capabilities` indica ispezione, estrazione, anteprima e scrittura per famiglia di input, contenitore, profilo, architettura e tipo di file. Il profilo determina la portata delle modifiche strutturate. Gli artefatti nativi firmati, i GGUF divisi e SBF v1–v4 sono di sola lettura per queste modifiche.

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

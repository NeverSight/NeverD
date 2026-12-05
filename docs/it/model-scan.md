**Lingue**: [English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](../ko/model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](../de/model-scan.md) | [Español](../es/model-scan.md) | [Italiano](model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← Indice della documentazione](README.md)

# Scansione di sicurezza offline dei modelli

> Questa pagina riassume la [guida in inglese](../model-scan.md). Mantiene i comandi, i campi del report, i codici di uscita, i limiti principali e la ricostruzione GGUF verificata; i dettagli per formato e le misurazioni restano nella guida in inglese.

`neverd scan --gguf` esamina un file GGUF locale o un pacchetto di modello locale. Apre i file regolari in sola lettura e riporta le evidenze come JSON `neverd.model-scan.v1`. Il normale `neverd scan` seleziona l’analisi nativa della sicurezza della memoria, perciò l’ispezione di un modello richiede questo interruttore esplicito.

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

Un file può avere qualsiasi nome se i suoi byte contengono un’intestazione GGUF. Una directory di pacchetto seleziona i propri membri del modello e i file associati riconosciuti; una directory che contiene solo sottodirectory di modelli seleziona ogni pacchetto immediato in ordine alfabetico. Le parti GGUF numerate vengono raggruppate e verificate rispetto alle proprie dichiarazioni di suddivisione. Selezionando un frammento Safetensors si legge quel file con i suoi file associati; per convalidare la mappatura completa dei frammenti, seleziona l’indice o la directory. La destinazione di `-o` deve essere un nuovo file; l’output standard è il valore predefinito.

Nell’ambiente desktop apri **Opzioni → Analisi → Analisi di sicurezza del modello**, seleziona un file o una cartella e scegli **Analizza**. Selezionando una riga di evidenza si mostra il relativo JSON. Il campo facoltativo della baseline, la paginazione, l’annullamento e l’esportazione del report usano la stessa operazione del worker e la stessa API C della CLI. Il campo JSON avanzato accetta le stesse opzioni di `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'`, e gli interruttori espliciti della CLI prevalgono sulle opzioni incorporate.

## Leggere il report

I percorsi relativi al pacchetto usano UTF-8 e il separatore `/` su ogni host. Un tensore supportato da un file ONNX esterno usa lo stesso percorso della sua voce in `members`.

| Campo o vista | Evidenze |
| --- | --- |
| `artifacts` | Identità della sorgente, formato, dimensione del file e dettagli della directory specifici del formato; per GGUF includono ordine dei byte, versione e allineamento, per Safetensors l’hash dell’intestazione. |
| `metadata`, `templates` | Metadati GGUF tipizzati con coordinate nel file e digest di ogni valore, più sorgente, variante e lunghezza del template e hash del suo testo decodificato. I corpi dei template e le stringhe arbitrarie sono oscurati. |
| `tensors` | Artefatto relativo al pacchetto, nome esatto del tensore, dimensioni dichiarate, numero di elementi, tipo di storage, offset assoluto in byte e lunghezza di storage. Una lunghezza null indica un intervallo non verificato. |
| `declared_architectures`, `named_layer_tensor_counts` | Una dichiarazione del generatore e un raggruppamento dedotto dai componenti numerati dei nomi dei tensori. |
| `graphs` | Ambiti espliciti di grafi e funzioni ONNX, operatori, nomi dei valori di ingresso e uscita, porte e coordinate degli initializer. |
| `findings`, `coverage_gaps` | Regola, categoria, sorgente, evidenza, confidenza e contesto di revisione. I motivi delle lacune di copertura includono membri malformati, storage non supportato, un percorso che esce dalla radice e budget esaurito. |
| `file_bytes`, `bytes_read`, `tensor_payload_bytes_read` | Somma delle dimensioni dei membri aperti del pacchetto, byte restituiti al lettore e byte letti dai pesi. |
| `comparison` | Contatori e risultati per tensore per una baseline locale scelta esplicitamente, byte confrontati e saltati, e limiti di compatibilità o di budget. |

Il codice di uscita **0** indica che l’ispezione richiesta si è conclusa senza rilevamenti da rivedere; **2**, che si è conclusa con un rilevamento da rivedere; **1** copre copertura parziale, annullamento, confronti con la baseline incompatibili o incompleti ed errori di input o di comando. Valuta insieme stato, rilevamenti e copertura: un report statico non prevede il comportamento del modello né eventuali backdoor apprese.

`--model-text` produce un elenco per il terminale. Cerca tensori e operatori con `{"search":"attention"}`, scegli un grafo con `graph_scope` e sfoglia con `graph_offset` (l’elenco dei grafi) e `offset` (i nodi e i tensori corrispondenti). L’esportazione scrive il JSON serializzato dal backend e conserva gli offset a 64 bit.

## Controlli e limiti

- **GGUF** copre la v2 little-endian e la v3 little- o big-endian. Il lettore convalida metadati tipizzati, array annidati, unicità dei nomi, allineamento, dimensioni dei tensori, lunghezze di storage e intervalli sovrapposti o troncati, e riporta padding e dati finali con coordinate separate. Il budget predefinito dei byte non referenziati è di 4 MiB per richiesta; `--gap-bytes` lo regola.
- **L’ispezione facoltativa della quantizzazione** legge blocchi Q4_0 e Q8_0 completi dagli intervalli verificati fino a `--scale-bytes` e registra i codici quantizzati che variano con scala zero. Il budget predefinito è zero.
- **I template associati** comprendono `chat_template.jinja`, `chat_template.json` e `tokenizer_config.json`. È una revisione sintattica delimitata; lo scanner non invoca mai un renderer né un runtime di modelli.
- **Safetensors** convalida i limiti dell’intestazione, le chiavi duplicate, le forme, le dimensioni dei dtype, la copertura contigua e la mappatura dei frammenti, e segnala le configurazioni che dichiarano loader personalizzati o richiedono codice remoto. Riferimenti e nomi di file sono trattati come dati.
- **ONNX** legge i campi protobuf di grafi, nodi, porte, initializer e funzioni e salta i pesi delimitati dalla lunghezza. Con `--onnx-external-data` il lettore convalida ogni file locale, l’offset, la lunghezza e la forma impacchettata prima di rendere disponibile l’intervallo; il solo inventario non legge nemmeno un byte di pesi esterni.
- **Il confronto con la baseline** abbina per impostazione predefinita i nomi dei tensori esatti e accetta una mappatura uno a uno dell’analista legata a entrambi gli snapshot. I tensori in virgola mobile riportano il numero di coppie finite e la massima differenza assoluta finita; i tensori quantizzati sono confrontati sui byte serializzati. Ogni byte di ciascun lato viene conteggiato una sola volta nel budget dei pesi predefinito di 64 MiB, e i tensori interi che non ci stanno vengono saltati.
- **La contabilità delle risorse** comprende un budget di metadati di 64 MiB per richiesta, 16 MiB per l’intestazione JSON, 1 MiB per un template, un limite di profondità di 64 e 4 MiB per il report serializzato. La dimensione di pagina predefinita è 32 e il massimo 512; `--model-offset` e `--model-limit` paginano le viste di tensori, metadati GGUF e nodi ONNX.

Per rivedere un tensore rinominato, sostituisci i due valori correnti di `snapshot_id` nelle opzioni seguenti.

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

Un checkpoint ZIP viene prima convalidato e solo i membri pickle ammessi vengono decodificati, con controlli su dimensione, lavoro, rapporto di espansione e CRC. Le istruzioni pickle, i riferimenti globali e i riferimenti a buffer esterni portano coordinate di opcode e di byte. La vista delle dipendenze registra i riferimenti ai loader, i riferimenti remoti e i requisiti dichiarati; una firma senza esito di verifica è etichettata `present-unverified`.

## Ricostruzione GGUF verificata

Seleziona un file GGUF autonomo e scegli **Ricostruisci GGUF…**, oppure passa `--rebuild-gguf=NEWFILE` insieme a `--gguf`. Il campo JSON obbligatorio `template_policy` è `keep`, `remove` o `replace`. Rimozione e sostituzione agiscono per impostazione predefinita sul campo incorporato esistente `tokenizer.chat_template`; `template_key` permette di scegliere una variante con nome, e la sostituzione usa esattamente il testo UTF-8 `template_text` fornito dal chiamante.

La ricostruzione trasmette in streaming ogni tensore compreso in intervalli controllati e allineati, scarta lo storage non referenziato già verificato e scrive padding di zeri. Una seconda analisi controlla metadati, nomi dei tensori, dimensioni, tipi, offset e il digest di ogni payload. La pubblicazione richiede un nuovo percorso su un file system che supporti gli hard link, e input e output hanno ciascuno un limite di 64 GiB. Input suddivisi, storage non supportato, mutazione, annullamento, verifica fallita o un audit troppo grande impediscono la pubblicazione.

I punti di ingresso C sono `neverd_model_scan_json_v1` e `neverd_model_rebuild_gguf_json_v1`; entrambi restituiscono un report UTF-8 di proprietà del chiamante, da rilasciare con `neverd_free_string`. Le operazioni del worker sono `model_scan` e `model_rebuild_gguf`.

I contratti dei formati sono mantenuti nella [specifica GGUF](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md), nelle [definizioni di storage di GGML](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py), nella [specifica Safetensors](https://github.com/safetensors/safetensors) e nello [schema wire di ONNX](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3).

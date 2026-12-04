**Lingue**: [English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](../de/web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← Indice della documentazione](README.md)

# Riscritture primitive JavaScript reversibili

> Questa pagina riassume la [guida in inglese](../web-source-rewrite-profile.md); la semantica di errore dello scrittore e i dettagli più fini della validazione restano lì.

`javascript-primitive-rewrite-v1` applica un passaggio scelto esplicitamente a un sorgente acquisito e immutabile. Il frontend dei sorgenti in C++, l’analisi delle associazioni, il valutatore di primitive e l’analisi degli effetti prendono tutte le decisioni di ammissione; nessun input viene eseguito e non si usa alcun runtime o strumento JavaScript esterno.

Il profilo verifica sostituzioni primitive locali. Non stabilisce l’equivalenza dell’intero programma, non preserva `Function.prototype.toString()` né altre osservazioni del sorgente, non recupera i nomi originali e non certifica che i file trasformati siano eseguibili. Gli originali acquisiti restano invariati; le viste strutturali del sorgente e il recupero leggibile sono operazioni distinte.

## Passaggi e precondizioni

| Passaggio scelto | Risultato ammissibile | Sintassi candidata |
| --- | --- | --- |
| `string_recovery` | Stringa primitiva esatta | Espressione unaria, binaria o template literal senza tag |
| `constant_folding` | Altra primitiva supportata | Espressione unaria, binaria o template literal senza tag |

L’originale deve poter essere analizzato con l’obiettivo `script`, `module` o `commonjs` scelto esplicitamente e mantenere un inventario dei lessemi completo e limitato. Un possibile `eval` diretto o un ambiente a oggetto `with` rifiuta l’intero passaggio. Valori sconosciuti, coercizioni di oggetti, chiamate, getter, possibili eccezioni, effetti e dichiarazioni contenute non autorizzano mai una sostituzione. I template con tag sono esclusi, un commento nell’intervallo di un candidato fa rifiutare quella sostituzione e tutti gli altri byte restano esatti.

Le espressioni ammissibili più esterne vengono scelte per prime e i loro discendenti registrati come `covered`; un’espressione rifiutata può comunque contenere figli ammissibili in modo indipendente, e il tipo di valore di un altro passaggio è `not_selected`. Le sostituzioni sono espressioni chiuse tra parentesi, con escape esatto delle unità di codice UTF-16; lo zero negativo resta distinguibile, e NaN e infiniti sono scritti come aritmetica senza ricerche globali.

L’intero candidato viene analizzato di nuovo. Fuori dai sottoalberi scelti, tipi di nodo, flag strict, attributi e campi figli devono coincidere con l’originale, e ogni sostituzione deve valutare alla stessa primitiva secondo SameValue. Questo intercetta anche le variazioni dovute all’inserimento automatico del punto e virgola: `foo()\n1+2;` non può diventare `foo()\n(3);` solo perché entrambi i testi vengono analizzati. Qualsiasi discrepanza fa rifiutare l’intero risultato, e l’applicazione esatta dell’inversa deve riprodurre lo SHA-256 dell’originale prima che un candidato venga mantenuto.

Limiti: 1 MiB per originale, candidato e inversa, 4096 record candidati, 8000000 passi di pianificazione, applicazione e validazione e due risultati in cache per sessione. Un errore di budget non pubblica né byte candidati né un elenco parziale di patch.

## Metadati ed esportazione locale

`source_rewrite_analyze` riceve un ID sorgente e un passaggio esplicito. `source_rewrite_records` pagina al massimo 512 record accettati, rifiutati, coperti o non selezionati, con identità, motivi fissi, intervalli, hash dell’intero sorgente e qualificazioni di verifica. I byte di sostituzione e gli hash per patch restano privati, e una ricevuta è evidenza di valutazione locale, non una firma che autentichi un produttore.

`source_rewrite_export` è un’operazione separata dell’API C locale. Richiede l’`export_receipt` esatto dell’analisi, che vincola l’ID sorgente, l’obiettivo di analisi, il passaggio, le identità, gli hash dell’intero sorgente e la revisione della sessione, ed è omessa da MCP e dal trasporto condiviso del worker. Lo scrittore crea una nuova directory privata con tre file fissi:

- `original.js`: i byte originali esatti, ricostruiti e verificati tramite hash dall’annullamento.
- `candidate.js`: il candidato derivato verificato.
- `receipt.json`: metadati, qualificazioni e gli intervalli di byte dell’inversa.

Le scritture sono esclusive, non seguono i link e sono limitate, con rilettura dell’hash; una transazione fallita rimuove solo i file che ha creato. Lo scrittore di Windows è qualificato su Windows Server 2025 x64; vedere il [contratto di prodotto Windows](../web-windows-product.md).

La CLI stampa prima i metadati dell’analisi e la relativa ricevuta:

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

Il percorso Bun usa l’estrattore di NeverD e i byte decodificati immutabili del modulo; le direttive source map esistenti restano evidenza conservata byte per byte e non viene generata alcuna mappa per il candidato.

## Profili correlati

Il [profilo di ridenominazione lessicale](../web-scope-rename-profile.md) aggiunge `scope_renaming` lasciando invariati questi due passaggi e le loro ricevute, e il [profilo dei rami booleani](../web-boolean-branches-profile.md) seleziona operandi booleani dimostrati. Le trasformazioni di istruzioni e la deoffuscazione più ampia del flusso di controllo restano fuori da questi profili; l’[audit di accettazione dell’epic](../web-epic-acceptance.md) registra l’attuale copertura dei criteri.

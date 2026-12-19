**Lingue**: [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← Indice della documentazione](README.md)

# Aggiungere codice o dati all’immagine di analisi attiva

> Questa pagina riassume la [guida in inglese](../analysis-sections.md). Conserva il modello, il flusso nell’ambiente di lavoro, l’ABI C con il suo esempio, i limiti, le operazioni del worker, la CLI e i comandi di verifica; il resoconto della regressione del listing e i dettagli più fini su cache e persistenza restano nella guida in inglese.

Le sezioni di analisi mappano byte forniti dal chiamante in un’immagine nativa caricata. Riutilizzano segmenti, sezioni e simboli di `BinaryImage`, poi il decoder esistente, l’analisi delle funzioni e la pipeline LowIR → MedIR → HighIR → HighC, quindi gli import, i simboli e le globali originali restano nella stessa immagine. Non intervengono né una conversione in LLVM IR né un nuovo decompilatore.

È un’operazione sul database di analisi: non riscrive le intestazioni PE/ELF/Mach-O, non modifica le funzioni originali, non rialloca il codice macchina fornito e non esporta un binario modificato eseguibile. Il produttore deve codificare i propri byte per l’indirizzo virtuale richiesto, compresi i riferimenti relativi al PC; `source_address` registra una provenienza dichiarata, non l’equivalenza con la funzione sorgente.

## Ambiente di lavoro

Aprire un binario nativo e scegliere **Modifica → Aggiungi sezione di analisi…**. Selezionare un file binario grezzo, inserire un indirizzo virtuale esadecimale non usato, un nome di sezione e i permessi (`r`, `rw`, `rx` o `rwx`) e, facoltativamente, dichiarare una funzione che copra i byte. Se l’operazione riesce, l’ambiente di lavoro vi si sposta e le consuete viste di elenco funzioni, disassemblato, CFG e pseudocodice F5 funzionano. Se la validazione fallisce, la finestra resta aperta con la diagnostica del motore; i motori più vecchi disabilitano l’azione e i progetti in sola lettura non possono aggiungere né rimuovere sezioni.

**Salva** scrive byte e dichiarazioni in `<input>.neverd/analysis-sections.json`, legato allo SHA-256 dell’input originale, e **File → Impacchetta database** include questo file sidecar nel `.nddb`. Aprendo l’input o il progetto si ripristinano le sezioni salvate; un hash estraneo o una sezione malformata fa fallire l’apertura senza sostituire la sessione attiva. I byte dell’input restano invariati e **Ricarica il file di input** scarta le aggiunte non salvate.

## ABI C pubblica

Le dichiarazioni si trovano in `include/neverd/sdk/NeverDCAPISession.h`, incluso da `NeverDCAPI.h`:

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

Aggiunta e rimozione restituiscono **1 in caso di successo, 0 in caso di errore**; leggere `neverd_last_error()` dopo un errore e rilasciare le stringhe restituite con `neverd_free_string()`. Il puntatore ai byte è preso in prestito solo durante la chiamata, e le chiamate su una sessione vanno serializzate come le altre modifiche all’immagine. Una singola aggiunta dichiara in modo atomico una sezione e un numero qualsiasi di funzioni al suo interno. Esempio per una sessione x64 già caricata:

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

Scegliere indirizzi non usati dall’immagine reale e omettere `functions` per una sezione di dati. Le dimensioni sono conteggi di byte positivi, mentre indirizzi, offset e indirizzi sorgente sono **stringhe esadecimali** che preservano i valori a 64 bit attraverso JSON. Gli intervalli delle funzioni devono rientrare nei dati forniti e non sovrapporsi ad altre dichiarazioni.

La query restituisce `schema: "neverd.analysis-sections.v1"` e un array `sections`; ogni sezione acquisisce `size`, e un `include_data` diverso da zero aggiunge `data_hex` e un `sample_sha256` radice. Rimuovere `size` e `data_hex` prima di passare una descrizione esportata all’aggiunta, e passare separatamente i byte decodificati. `neverd_analysis_sections_import_json()` valida l’esportazione completa e il suo SHA-256 di origine, poi sostituisce in modo atomico le sezioni attive; una sezione successiva malformata lascia invariata l’immagine in uso. L’ABI C non legge né scrive mai file sidecar, quindi la persistenza è esplicita al confine del chiamante o del worker.

## Validazione e limiti

La validazione copre le collisioni di nome e intervallo con segmenti e sezioni mappati, l’overflow degli indirizzi e la larghezza del target, le stringhe dei permessi, i conflitti di simboli, gli intervalli delle funzioni e una prima istruzione decodificabile; le voci AArch64 richiedono un allineamento a quattro byte. Le architetture supportate sono **x86, x64 e AArch64**; le altre falliscono esplicitamente. Una funzione che supera la validazione può comunque incontrare in seguito semantiche non supportate, che l’analisi normale segnala con i suoi errori esistenti.

Ogni sessione consente al massimo 128 aggiunte, 64 MiB di byte materializzati e 4096 funzioni dichiarate, senza riempimento implicito con zeri e senza offset nel file originale. La rimozione è limitata alle sezioni create tramite questa API. La query delle sezioni riporta `materialized_sz` per questi byte indipendentemente da `file_sz: 0`, così i consumatori del listing distinguono il codice o i dati aggiunti dalla memoria non inizializzata. Una modifica riuscita invalida le cache di pipeline, individuazione, stringhe e ricerca, e una validazione fallita non pubblica alcuna modifica all’immagine. Un file PDB, DWARF o MAP in conflitto con una sezione viene rifiutato e lascia invariata la sessione.

## Integrazione di worker e GUI

Il worker espone tre operazioni:

| Operazione | Payload | Risultato |
| --- | --- | --- |
| `analysis_sections` | `{}` | Descrizioni di sezione versionate, senza byte |
| `analysis_section_add` | Descrizione più esattamente uno tra `path` e `data_hex` | Metadati aggiornati |
| `analysis_section_remove` | `{"name":".recovered"}` | Metadati aggiornati |

`path` è un percorso UTF-8 ai byte grezzi, fino al limite della sessione e fuori da IPC, mentre l’esadecimale inline resta soggetto all’attuale limite di 8 MiB per frame. Le funzioni in batch usano lo stesso array `functions` dell’ABI C. Aggiunta e rimozione richiedono una sessione di scrittura e pubblicano una revisione; i rifiuti preservano la revisione. `metadata.analysis_sections_supported` indica il supporto del motore, quindi i motori più vecchi mantengono le loro operazioni di navigazione. I chiamanti lato GUI usano `Session::addAnalysisSection()` e `Session::removeAnalysisSection()`.

Gli snapshot dell’analisi in background portano le aggiunte attive, compreso il codice non salvato, al worker di analisi in sola lettura, in esadecimale in un solo frame del worker; le aggiunte troppo grandi per il frame fanno fallire l’analisi in background con `budget_exceeded` prima che venga codificato qualsiasi byte.

## CLI

La CLI autonoma usa la stessa libreria e lo stesso file sidecar dell’ambiente di lavoro:

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` è la descrizione `neverd.analysis-section.v1` mostrata sopra. Senza opzioni di modifica il comando elenca le aggiunte; l’aggiunta richiede sia una descrizione sia un file di byte grezzi, e aggiunta e rimozione si escludono a vicenda. Una modifica riuscita pubblica in modo atomico il file sidecar dell’input, mentre una modifica fallita lascia intatto lo stato salvato.

La CLI acquisisce il lock di scrittura del progetto **prima** di ripristinare lo stato salvato, quindi rifiuta la modifica finché una GUI o un worker detiene quel lease; i comandi di lettura non richiedono alcun lease. Un `.nddb` esistente resta il proprio snapshot salvato, e questo comando non lo crea né lo modifica.

## Verifica

`NeverDWorkerAnalysisSections` esercita la vera libreria condivisa direttamente e tramite IPC, `NeverDGuiAnalysisSections` guida la finestra di produzione per aggiungere sezioni contro il worker reale, e `NeverDAnalysisSectionsCLI` esegue veri sottoprocessi di aggiunta, elenco e rimozione su PE32, PE64 ed ELF per x64 e AArch64.

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```

**Lingue**: [English](../gui-qualification.md) | [简体中文](../zh-CN/gui-qualification.md) | [繁體中文](../zh-TW/gui-qualification.md) | [日本語](../ja/gui-qualification.md) | [한국어](../ko/gui-qualification.md) | [Français](../fr/gui-qualification.md) | [Deutsch](../de/gui-qualification.md) | [Español](../es/gui-qualification.md) | [Italiano](gui-qualification.md) | [Русский](../ru/gui-qualification.md) | [العربية](../ar/gui-qualification.md)

[← Indice della documentazione](README.md)

# Validazione del desktop

> Questa pagina riassume il [registro in inglese](../gui-qualification.md). Conserva ciò che è stato consegnato, l’ultima validazione su Linux e il lavoro di accettazione ancora aperto; i risultati storici su macOS e Qt Quick restano nel registro in inglese.

Questa pagina documenta la prima implementazione eseguibile per l’issue #108. Non afferma che tutti i criteri di rilascio da P0 a P4 siano soddisfatti, e i suoi risultati storici non dicono nulla sulla base Qt 6.12 attuale.

## Consegnato ed eseguito in locale

- Un’applicazione Qt Widgets facoltativa, un worker con ABI C indipendente da Qt e una CLI compilata separatamente. L’eseguibile della GUI non dipende né dal motore né da LLVM.
- Il desktop da disassemblatore classico fin dal primo avvio: elenco delle funzioni, disassemblaggio lineare e grafo, pseudocodice e IR, esadecimale, importazioni, esportazioni, nomi, stringhe, segmenti, segnalibri, riferimenti incrociati, output con riga di comando, banda di navigazione e barra di stato, con le scorciatoie predefinite classiche, i colori Dark+ e Light+ di Visual Studio Code e icone SVG, per lo più Codicons (CC BY 4.0), di un colore per tipo di comando.
- Database di progetto `.nddb` che contengono l’input, lo stato dei file sidecar e lo stato dell’ambiente di lavoro, scritti in modo transazionale con compressione parallela dei blocchi.
- Annotazioni e rinomine atomiche, una cronologia di annullamento e ripristino legata all’input, un journal di ripristino, un blocco di scrittura condiviso da CLI e worker, e Salva, Scarta o Annulla nei cambi di sessione.
- Contributi di query dichiarative in sola lettura, MCP headless, collegamento al progetto GUI attivo abilitato esplicitamente e connessioni manuali stdio e Streamable HTTP con cronologia limitata e annullamento.
- Tutte le 11 lingue incluse: 469 chiavi sorgente tradotte, controlli di segnaposto e a capo, inglese come predefinito al primo avvio, cambio al volo e controlli per l’arabo da destra a sinistra.

## Ultima validazione: Linux, 2026-10-06

La configurazione con motore fixture usata dal workflow della GUI desktop ha superato **14/14 test CTest** su Ubuntu 26.04 x86-64 con Qt 6.8.3. Coprono il dispatch delle query, il ripiegamento delle librerie, i test unitari dell’ambiente di lavoro, i test del controller, una sonda di widget interna all’applicazione di 25 fasi (apertura, finestra di salto, cronologia, grafo, pseudocodice, esadecimale, ancoraggio, ripristino del desktop, cambio lingua al volo e richiesta di modifiche non salvate), smoke test, lingue, MCP e worker. La stessa sonda ha superato tutte le 25 fasi con il motore reale sul campione `ls` da 11 MB.

Le esecuzioni precedenti su macOS con l’ambiente Qt Quick e con le build Widgets di Qt 6.11.1 e 6.8.3 (20 e 22 test CTest, senza errori né test saltati) sono storiche.

## Lavoro di accettazione ancora aperto

| Area | Validazione o capacità mancante |
| --- | --- |
| Prestazioni P0 | Misure di latenza end-to-end in produzione, memoria dell’intero albero di processi, prima vista utile e carico concorrente su hardware di riferimento; conferma degli obiettivi di frame. |
| Corrispondenze P2 | Provenienza completa dei contributori e corrispondenze di sorgente per C, HighIR, LLVM e VM; gli ancoraggi Low e Med attuali sono precisi ma parziali. |
| Pannelli indipendenti P2 | Istanze multiple e gruppi di sincronizzazione definiti dall’utente. |
| Estensioni P3 | Menu e pannelli dichiarativi evoluti e preferenze persistenti per i manifest importati. |
| Build di piattaforma P4 | Packaging e validazione nativi su Linux e Windows registrati da esecuzioni reali; il workflow del contratto Qt su tre piattaforme esiste. |
| Accessibilità e input P4 | Screen reader nativi, composizione IME CJK, copia con direzioni di scrittura miste, test con DPI misti e più monitor, e qualificazione su Linux con X11 e Wayland. |
| Rilascio P4 | Firma o notarizzazione, installer per piattaforma, distribuzione del sorgente corrispondente e artefatti di rilascio. |

Tenere aperta l’issue #108 finché gli elementi di accettazione rimasti non sono verificati o i maintainer non rivedono esplicitamente il suo ambito. Una GUI macOS funzionante è già disponibile, ma portabilità del sorgente e controlli offscreen da soli non bastano a stabilire che il rilascio sia pronto su ogni piattaforma di destinazione.

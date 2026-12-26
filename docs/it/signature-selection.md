**Lingue**: [English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← Indice della documentazione](README.md)

# Selezione automatica delle firme

> Questa pagina riassume la [guida in inglese](../signature-selection.md). Conserva i passi di selezione, la tabella delle evidenze, i campi del report e i punti di ingresso dei test; il ragionamento sulle singole librerie incluse resta nella guida in inglese.

`neverd sigs INPUT --auto --sig-base signatures` seleziona i file di pattern prima di aprire, analizzare o mappare le loro voci di cache. SDK e GUI usano la stessa selezione di `SignatureDB`. I caricamenti espliciti con `--sig-file` e `--sig-dir` mantengono il contenuto scelto dal chiamante. La selezione di una directory copre i pattern `.pat` ordinari e i `.npat` di NeverD, che condividono i nomi delle librerie e le parti numerate. I file `.npat` portano vincoli di contesto espliciti che i lettori meno recenti ignorano, quindi questi conservano i pacchetti ordinari.

Il caricamento automatico facoltativo dell’interfaccia non applica le firme all’apertura finché è disattivato. Se attivo, preferisce `signature/` accanto all’eseguibile; un collegamento simbolico spezzato conta come assente. Altrimenti NeverD prova `NEVERD_SIGNATURE_DIR` e, solo per i pacchetti macOS firmati con certificato, la directory dati utente (`~/Library/Application Support/NeverD/signature` su macOS, e `/Library/Application Support/NeverD/signature` se presente). La CLI con `--auto` usa lo stesso ripiego dopo `signature/` accanto a `neverd` e le vecchie `signatures/`; `--sig-base` ha la precedenza. Una directory di ripiego deve contenere `pe`, `elf`, `macho` e `features`. I pacchetti macOS non includono più l’albero delle firme. `neverd sigs --fetch` interroga le GitHub Releases di NeverSight/NeverD e scarica il `*-signatures.tar.xz` più recente, comprese le prerelease nightly quotidiane. Verifica `SHA256SUMS` quando quella pubblicazione lo fornisce e installa l’albero in `signature/` accanto al programma o alla `.app`. Solo i pacchetti macOS firmati con certificato scrivono in Application Support dell’utente. L’interfaccia propone lo stesso download se non trova un albero locale. `NEVERD_SIGNATURE_URL` e `NEVERD_SIGNATURE_TAG` fissano un archivio specifico. `NEVERD_SIGNATURE_SUMS_URL`, `NEVERD_SIGNATURE_SHA256` e `NEVERD_SIGNATURE_RELEASES_API_URL` sovrascrivono l’elenco dei checksum e la richiesta delle pubblicazioni per i test. Se l’elenco non è leggibile, NeverD torna a `neverd-<version>-signatures.tar.xz` della pubblicazione `v<version>`. Offline si può estrarre l’archivio in quella directory. I kernel Linux riconosciuti usano `linux-kernel`. Prima decomprimere le immagini di avvio x86 compresse.

## Passi di selezione

1. Il formato dell’immagine, l’architettura e la larghezza dei puntatori scelgono la directory ad albero esistente `pe`, `elf` o `macho`.
2. `loader/ImageProfile` classifica il sistema operativo dichiarato, il dominio di esecuzione e il runtime C a partire dai metadati che il loader conserva già. `sigs/SignatureScopes.def` descrive le librerie incluse già riesaminate. Un file viene saltato solo quando una dimensione nota dell’immagine contraddice l’ambito registrato per esso.
3. Un’intestazione Rich PE con checksum valido sceglie i file di release `vs<year>` esistenti. Se quella release non è disponibile, restano i candidati compatibili con la piattaforma. Le parti di una libreria condividono la sua selezione.

| Immagine | Evidenza usata |
| --- | --- |
| Programma utente Windows | Sottosistema GUI/console o import del runtime utente |
| Kernel/driver Windows | Sottosistema Native più flag di immagine di sistema, o import di provider del kernel |
| Windows CE / UEFI | I loro sottosistemi PE distinti |
| Immagine nativa Android | Nota di identificazione Android o percorso esatto del linker Android |
| Linux / FreeBSD | ABI del sistema esplicita, nota ABI GNU/FreeBSD o un runtime riconosciuto |
| glibc / musl | Interprete riconosciuto; glibc può essere indicata anche da `libc.so.6` |
| Modulo del kernel Linux | Oggetto ELF rilocabile con descrittore di modulo e record `vermagic` terminato |
| macOS / iOS / simulatore | Piattaforma di build Mach-O o comando legacy supportato di versione minima |
| Estensione del kernel Apple | Tipo di file Mach-O `MH_KEXT_BUNDLE` |

## Limiti della classificazione

- Il solo sottosistema Native di PE non distingue un driver da un processo utente nativo, e un ELF System V da solo non stabilisce Linux, glibc né la modalità utente. Un oggetto ordinario, un’immagine statica senza marcatori o un kernel privo di simboli possono quindi restare sconosciuti. Metadati in conflitto lasciano disponibili i candidati.
- Né il nome del file né un’euristica sugli indirizzi forniscono evidenza di piattaforma. La classificazione descrive target di build; non dimostra l’attuale livello di privilegio della CPU e non autorizza l’esecuzione. `user`/`kernel` coprono la distinzione prevista fra ring 3 e ring 0 su x86, senza applicare la terminologia dei ring ad ARM.
- I pacchetti WDK e Windows SDK mescolano codice specifico della piattaforma e helper comuni, e il WDK contiene anche librerie in modalità utente; i loro file aggregati non prevedono quindi esclusioni kernel/utente. Gli helper comuni di MSVC, Intel math, Watcom e libgcc non vengono scartati solo perché un’immagine usa un altro compilatore o è un kernel.
- Le stringhe producer di GCC/Clang non identificano la versione di ogni libreria collegata staticamente, quindi non selezionano mai una release esatta del runtime. I nomi di libreria sconosciuti restano idonei; aggiungere un ambito richiede di rivedere il contenuto di quella libreria inclusa, non il prefisso del suo nome di file.
- Linux e Android condividono una famiglia di kernel. L’evidenza del runtime separa i pacchetti bionic, glibc e musl, mentre gli helper comuni di libgcc restano idonei. Una nota ABI Linux da sola non dice quale di questi ambienti utente usi un’immagine.

La selezione è solo una parte del [contratto di qualità e prestazioni delle firme (inglese)](../signature-quality.md): i nuovi pacchetti richiedono copertura netta misurata, accuratezza dei nomi finali e confronti di tempo e memoria, non solo più record.

## Report

`neverd info INPUT --json` riporta `target_profile`, con evidenze, conflitti e anni di Visual Studio utilizzabili; la vista testuale mostra sistema, dominio e runtime. Dopo un caricamento automatico, anche il JSON di intestazione della sessione riporta `signature_selection`, con il numero di file disponibili, selezionati e saltati, e il comando testuale `sigs` mostra gli stessi numeri; il suo contratto JSON dell’array di corrispondenze resta invariato. Un caricamento fallito conserva il database precedente e le sue statistiche di selezione, mentre una modifica manuale riuscita le azzera.

## Test

`NeverDSignatureTests` copre input sconosciuti o in conflitto, contenuti WDK misti, pacchetti suddivisi, release MSVC non disponibili, nomi personalizzati, metadati dei moduli Linux e i veri lettori di intestazioni PE/ELF/Mach-O. Un pattern escluso e volutamente malformato dimostra che la selezione avviene prima di qualsiasi I/O sui pattern. I record `PT_INTERP` malformati o duplicati falliscono nel loader ELF. `NeverDSessionSignatureProfileTests` esercita l’SDK pubblico da una vera intestazione PE fino alla selezione automatica, al report JSON e al ripristino tramite caricamento manuale.

Riferimenti sui formati: [specifica PE di Microsoft](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format), [lettore di moduli Linux](https://github.com/torvalds/linux/blob/master/kernel/module/main.c) e [dichiarazioni Mach-O di Apple](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).

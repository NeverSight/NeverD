**Lingue**: [English](../mips.md) | [简体中文](../zh-CN/mips.md) | [繁體中文](../zh-TW/mips.md) | [日本語](../ja/mips.md) | [한국어](../ko/mips.md) | [Français](../fr/mips.md) | [Deutsch](../de/mips.md) | [Español](../es/mips.md) | [Italiano](mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← Indice della documentazione](README.md)

# Analisi MIPS

> Questa pagina riassume la [guida in inglese](../mips.md). Conserva ambito, comandi e limiti di supporto; le evidenze di esecuzione revisione per revisione, i conteggi delle esecuzioni e le ricevute restano nella guida in inglese.

Il percorso sperimentale di analisi MIPS è rivolto ai programmi ELF collegati con istruzioni MIPS32/o32 e MIPS64/n32 o n64 classiche, in entrambi gli ordini dei byte. I profili coprono:

- istruzioni intere classiche Release 1, 2, 3 e 5, virgola mobile scalare FR=0/FR=1 e istruzioni paired-single FR=1;
- istruzioni intere e in virgola mobile FR=1 Release 6, classiche e microMIPS;
- profili microMIPS pre-R6 con virgola mobile scalare/paired-single e profili interi;
- MIPS16e32, MIPS16e2 e MSA su Release 5/o32 e n64;
- MIPS IV/V n32/n64 classici, che ammettono il sottoinsieme implementato di istruzioni intere e in virgola mobile, con controlli delle istruzioni specifici per versione.

Il profilo ELF selezionato determina la larghezza dei registri, l’ordine dei byte, il layout dello stack e il target triple di LLVM. MIPS64 e AArch64 sono set di istruzioni diversi.

I layout dei bit-field DWARF 2/3 usano l’ordine dei byte del target quando convertono gli offset all’interno di un’unità di memorizzazione. Per gli oggetti ELF n32 non collegati, la build dei sorgenti LLVM e l’SDK r8 leggono gli offset delle stringhe di debug dagli addend di rilocazione espliciti. Con r7, collegare prima l’oggetto.

## Output LLVM nativo

`neverd_lift_to_obj` passa il profilo ELF caricato al backend Mips di LLVM di NeverSight. `neverd_roundtrip_obj` restituisce un oggetto ELF rilocabile e il suo elenco di funzioni riporta i simboli di funzione definiti con le rispettive dimensioni ELF. Usare il linker del target per collocare le sezioni e risolvere le rilocazioni.

| ABI di input | Registri e puntatori | Output nativo |
| --- | --- | --- |
| o32 | Puntatori a 32 bit e quattro parole di argomento, anche su MIPS III con GPR a 64 bit | ELF32, entrambi gli ordini dei byte |
| n32 | GPR a 64 bit con puntatori a 32 bit | ELF32 con `EF_MIPS_ABI2`, entrambi gli ordini dei byte |
| n64 | GPR e puntatori a 64 bit | ELF64, entrambi gli ordini dei byte |

Per MIPS32 e MIPS64 classici scalari, l’intestazione ELF identifica la Release 1. Sia per il classico sia per microMIPS, le Release 3 e 5 condividono i flag di intestazione della Release 2 e ricavano la revisione dell’ISA da `.MIPS.abiflags`. Un record microMIPS scalare reca il bit ASE microMIPS; senza questo record il loader ammette il sottoinsieme Release 2. MIPS32 Release 1/o32 ammette anche MIPS16e con NaN legacy, e l’intestazione ELF e ogni record ABI devono concordare sulla capacità MIPS16. La Release 1 usa le proprie codifiche delle istruzioni nel disassemblaggio e nel lift: la codifica assegnata in seguito a EHB agisce come SSNOP, e ROTR richiede la Release 2 o un’estensione SmartMIPS identificata separatamente.

Il backend seleziona dall’input l’ISA o la release storica, l’ABI della virgola mobile e l’indirizzamento indipendente dalla posizione. Gli attributi di funzione possono selezionare la codifica classica, MIPS16 o microMIPS; un override di funzione che cambia l’ISA di input o la convenzione di chiamata produce una diagnostica. I simboli di funzione compressi portano la propria modalità di istruzione, così che un linker nativo possa costruire puntatori richiamabili. Le chiamate Release 6 usano un indirizzo con tag quando passano tra funzioni classiche e microMIPS e, quando la modalità della funzione chiamata viene risolta al momento del collegamento, LLD fornisce il thunk di cambio di modalità.

Il fork LLVM di NeverSight viene distribuito come revisioni SDK numerate, e la revisione scelta delimita ciò che l’output nativo può fare:

| SDK | Output nativo che aggiunge |
| --- | --- |
| r7 | Solo profili classici con ABI qualificata |
| r8 | MIPS III/o32, MIPS V, MIPS16 e microMIPS o32, più output a indirizzo fisso |
| r9 | Corpi microMIPS64 scalari per le Release 2, 3 e 5 in entrambi gli ordini dei byte; n32 mantiene puntatori ELF32 e n64 mantiene puntatori ELF64 |
| r10 | Output a oggetto e a indirizzo fisso di microMIPS64 Release 6 scalare per queste ABI e questi ordini dei byte |
| r11–r13 | Ordine dei registri `ALIGN` di microMIPS R6, `jrc16 $ra` codificato come `0x47e3` e `bc` per i salti incondizionati locali (un SDK precedente segnala una diagnostica per la generazione di codice microMIPS R6); chiamate dirette tra MIPS classico e MIPS16 con il tag ISA mantenuto sui puntatori a funzione; chiamate PIC MIPS16, adattatori hard-float, accessi small-data e TLS statico |
| r14–r19 | Salti MIPS16 estesi con `R_MIPS16_PC16_S1` risolta da LLD; caricamenti MIPS16 dal constant pool; testo MIPS16 scritto da `-save-temps=obj`; assembly C indipendente dalla posizione salvato per MIPS16 e microMIPS R6; alias di confronto con zero ad esecuzione ritardata e macro di salto rifiutati su microMIPS R6 |
| r20–r23 | Intervalli dei call site delle eccezioni e landing pad per MIPS16 e microMIPS; ricerca DWARF dell’indirizzo di ritorno che conserva il bit ISA; caricamenti stretti e trasferimenti di parole dei registri a virgola mobile a 64 bit per microMIPS; il lettore ELF ricava la larghezza dei registri a virgola mobile dai flag ABI MIPS |
| r24 | Fissa la correzione della generazione di codice x86 per i caricamenti parziali e quella del timeout dei processi figli su Windows; i sorgenti del target MIPS sono identici a r23 |
| r25 | Il bitcode n32 si collega come ELF32 su Linux e bare metal; ritorni di doubleword GP64 o32; flag ISA e ABI della virgola mobile combinati tra i membri degli archivi (nativo, Full LTO e ThinLTO); adattatori della virgola mobile per le chiamate tra funzioni classiche e MIPS16 nel linker o32 |
| r26 | L’assemblatore e LLD supportano le rilocazioni TLS dei modelli general-dynamic e local-dynamic nelle librerie condivise MIPS16 o32 con entrambi gli ordini dei byte. |

Il fork emette inoltre codice e dati a indirizzo fisso tramite `addPassesToEmitBinaryRewrite`. Riporta gli intervalli delle funzioni ai loro indirizzi di byte fisici e applica tag ai puntatori alle funzioni compresse. I controlli nativi coprono indirizzi n64 oltre 4 GiB. Le chiamate dirette verificano l’allineamento e la regione di salto selezionata da PC+4, compresi gli scambi di modalità. L’emissione a indirizzo fisso segnala i salti che richiedono un veneer e i riferimenti che richiedono stato GOT, GP o TLS di proprietà del linker. Per un eseguibile costruito a partire da oggetti rilocabili disponibili, `neverd patch --relink` usa LLD per risolvere di nuovo il programma. Vedere [ricollegamento](#relinking-a-mips-elf-executable).

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### Ricollegamento di un eseguibile o di una libreria condivisa ELF MIPS

`neverd patch --relink` accetta un eseguibile o una libreria condivisa collegati, gli oggetti e le librerie MIPS originali nell’ordine di collegamento, un oggetto ricostruito e lo script LLD originale. Prima riproduce l’ELF di input byte per byte. Poi sostituisce l’oggetto ricostruito nella stessa posizione e collega il programma completo. L’oggetto originale e quello ricostruito devono definire entrambi la funzione globale indicata con una dimensione di simbolo ELF diversa da zero, quindi conservare la tabella dei simboli nell’ELF collegato. L’output eredita i permessi dell’ELF di input aperto.

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **Manifest.** I percorsi sono relativi al manifest. Fornire script del linker autosufficienti. Se il collegamento originale usava `--emit-relocs` di LLD, impostare `"emitRelocs": true` in modo che entrambi i collegamenti conservino i record di rilocazione statici. Se usava `--gc-sections`, impostare `"gcSections": true`; entrambi i collegamenti scartano allora le sezioni di input non referenziate e rispettano `KEEP()` nel layout corrispondente. Entrambe le opzioni hanno `false` come valore predefinito e possono essere combinate. Scrivere i selettori specifici per file con lo stesso percorso relativo dell’argomento oggetto, ad esempio `"../objects/unit.o"(.text.calc)`; un selettore come `*(.text.calc)` corrisponde a quella sezione in qualsiasi oggetto.
- **Modalità `section`.** `sectionLayout` deve collocare la funzione nella sezione di output eseguibile indicata, in un intervallo disgiunto da quello originale. La funzione può crescere, e LLD risolve i chiamanti.
- **Modalità `inplace`.** Il layout originale viene riutilizzato; `sectionLayout` e `section` sono facoltativi. La funzione deve rientrare nel suo intervallo originale allo stesso indirizzo virtuale e allo stesso offset nel file. Il punto d’ingresso del programma, i segmenti di caricamento e tutti i byte caricati al di fuori di quell’intervallo devono coincidere con l’originale.
- **Pubblicazione.** Entrambe le modalità verificano l’ABI del target e pubblicano l’eseguibile in modo atomico. L’indirizzo d’ingresso di ogni ELF deve puntare a byte file-backed in un segmento `PT_LOAD` con `PF_X`, e il bit zero seleziona la modalità ISA dell’ingresso.
- **Collegamento originale.** Collegare l’originale con lo stesso driver LLD, lo stesso ordine degli oggetti e lo stesso layout, ad esempio `ld.lld -static -T base.ld -o app start.o calc.o`. Per un eseguibile statico indipendente dalla posizione (PIE), usare `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`; NeverD riconosce un eseguibile `ET_DYN` con `DF_1_PIE`, senza interprete e senza dipendenze da librerie condivise, e il manifest è lo stesso di un eseguibile a indirizzo fisso. In un PIE, `inplace` mantiene l’indirizzo della funzione relativo alla base dell’immagine.
- **Programmi dinamici e librerie condivise.** Per un eseguibile collegato dinamicamente, elencare in `objects` le librerie condivise MIPS originali nelle loro posizioni di collegamento; l’ELF originale fornisce il percorso dell’interprete, la modalità a indirizzo fisso o PIE, il percorso di ricerca a runtime e i flag di binding immediato o di origin. Per una libreria condivisa, impostare `"shared": true` e fornire il layout di collegamento originale, gli input di collegamento ordinati e l’oggetto della funzione ricostruita. LLD riproduce la libreria con `-shared` e il suo SONAME registrato, e NeverD confronta i simboli dinamici pubblici, le loro versioni, i binding e le dimensioni dei dati, oltre alle definizioni di versione e ai loro genitori.
- **Archivi e LTO.** Elencare ogni libreria statica ordinaria in `objects` nella sua posizione originale, ad esempio `["crt.o", "app.o", "calc.o", "libc.a"]`. Entrambe le invocazioni di LLD usano lo stesso archivio e ne selezionano i membri secondo necessità. I thin archive fanno riferimento a membri esterni, quindi nel collegamento originale fornire un archivio regolare. Un archivio regolare può contenere insieme oggetti MIPS nativi, bitcode Clang Full LTO e bitcode ThinLTO. Quando la funzione selezionata usa a sua volta Full LTO o ThinLTO, eseguire `ld.lld -r -o calc.o calc.bc` del fork durante la build originale, conservare quell’oggetto ELF rilocabile e generare la sostituzione allo stesso modo. Il linker verifica la convenzione di chiamata della virgola mobile di ogni membro dell’archivio selezionato; se un chiamante hard-float e una funzione chiamata soft-float non concordano sul modo di passare un `double`, entrambe le modalità conservano l’output precedente e segnalano il conflitto ABI.
- **Aggiornamento di LLD.** Passare `--original-linker-path=/path/to/old/ld.lld` insieme a `--linker-path=/path/to/new/ld.lld`. Il primo driver deve riprodurre l’intero file originale, compresa la versione del linker registrata in `.comment`; il secondo driver deve produrre un ELF nuovo. Se termina con successo senza scriverne uno, entrambe le modalità segnalano un errore e conservano l’eventuale output precedente. Per impostazione predefinita entrambi i collegamenti usano `--linker-path`, che a sua volta vale `ld.lld`. I percorsi relativi del linker e le voci relative in `PATH` vengono risolti a partire dalla directory da cui si invoca NeverD.
- **Dimensione di pagina Linux.** Impostare `"linuxPageSize": 65536` per richiedere un layout con pagine da 64 KiB; il campo facoltativo accetta 4096, 8192, 16384, 32768 e 65536. Prima di pubblicare, entrambe le modalità controllano l’ELF originale e quello ricostruito: l’intera tabella delle intestazioni di programma deve stare in una sola pagina del target, i mapping file-backed devono avere offset di file e virtuali congruenti e le pagine di caricamento occupate devono essere in ordine crescente e disgiunte, comprese le code azzerate. Un layout in conflitto segnala la dimensione di pagina del target e l’indirizzo del segmento. Leggere la dimensione di pagina del kernel di destinazione con `getconf PAGESIZE` o `getauxval(AT_PAGESZ)`.
- **Spazio di `.comment`.** Una stringa di produttore LLD più corta può ridurre `.comment` e spostare la tabella delle sezioni; se il primo segmento di caricamento include l’intestazione ELF, questo cambia `e_shoff` anche quando la funzione è l’unico codice modificato. Per un aggiornamento `inplace`, la mappa di collegamento originale indica la posizione e la dimensione da riservare per `.comment`. Questo layout o32 riserva la sezione originale di 267 byte dopo `.mdebug.abi32`:

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

Il linker originale deve comunque riprodurre l’intero ELF di input con questo layout. Il nuovo linker mantiene la propria stringa di produttore, e una stringa più lunga può comunque spostare la tabella delle sezioni e far fallire il controllo `inplace`.

La matrice di qualificazione esegue ogni riga in entrambi gli ordini dei byte con il programma originale e con entrambe le modalità. Le sue fixture dei punti d’ingresso usano `_start` come alias globale della funzione selezionata per il ricollegamento: il loader parte da quella funzione in modalità classica e microMIPS per tutte e tre le ABI, e in modalità MIPS16 per o32. Le righe o32 basate sulle release girano sia sui profili ISA MIPS32 sia su quelli MIPS64; il fork contrassegna un eseguibile MIPS64/o32 con `EF_MIPS_32BITMODE`, ELF32 e l’ABI o32, e `neverd identify` riporta il profilo ELF.

| Set di istruzioni | ABI | Punti d’ingresso |
| --- | --- | --- |
| MIPS I, II | o32 | Classico |
| MIPS III, IV, V | o32, n32, n64 | Classico |
| MIPS32/64 R1, R2, R3, R5, R6 | o32, n32, n64 | Classico |
| microMIPS R2, R3, R5, R6 | o32, n32, n64 | Classico e microMIPS con tag |
| MIPS16 R2 | o32 | Classico e MIPS16 con tag |

Queste righe qualificano il ricollegamento statico. Il lifting delle istruzioni per MIPS64/o32 supporta attualmente il MIPS III storico classico.

Per costruire gli strumenti dal checkout fissato del fork di NeverD, eseguire

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

Usare `build-mips-tools/bin/ld.lld` come linker e passare `--clang build-mips-tools/bin/clang` per includere i casi di convenzione di chiamata C. Eseguire `python3 scripts/check_mips_elf_relink.py qualify --help` per tutti i percorsi degli strumenti, poi `python3 scripts/check_mips_elf_relink.py execute --root products` su Linux con QEMU in modalità utente e pyelftools.

## Limiti dell’implementazione

- L’identificazione e il caricamento dell’ELF condividono i controlli di classe, ISA, ABI e codifica. Le tabelle dinamiche senza sezioni, i suffissi GOT globali MIPS e i veneer PLT standard conservano le identità dei simboli, mentre i puntatori ai dati e i record di frame DWARF usano l’ordine dei byte del target. Le tabelle di rilocazione a runtime vengono lette da `PT_DYNAMIC`, anche in presenza di una tabella delle sezioni. Le rilocazioni non implementate (compresi i fixup a runtime REL32/32/64) e i binding GOT di dati/TLS importati falliscono in modo esplicito.
- Per gli eseguibili non PIC a indirizzo fisso, un record globale di informazioni sui registri in `.reginfo` o `.MIPS.options` fornisce il `$gp` ordinario all’ingresso della funzione; n32 estende con il segno il valore ELF32 nel proprio GPR a 64 bit. Nel codice PIC e CPIC o32, n32 e n64 collegato, l’ingresso ordinario può stabilire GP a partire da `$t9` in ingresso e da uno spostamento del linker, e ogni percorso in ingresso, compresi i backedge dei cicli, deve stabilire lo stesso valore.
- Su n32, un caricamento o una scrittura attraverso un simbolo ELF32 esteso con il segno usa l’indirizzo a 32 bit di quel simbolo quando il programma viene ricollegato; gli altri usi del registro conservano tutti i 64 bit.
- Il disassemblaggio classico consuma quattro byte. Un trasferimento ritardato e il suo delay slot formano un’unità di esecuzione semantica di otto byte: il salto legge la condizione e la destinazione indiretta prima dello slot, scrive il proprio link prima dello slot e trasferisce il controllo dopo di esso. Le istruzioni branch-likely annullano lo slot sul percorso falso, e l’ingresso diretto in uno slot decodifica quell’istruzione in modo indipendente.
- L’aritmetica intera, gli shift/le rotazioni, i confronti, i move condizionali, la moltiplicazione HI/LO e i load/store interi allineati hanno regole esplicite nel lifter. I risultati a parola di MIPS64 sono estesi con il segno dove l’ISA lo richiede. Le scritture su `$zero` scartano il risultato senza scartare gli effetti sulla memoria richiesti.
- `LWL`/`LWR` e `LDL`/`LDR` di MIPS64 conservano l’esatto intervallo di byte di ciascuna istruzione e non combinano mai una coppia in una lettura speculativa più ampia. `SWL`/`SWR` condividono un contratto di scrittura parziale tra le codifiche classica, microMIPS e MIPS16e2, e anche MIPS64 classico pre-R6 e microMIPS64 eseguono il lifting di `SDL`/`SDR`.
- o32 usa `$a0`–`$a3`, un’area degli argomenti del chiamante di 16 byte e coppie di registri allineate per gli interi a 64 bit. n32 e n64 usano i registri 4–11 e slot di argomento di otto byte. n32 seleziona ELF32 con ABI2 e un’ISA a 64 bit: i suoi puntatori e il `long` del C occupano quattro byte, mentre i registri generali e il link salvato ne occupano otto. La ricostruzione ABI tipizzata completa non è dichiarata.
- `DIV`/`DIVU` a parola definiscono HI/LO insieme. Un divisore zero rende sconosciuti entrambi i risultati LowIR, senza inventare un’eccezione aritmetica né adottare il valore di una CPU particolare. Il sorgente generato ha un dominio esplicitamente più ristretto: **ogni divisione conservata che viene eseguita richiede un divisore diverso da zero**. Il suo controllo di dominio a runtime non è un’eccezione MIPS.
- La copertura resta incompleta per i profili MIPS I–III storici, per le forme in virgola mobile al di fuori dei sottoinsiemi qualificati, per l’aritmetica con trap e per le forme MSA/DSP al di fuori dei sottoinsiemi indicati di seguito. Le istruzioni non supportate, gli slot mancanti e i trasferimenti in un delay slot producono errori, non NOP sostitutivi. La classificazione ABI generale degli aggregati nei sorgenti, il recupero arbitrario di PIC/gp, la selezione del target su input grezzo e la riscrittura nativa del codice non sono dichiarati. Unicorn è un riferimento di test, non un backend di esecuzione guest MIPS di NeverD.

## Stato DSP e aritmetica packed di MIPS32 classico

Il sottoinsieme DSP ammette ELF MIPS32r2/o32 classici in entrambi gli ordini dei byte quando `.MIPS.abiflags` dichiara l’ASE DSP; DSPR2 è ammesso quando i flag ABI contengono il bit 0x2, da solo o insieme al bit DSP. Copre `RDDSP`, `WRDSP`, l’aritmetica packed `ADDU.QB`, `ADDQ.PH` e `SUBQ.PH` con le rispettive forme saturate, shift packed, conversioni di precisione, replicazione, caricamenti indicizzati, operazioni sugli accumulatori, `CMP.PH` e `BPOSGE32`, più le 46 istruzioni della revisione due. Gli effetti di stato su DSPControl, come l’overflow sticky e i bit di condizione, sopravvivono a una destinazione `$zero`. Il riuso del decoder consuma le evidenze di funzionalità dell’immagine corrente: il fatto che Capstone riconosca una codifica senza tali evidenze non autorizza il suo lift. DSP64, DSP/MSA compressi e il salto compatto DSP Release 6 `BPOSGE32C` hanno requisiti ISA e ABI separati.

## Limiti delle istruzioni e dei sorgenti microMIPS

Il loader accetta ELF microMIPS r2 e r6 collegati per o32, n32 e n64 in entrambi gli ordini dei byte e controlla l’intestazione ELF rispetto a qualsiasi evidenza `.MIPS.abiflags` disponibile. `st_other` fornisce la codifica di ogni funzione definita, e un `st_value` pari può indicare una funzione microMIPS. I tag d’ingresso, gli intervalli dei simboli e le modalità del flusso di controllo in ingresso devono concordare. Le immagini miste conservano l’evidenza locale della modalità durante la scoperta, la costruzione del CFG e le richieste di flusso di istruzioni dell’SDK; una destinazione sconosciuta non viene mai trattata in silenzio come codice classico. Il decoder scalare mappa le codifiche microMIPS esplicite sulle forme semantiche intere esistenti, e le codifiche in virgola mobile microMIPS pre-R6 condividono il proprietario semantico COP1 classico. Le istruzioni fisiche occupano due o quattro byte e i valori di link conservano il tag di modalità del chiamante. Entrambi i percorsi sorgente conservano gli attributi di funzione espliciti che selezionano o escludono la codifica microMIPS e MIPS16, e un ritorno nel sorgente deve provare l’RA in ingresso catturato, compreso il suo bit di modalità. I test sorgente riguardano foglie intere e in virgola mobile delimitate, effetti sulla memoria, argomenti nello stack o32 e cattura di salti e slot. La copertura completa dell’ISA microMIPS resta un lavoro separato.

## Sottoinsieme intero e di controllo MIPS16e32

Gli ELF MIPS32 R1 e R2 o32 collegati possono dichiarare MIPS16 nell’intestazione e, se presente, in `.MIPS.abiflags`. I simboli di funzione usano `STO_MIPS_MIPS16`, e il suo bit sovrapposto con microMIPS non cambia la famiglia ISA. Flag, simboli, tag d’ingresso o intervalli di modalità in conflitto sono errori, e MIPS16 e microMIPS non possono coesistere in una stessa immagine ammessa. L’insieme scalare comprende `LI`, `ADDIU`, `ADJSP`, `CMPI`, le forme logiche e di confronto, gli shift, `MULT`/`MULTU`, `MFHI`/`MFLO`, `MOVE`, gli accessi alla memoria ordinari e relativi a SP, e `SAVE`/`RESTORE`. `EXTEND` e il suo suffisso formano un’unica istruzione di quattro byte. `B`, `BEQZ`/`BNEZ`, `BTEQZ`/`BTNEZ`, `JRC` e `JALRC` non hanno delay slot, mentre `JR`/`JALR` ne richiedono uno di due byte, non esteso e che non sia un controllo di flusso. HighC e LLVMC conservano gli attributi `mips16,nomicromips`.

MIPS16e2 r2/o32 richiede sia MIPS16 (0x400) sia MIPS16e2 (0x4000) in un record di flag ABI esplicito. Le sue forme `EXTEND` a quattro byte ammesse sono `ADDIU` basata su GP, `ANDI`/`ORI`/`XORI`/`LUI`, load e store relativi a GP, `LWL`/`LWR`/`SWL`/`SWR`, `EXT`/`INS` e i move condizionali. L’Unicorn fissato è anteriore a e2, quindi **non** è un oracolo e2 originale: le codifiche vengono verificate rispetto a byte GNU letterali e ad aspettative LowIR indipendenti, mentre l’esecuzione su hardware o su un riferimento e2 originale indipendente resta non disponibile. Il sottoinsieme di sistema (`LL`/`SC`, `RDHWR`, `DI`/`EI`, `MFC0`/`MTC0`, `PAUSE`, `CACHE`/`PREF`) è qualificato in LowIR rispetto a un modello di macchina esplicito, collegato con `NdOpEmulator::setMIPSReservationModel`, `MIPSSystemContext`, `MIPSCP0Platform` e `MIPSCachePlatform`. HighC, LLVM e LLVMC rifiutano esplicitamente il lowering nativo di questo sottoinsieme con stato.

## Vettori MSA e registri di controllo di MIPS32 classico

Il profilo MSA o32 richiede un ELF MIPS32 Release 5 classico o microMIPS, in entrambi gli ordini dei byte, con `.MIPS.abiflags` che dichiara esplicitamente MSA, registri CPR1 a 128 bit e tag ABI FP64 6. Le altre revisioni e le combinazioni DSP/MSA vengono rifiutate. Il profilo intero copre le forme vettoriali di aritmetica, confronto, shift, manipolazione di bit, permutazione e `LD`/`ST` descritte da `MIPSMSA.def`, più le forme in virgola mobile di `MIPSMSAFloat.def`. LowIR accetta tutti i 32 registri W, ma la qualificazione sorgente è più ristretta: ogni input vettoriale deve essere inizializzato su ogni percorso foglia in ingresso, e senza un’immagine tutte le scritture su `W20`..`W31` sono rifiutate. Il profilo n64 preserva da `F24` a `F31`. L’ABI vettoriale generale e il ripristino dei registri salvati restano lavoro futuro.

## Istruzioni classiche Release 6

Gli ELF MIPS32r6/o32 e MIPS64r6/n64 collegati selezionano un decoder intero specifico per revisione. Il decoder copre la moltiplicazione a tre registri, multiply-high, divisione e modulo, selezioni condizionali, operazioni di conteggio dei bit iniziali, allineamento di bit/byte, aritmetica scalata e con immediato superiore, generazione di indirizzi e caricamenti relativi al PC, e trasferimenti compatti condizionali, incondizionati e indiretti. Un divisore zero produce un risultato imprevedibile esplicito. I link compatti salvano PC+4, usano la scala fisica dell’immediato e non consumano un delay slot. Un trasferimento di controllo nello slot vietato di un salto compatto condizionale genera un fault se si prosegue in sequenza, quindi il lifting di un salto compatto condizionale richiede i byte dell’istruzione successiva. La Release 6 esegue anche il lift di `LL`/`SC`, `LLD`/`SCD`, `LLWP`/`SCWP` e `LLDP`/`SCDP`. Le codifiche HI/LO e branch-likely rimosse non possono usare il lifter Release 2 attraverso questo profilo. La generazione di sorgente rifiuta attualmente gli effetti di prenotazione attiva e di stato della scheda, mentre l’esecuzione privilegiata generale e le ASE Release 6 facoltative richiedono copertura aggiuntiva.

## Qualificazione dei sorgenti per la memoria ordinaria

LowIR preserva i controlli e l’ordine dei fault dei load/store ordinari, compresi i risultati di load morti e i load nei delay slot. L’equivalenza HighC/LLVM/LLVMC per gli accessi RAM ordinari è qualificata solo quando ogni accesso originale è valido, entro la memoria accessibile e allineato come richiesto dal target. Questo non copre MMIO né la consegna dei fault di memoria architetturali. Le dereferenziazioni C ordinarie e l’eliminazione del codice morto esistente di MedIR/compilatore possono rimuovere un load inutilizzato: un `LBU v0,0(a0); LI v0,1; JRC ra` su memoria non mappata genera un fault nell’originale e in LowIR, mentre il C generato può restituire 1. La stessa limitazione vale per MIPS classico. È una limitazione aperta del contratto sugli effetti del sorgente, non un caso di equivalenza dei fault superato; gli intrinseci espliciti di merge-load hanno un proprio contratto sugli effetti, testato separatamente.

## Test

Le fixture in `unittests/lift/mips` non contengono firmware di vendor. I test ELF costruiscono i byte indipendentemente dal loader, la semantica intera ha aspettative matematiche e un riferimento differenziale con Unicorn fissato, e i test di controllo coprono la cattura degli operandi prima dello slot, i link visibili, l’annullamento e gli slot a cui si accede in modo indipendente.

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

Il runner aggiuntivo `unittests/lift/mips/roundtrip.py` compila HighC e LLVMC generati per i loro target originali e confronta i valori di ritorno e gli effetti sulla memoria con gli originali assembly in Unicorn fissato. Usare `roundtrip.py --encoding micro` per le foglie assembly microMIPS in entrambi gli ordini dei byte e con entrambi i backend C. Per la configurazione vedere la [guida ai test](testing.md). Un test registrato non equivale ad affermare che sia stato superato su ogni host.

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS` confronta le prestazioni di Capstone fisico e del decoder per microMIPS; i profili `mips16` e `mips16el` fanno lo stesso per MIPS16.

## Workflow del firmware TP-Link

Partire dal profilo ELF effettivamente estratto invece di presumere che un dispositivo sia MIPS64. Il firmware ufficiale Archer C7 V5 US scelto per questo lavoro contiene 387 figli ELF, tutti ELF32 MIPS big-endian. Di questi, 385 dichiarano MIPS32r2/o32; due oggetti MIPS I storici restano fuori dal profilo iniziale.

Lo spacchettamento del firmware precede l’analisi delle istruzioni di NeverD. Questa immagine espone direttamente un filesystem SquashFS compresso con XZ, quindi tpbreak non serve. Per i formati cifrati supportati, [tpbreak](https://afflicted.sh/blog/posts/tpbreak.html) può aiutare a ottenere i contenuti; non fornisce la semantica delle istruzioni MIPS né dimostra che il firmware modificato possa essere firmato.

Vedere [la ricevuta di analisi di Archer C7](../firmware/archer-c7-v5.md) per la fonte ufficiale, gli hash, il confine di estrazione e il target di analisi selezionato. I contenitori e il mapping del firmware sono seguiti separatamente in [#1727](https://github.com/NeverSight/NeverD/issues/1727); il lavoro sull’ISA appartiene a [#97](https://github.com/NeverSight/NeverD/issues/97).

## ISA storiche e FPU scalare

### Scheduling storico MIPS I–III

Sono ammessi in entrambi gli ordini dei byte i profili ELF classici collegati MIPS I/II o32 e MIPS III o32/n32/n64. Il catalogo condiviso delle parole fisiche rifiuta le istruzioni introdotte in ISA successive, gli alias esclusivi di release e le evidenze ABI in conflitto. I profili in virgola mobile MIPS I/II richiedono FPR a 32 bit in coppie, e MIPS III o32 ELF32 usa GPR a 64 bit con puntatori e parole di argomento a quattro byte. Ogni istruzione ammessa porta operazioni ordinate di begin/retire in LowIR e MedIR: un salto e il suo delay slot eseguito si ritirano separatamente, e uno slot annullato di un branch-likely non fa avanzare lo schedule. L’esecuzione richiede uno snapshot `MIPSSystemContext::Historical` legato dal chiamante, che può proseguire attraverso basic block, chiamate e istanze distinte dell’emulatore. Lo schedule controlla i ritardi di load di MIPS I, le dipendenze di move del coprocessore e di condizione di I–III, le coppie di registri FR=0 e la restrizione di due istruzioni tra lettura e scrittura di HI/LO. L’esecuzione non legata rifiuta queste operazioni ordinate.

### MIPS IV e V storici

Gli ELF classici n32/n64 collegati possono selezionare MIPS IV o MIPS V in entrambi gli ordini dei byte. `e_flags` e `.MIPS.abiflags` devono concordare sul livello di architettura storico, che è distinto dal numero di release MIPS32/MIPS64. I profili storici rifiutano dichiarazioni ASE moderne, la modalità compressa e l’evidenza NaN2008. IV ammette il sottoinsieme implementato di istruzioni intere e COP1/COP1X scalari; V ammette inoltre paired-single e `LUXC1`/`SUXC1`. Forme esclusive di una release come `ROTR`, `EXT` e `MFHC1` non possono entrare tramite un alias di Capstone. L’esecuzione in virgola mobile usa il contratto computazionale pre-R6 esistente, compresi NaN legacy, arrotondamento, flag sticky ed eccezioni abilitate. L’hardware fisico MIPS IV/V non è qualificato, e la decodifica e il lifting delle istruzioni per i due profili o32 richiedono una qualificazione separata.

### FPU scalare classica Release 2

Il proprietario FP scalare ammette COP1/COP1X classico pre-R6 con evidenza esplicita della modalità dei registri: o32 FP64 (GNU FP ABI 6) o n32/n64 hard double (ABI 1) stabilisce FR=1, e o32 hard double (ABI 1) con evidenza CPR1 a 32 bit stabilisce FR=0. Larghezze CPR1 in conflitto, `EF_MIPS_FP64` con FR=0 e FR=0 sotto Release 6 sono rifiutati. Le immagini FPXX e solo intere non stabiliscono una modalità FPR. LowIR con FR=0 conserva 32 parole FPR fisiche indipendenti e compone un double dalla parola bassa di un registro pari e dalla parola alta del suo partner dispari. Le operazioni double e gli accessi alla memoria rifiutano operandi di registro dispari.

### FPU scalare Release 6

La virgola mobile scalare classica e microMIPS usa un proprietario semantico COP1 comune in entrambe le larghezze dei GPR e in entrambi gli ordini dei byte. Le 98 forme di aritmetica, conversione e confronto comprendono `MADDF`/`MSUBF` fuse e tutti i 22 predicati di maschera implementati in ciascuna larghezza della virgola mobile. Un esecutore FPU scalare Release 6 legato dal chiamante fornisce i risultati specifici dell’implementazione; l’adattatore Unicorn facoltativo seleziona `MIPS32R6_GENERIC` o `I6400`. HighC e LLVMC conservano le operazioni COP1 native tramite assembly volatile, compresi FCSR ambientale ed eccezioni abilitate, e la loro qualificazione sorgente richiede byte FPR inizializzati su ogni percorso in ingresso e un profilo ELF FR=1 esplicito. I parametri e i risultati float/double scalari seguono o32 FP64 o la virgola mobile hard di n32/n64. Un profilo non specificato, soft-float o FPXX non autorizza argomenti, risultati o accessi FPR in virgola mobile.

Per una chiamata diretta non tipizzata n32/n64 il cui corpo inoltra un argomento fisico a un solo bersaglio noto, l’argomento viene seguito su quel bersaglio e su tutti i percorsi successivi. I nuovi bit non letti si pubblicano solo dopo l’intersezione con prove di ingresso indipendenti. Una selezione di una sola funzione include anche un secondo lotto limitato di corpi nativi omessi, senza aggiungerli alla selezione. In una procedura ELF classica senza frame, un callback condizionale può inoltrare una parola intera completa con un `jr $t9` ritardato quando il sito di chiamata ha una firma fissa con argomenti di registro. Il salto cattura `$t9` prima dello slot di ritardo, mentre il chiamato vede gli argomenti dopo quello slot. Il chiamante ha bisogno di un ingresso di funzione indipendente e di SP e RA invariati su ogni percorso. Vengono rifiutati una firma mancante, uno snapshot del bersaglio perso o un portatore di ritorno ristretto. Una parola intera n32 occupa ancora otto byte.

Su MIPS64 i bit alti di un operando parola devono corrispondere al suo segno. Un controllo precedente dello stesso valore, un’estensione di segno esplicita da una parola o una costante scalare con quei bit dimostrano quella condizione. Chiamate e intrinseche opache terminano le prove locali. Un registro senza versione può produrre un nuovo sconosciuto a ogni lettura e non può portare una prova. HighIR e la sorgente LLVM condividono la prova di parola. Il lifting macchina emette ancora ogni controllo. Un’operazione bit a bit su parole dimostrate applica la stessa operazione al bit 31 e a tutti i bit superiori. Questo copre AND, OR, XOR e NOR. Il risultato ha il proprio allineamento di indirizzo. Un’addizione a larghezza piena può riportare dal bit di segno, quindi il risultato richiede un controllo indipendente. L’epilogo n32 può usare `ADDIU` per ripristinare SP. Il controllo di parola osserva i bit di SP e lascia non osservato un salvataggio privato di registro a `0(sp)`. Una lettura reale dei byte salvati, anche più stretta, conta ancora.

Su o32, n32 e n64, una rilocazione R_MIPS_32 o R_MIPS_64 conservata può identificare una parola di sola lettura che tiene l’indirizzo di un oggetto di callback. La parola deve nominare esattamente l’oggetto definito e avere una sola rilocazione. Un inizializzatore che identifica una funzione locale fornisce allora prove di argomento per le chiamate attraverso l’oggetto o i suoi campi. La chiamata usa ancora il puntatore caricato a runtime. Su n32, il calcolo dell’indirizzo applica lo spostamento di campo alla parola estesa in segno. Senza un binding o un prototipo, una chiamata indiretta attraverso un puntatore mutabile può perdere un argomento intero in ingresso inoltrato nella sorgente High o LLVM. Conservare i tipi DWARF del chiamante e del puntatore a funzione preserva quell’argomento nei programmi n32 collaudati delle release 2, 3, 5 e 6.

Una parola locale scrivibile nel GOT dinamico principale può inizialmente puntare a una variabile di callback rilocata o a una tabella di callback. Uno spostamento costante diverso da zero richiede un oggetto ELF che copra l’intero campo. La chiamata passa almeno gli argomenti interi della routine locale iniziale. Gli argomenti extra preparati per una routine sostitutiva restano. Entrambi i caricamenti restano nel programma. Un’unità C completa può definire parole GOT locali accanto al risolutore dinamico quando tutti gli accessi restano negli oggetti identificati separatamente. Una tabella di parole di callback adiacenti conserva memoria condivisa quando ogni parola si riloca verso una definizione nota, oppure è una parola zero senza rilocazione, importazione o proprietario a runtime. Una memorizzazione successiva può installare una callback in un campo inizialmente vuoto.

In un ELF a indirizzo fisso, l’indirizzo di un caricamento o di una memorizzazione può essere una costante più un indice limitato, oppure una scelta tra due costanti. Ogni accesso possibile deve stare nella sua sezione dati senza attraversare un confine di oggetto noto. Solo l’operando di memoria usa la memoria rilocata. Un uso intero distinto conserva il valore originale. Un indirizzo n32 in un registro ampio deve avere l’estensione di segno dell’indirizzo ELF32.

Una cella GOT locale in un’immagine collegata in modo statico o dinamico può anche contenere un indirizzo di pagina di 64 KiB arrotondato fuori dall’immagine mappata. Dopo le due parole riservate, l’intervallo locale di un GOT dinamico termina a `DT_MIPS_LOCAL_GOTNO`. Se la finestra di spostamento con segno a 16 bit si sovrappone solo al segmento di caricamento scrivibile del GOT stesso, la sezione dati iniziale può fornire la memoria della pagina. La conversione della sorgente controlla l’intera larghezza di ogni accesso nel blocco, inclusi gli indici di array mascherati. Entrambe le viste C inizializzano la parola GOT scrivibile rispetto alla sezione e mantengono vivi i caricamenti successivi. I riferimenti diretti agli oggetti nella sezione ne condividono i byte. Un caricamento parziale, una mappatura concorrente o un uso non dimostrato della pagina impediscono ancora la conversione. I record GP con ambito non possono fornire la prova GP dell’intera immagine.

Su o32, n32 e n64 a 32 bit, una foglia può riversare un argomento nel proprio frame e ricaricarlo in `v0`. Tutti gli accessi alla memoria devono restare nel frame attivo, e ogni ritorno deve ripristinare il puntatore di stack. Ogni byte letto da un riversamento richiede una memorizzazione che lo raggiunga su ogni percorso. Un ricaricamento più stretto può selezionare byte di un riversamento intero allineato in modo naturale. L’intera memorizzazione contenente deve raggiungere il caricamento su tutti i percorsi, senza sovrascrittura parziale. Il suo scostamento di byte segue l’ordine dei byte della destinazione. Gli stessi controlli di origine si applicano ai valori memorizzati e alle condizioni di salto. Uno slot privato da solo non stabilisce il contenuto.

Quando questa prova fallisce, `LowToMedConverter::tryConvert` restituisce una diagnostica. La pipeline può riprovare dopo aver raccolto i fatti dei chiamati diretti, senza pubblicare un corpo parziale. Le chiamate dirette a `convert` sollevano ancora `LowToMedConversionError` sullo stesso fallimento. Una foglia che riserva spazio senza toccarlo deve rispettare gli stessi limiti di stack. Il calcolo dei suoi scostamenti di stack non conta come lettura di memoria e non stabilisce l’origine di un valore restituito.

Un salto condizionale o una caduta in linea retta verso un’altra procedura può terminare con una chiamata e un ritorno sintetici. Quella coppia non ha byte di istruzione alla destinazione. Per codice ELF classico senza frame, entrambe le procedure necessitano di simboli di ingresso indipendenti. La prova controlla l’operando di salto e entrambi i successori, qualsiasi prefisso in linea retta prima della destinazione, e le operazioni esatte di chiamata e ritorno. Un percorso che parte dall’ingresso del chiamante può anche cadere dopo istruzioni ordinarie. La coppia sintetica da sola non può stabilire il trasferimento.

# Contratti dei kernel Android GKI pubblicati

> Aggiornamento: per poll/epoll e stdio con buffer, vedere il [contratto attuale](../linux-network-contracts.md#poll-and-epoll-waits). Le note di questa pagina che limitano poll a timeout zero e GKI descrivono il sottoinsieme precedente.

NeverD dà priorità ai rami Android GKI pubblicati 5.10–6.18, prima delle altre varianti Linux. La richiesta sceglie esplicitamente il ramo:

```json
{"linux_kernel":{"gki":"android17-6.18"},"linux_files":{"files":[],"descriptor_limit":16}}
```

Il contratto API 28 del profilo Android nativo descrive gli import Bionic senza scegliere il kernel. GKI controlla i contratti implementati di `pidfd_open`, output vettoriale, orologi CPU di processo codificati e `ppoll` dei descrittori di processo con timeout zero. Non certifica né avvia un kernel completo e non deduce dispositivi, namespace, autorizzazioni o processi. I servizi non supportati si arrestano esplicitamente. Vedere la [politica GKI ufficiale](https://source.android.com/docs/core/architecture/kernel/gki-releases).

## Revisioni sorgente fissate

`LinuxGKIKernels.def` segue questi tag ufficiali `r1`, verificati il 2026-10-07. I commit immutabili forniscono `kernel/pid.c`, `include/uapi/linux/pidfd.h`, `arch/arm64/configs/gki_defconfig`, `kernel/fork.c`, `lib/iov_iter.c` e `fs/read_write.c`. I flag derivano da UAPI e controlli delle chiamate, non dal livello API Android o dal kernel host. Le fonti fissate degli orologi CPU sono riportate nella tabella seguente.

| Ramo richiesto | Tag pubblicato | Commit sorgente fissato | Flag ammessi | Import iovec |
| --- | --- | --- | --- | --- |
| `android12-5.10` | `android12-5.10-2026-07_r1` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/pid.c) | `PIDFD_NONBLOCK` (`0x800`) | [Copiare prima tutti i metadati](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/lib/iov_iter.c) |
| `android13-5.10` | `android13-5.10-2026-07_r1` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copiare prima tutti i metadati](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/lib/iov_iter.c) |
| `android13-5.15` | `android13-5.15-2026-09_r1` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copiare prima tutti i metadati](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/lib/iov_iter.c) |
| `android14-5.15` | `android14-5.15-2026-07_r1` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copiare prima tutti i metadati](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/lib/iov_iter.c) |
| `android14-6.1` | `android14-6.1-2026-09_r1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/pid.c) | `PIDFD_NONBLOCK` | [Copiare prima tutti i metadati](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/lib/iov_iter.c) |
| `android15-6.6` | `android15-6.6-2026-07_r1` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/pid.c) | `PIDFD_NONBLOCK` | [Percorso a buffer singolo](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/lib/iov_iter.c) |
| `android16-6.12` | `android16-6.12-2026-09_r1` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/pid.c) | `PIDFD_NONBLOCK` e `PIDFD_THREAD` (`0x80`) | [Percorso a buffer singolo](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/lib/iov_iter.c) |
| `android17-6.18` | `android17-6.18-2026-09_r1` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/pid.c) | `PIDFD_NONBLOCK` e `PIDFD_THREAD` | [Percorso a buffer singolo](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/lib/iov_iter.c) |

Queste revisioni definiscono il contratto. Nuove release o backport richiedono verifica dei sorgenti e regressioni. GKI insieme a `pidfd_open` dichiarato assente viene rifiutato prima del caricamento.

## Sottoinsieme dei descrittori di processo

Trap x64/AArch64 e `syscall` Bionic condividono `LinuxServices` e la tabella del carico. Contano i 32 bit bassi di PID/flag; flag sconosciuti e PID con segno non positivi restituiscono `EINVAL` prima dell’allocazione. L’array opzionale `tasks` è un catalogo fisso e chiuso delle altre attività guest vive:

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true},{"id":3000,"group_leader":false}]},"linux_files":{"files":[],"descriptor_limit":16}}
```

Il leader corrente PID 1000 è implicito anche con un array vuoto. Senza catalogo, la ricerca di altri target resta non supportata; un PID positivo valido esterno al catalogo dichiarato restituisce `ESRCH` prima dell’allocazione. Senza `PIDFD_THREAD`, un non-leader vivo restituisce `EINVAL` in 5.10–6.12 e `ENOENT` nel [`pidfd_prepare` 6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/fork.c). Con il flag ammesso, 6.12/6.18 aprono non-leader dichiarati. I flag sono controllati prima della ricerca.

Ogni voce richiede `id` intero in 1..2147483647 e `group_leader` booleano; massimo 4096 voci. Duplicati, campi extra, PID 1000 non-leader e cataloghi senza GKI sono rifiutati. Le priorità devono riferirsi al catalogo o al processo corrente. Il catalogo fisso è incompatibile con thread Android cooperativi (`thread_limit > 1`); creazione, raccolta, credenziali e traduzione dei namespace richiedono una gestione della durata propria.

`linux_files` è richiesto: file e pidfd condividono proprietà e limite. Si assegna il minimo numero libero; esaurimento: `EMFILE`, `close` lo libera, doppia chiusura: `EBADF`. I numeri degli stream standard chiusi sono riutilizzabili. Non si interrogano pidfd, filesystem o processi host.

Su pidfd validi, `read`/`write` danno `EINVAL` prima dei dati; `lseek` verifica l’origine e dà `ESPIPE`. `writev` importa prima metadati e verifica intervalli utente: `EFAULT` può precedere `EINVAL` della scrittura assente. Non legge né acquisisce dati. stdout/stderr usano lo stesso importatore versionato; vedere l’[ordine VFS](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/read_write.c).

5.10/5.15/6.1 copiano l’intero array iovec prima delle lunghezze: una negativa seguita da metadati inaccessibili dà `EFAULT`. Gli intervalli originali si verificano prima del limite, anche con un vettore. 6.6/6.12/6.18 verificano in sequenza e danno qui `EINVAL`; il buffer singolo viene limitato prima del controllo, il percorso multiplo conserva tutti gli intervalli originali. Le regole provengono da `copy_iovec_from_user`, `__import_iovec` e `import_ubuf`. Senza GKI resta la politica esistente a buffer singolo, senza inferire versioni.

Bionic converte errori raw negativi in `-1` ed `errno` locale al thread; il successo conserva `errno`. Mancano metadati per `fstat`. Polling bloccante, notifiche di uscita, segnali tramite pidfd, `pidfd_getfd`, `fcntl`, ioctl pidfs e attività non osservate restano non supportati. Un pidfd non implica scheduling o ciclo di vita.

## Sottoinsieme di polling con timeout zero

Selezionando GKI, `ppoll` raw x64/AArch64 e `syscall` variadico Bionic ammettono una timespec esplicitamente zero e una maschera temporanea dei segnali nulla. `linux_files.descriptor_limit` fornisce il limite guest RLIMIT_NOFILE; i 32 bit inferiori senza segno di `nfds` non possono superarlo. La tabella condivisa non indica disponibilità per pidfd vivi osservati, ignora descrittori negativi e restituisce `POLLNVAL` (`0x20`) per quelli chiusi. Ogni voce non nulla conta separatamente, duplicati inclusi. La disponibilità non osservata di altri tipi arresta esplicitamente l’esecuzione.

Copia e validazione del timeout precedono maschera e descrittori. Una maschera non nulla verifica dimensione a larghezza completa e intervallo leggibile prima del confine non supportato; una maschera nulla ignora la dimensione. Tutti i metadati sono importati prima della selezione o dell’output. Solo i campi `revents` di 16 bit sono scritti nell’ordine delle voci; un errore successivo conserva le scritture precedenti. Accessi misti nello stesso campo mantengono il confine condiviso della copia parziale non supportata. Anche un array vuoto verifica l’intervallo utente finale. La timespec zero non viene riscritta e può essere leggibile ma di sola lettura. La chiamata non legge né avanza l’orologio reale.

Le regole sono state verificate nelle otto versioni immutabili di `fs/select.c`: `ppoll`, `do_sys_poll`, `do_pollfd`, `poll_select_set_timeout` e `poll_select_finish`. La disponibilità dei pidfd vivi segue `pidfd_poll` in `kernel/fork.c` per le prime sei versioni e pidfs per le ultime due:

[5.10 fs/select.c](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/fs/select.c) · [6.18 fs/select.c](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/select.c) · [6.6 kernel/fork.c](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/fork.c) · [6.12 fs/pidfs.c](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/fs/pidfs.c) · [6.18 fs/pidfs.c](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/fs/pidfs.c)

Le notifiche di uscita e recupero variano per versione e restano fuori dal sottoinsieme di attività vive fisse. Attese bloccanti, maschere temporanee, segnali e wrapper Bionic `ppoll` con nome richiedono contratti propri.

## Lettura ed elenco degli attributi estesi

`linux_kernel.gki` o `linux_kernel.xattr_query_import` stabilisce l’ordine dei controlli per `getxattr`, `lgetxattr` e `fgetxattr`. `listxattr`, `llistxattr` e `flistxattr` non lo richiedono. Su x86-64 e arm64 sono disponibili le chiamate dirette, `syscall` e le sei funzioni Bionic omonime.

Aggiungere `extended_attributes` a un file normale in `linux_files.files`. Ogni voce di `queries` contiene `bytes_hex` o un `errno` positivo (1–4095). `list` restituisce i nomi visibili nell’ordine indicato, ciascuno terminato da NUL. Per un errore di elenco usare invece `list_errno`. Nell’esempio `user.kind` restituisce tre byte e l’elenco 22. La lettura di `user.hidden` si arresta per assenza di un risultato.

```json
{
  "linux_kernel":{"xattr_query_import":"target-before-name"},
  "linux_files":{"files":[{"path":"/fixture/attrs","bytes_hex":"616263",
    "extended_attributes":{
      "queries":[{"name":"user.kind","bytes_hex":"4100ff"},
                 {"name":"user.empty","bytes_hex":""},
                 {"name":"user.missing","errno":61}],
      "list":["user.kind","user.hidden"]}}]}
}
```

La dimensione zero restituisce la lunghezza necessaria. Se manca spazio si ottiene `ERANGE` senza alterare il buffer. Una lista o un valore vuoto restituisce zero. La ridenominazione conserva le osservazioni e la lettura conserva la posizione nel file. Restano esclusi gli altri oggetti, i collegamenti simbolici da seguire, `getxattrat` e le modifiche.

## Sottoinsieme degli orologi CPU di processo

Con GKI esplicito, `clock_gettime` accetta ID negativi codificati di processo PROF, VIRT e SCHED, interpretando i 32 bit bassi con segno. PID e tipo identificano un campione esplicito in `linux_time`. Il processo corrente è implicito; gli altri devono essere dichiarati leader di gruppo vivi nel catalogo chiuso prima di fornire un campione.

```json
{"linux_kernel":{"gki":"android17-6.18","tasks":[{"id":2000,"group_leader":true}]},"linux_time":{"advance_on_idle":true,"clocks":[{"id":1,"seconds":10,"nanoseconds":0},{"id":2,"seconds":3,"nanoseconds":4},{"id":-16006,"seconds":7,"nanoseconds":9}]}}
```

`-16006` è SCHED del PID 2000. PROF e VIRT sono indipendenti. Gli ID SCHED correnti 2, -6 (PID zero) e -8006 (PID 1000) condividono un campione; gli alias PROF sono -8/-8008 e VIRT -7/-8007. Alias duplicati vengono rifiutati anche a valori uguali. I secondi CPU sono non negativi e i nanosecondi normalizzati. L’avanzamento inattivo modifica solo gli orologi di parete 0, 1, 4 e 7; i campioni CPU restano fissi. L’esecuzione non deduce consumo CPU.

Il TID della stessa attività corrente identifica anche il suo gruppo, inclusi i thread Android cooperativi senza catalogo esterno. Un PID esterno assente dal catalogo chiuso o vivo ma non leader restituisce `EINVAL` prima dell’accesso alla destinazione. Catalogo omesso o campione mancante per un gruppo noto: arresto non supportato prima della copia. Tipi invalidi restituiscono `EINVAL`; campioni validi possono produrre `EFAULT` nella copia utente. I trap mantengono errori negativi; solo Bionic aggiorna errno e restituisce -1.

Le regole seguono `pid_for_clock`, `posix_cpu_clock_get`, il dispatcher e le definizioni degli ID di ogni revisione fissata:

| Ramo richiesto | Fonte degli orologi CPU di processo |
| --- | --- |
| `android12-5.10` | [b14525331e0d](https://android.googlesource.com/kernel/common/+/b14525331e0d5d335b037d6ed17d40424ed47b0a/kernel/time/posix-cpu-timers.c) |
| `android13-5.10` | [b9c8cb19d426](https://android.googlesource.com/kernel/common/+/b9c8cb19d426ec591e0a34dcc2d8638147e4ebc1/kernel/time/posix-cpu-timers.c) |
| `android13-5.15` | [0b6028f1f30d](https://android.googlesource.com/kernel/common/+/0b6028f1f30da3c2143bb40eee912c4974108e5c/kernel/time/posix-cpu-timers.c) |
| `android14-5.15` | [9938d39e2fe9](https://android.googlesource.com/kernel/common/+/9938d39e2fe99593abe347df3b82ea2f85c83d1d/kernel/time/posix-cpu-timers.c) |
| `android14-6.1` | [79480508eb1e](https://android.googlesource.com/kernel/common/+/79480508eb1eed09620f1cd5484dbfa4a677d0a9/kernel/time/posix-cpu-timers.c) |
| `android15-6.6` | [5556e039c32f](https://android.googlesource.com/kernel/common/+/5556e039c32fa02b239611dc8e5ebb958a7f12e1/kernel/time/posix-cpu-timers.c) |
| `android16-6.12` | [894a317b5382](https://android.googlesource.com/kernel/common/+/894a317b5382555614ef2be7a79cca79083c6cf2/kernel/time/posix-cpu-timers.c) |
| `android17-6.18` | [bab5f6aca819](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-cpu-timers.c) |

`init/Kconfig` delle versioni fissate abilita i timer POSIX per impostazione predefinita; i defconfig GKI non li disabilitano. Vedere [6.18 init/Kconfig](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/init/Kconfig).

La distinzione FD e il routing CPU seguono anche il [dispatcher 6.18](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/kernel/time/posix-timers.c) e le [definizizioni degli ID](https://android.googlesource.com/kernel/common/+/bab5f6aca819542b9dd13a70d3c62271e81b8e85/include/linux/posix-timers_types.h) fissati. Gli orologi FD restano esclusi. Gli orologi CPU codificati per thread seguono la durata dei thread locali. L’ID 3 indica il thread chiamante. Il catalogo è un’osservazione guest fissa; autorizzazioni, namespace, vita del processo e contabilità CPU richiedono contratti propri.

## Copia tra file ordinari

Android 16 su 6.12 e Android 17 su 6.18 supportano `F_CREATED_QUERY` (1028) e `F_DUPFD_QUERY` (1027). La prima richiesta verifica se quell’apertura ha creato il file; la seconda confronta se due descrittori condividono lo stesso oggetto aperto. Le versioni fissate precedenti restituiscono `EINVAL` su un descrittore ordinario e `EBADF` su un handle `O_PATH`. Un descrittore chiuso restituisce `EBADF` su ogni versione. Entrambe le richieste richiedono una selezione GKI esplicita per un descrittore vivo.

Per i file di memoria anonimi, tutte e otto le versioni accettano `MFD_CLOEXEC` e `MFD_ALLOW_SEALING`. `MFD_EXEC`, `MFD_NOEXEC_SEAL` e `F_SEAL_EXEC` richiedono una GKI selezionata. Fino a 6.1 questi flag restituiscono `EINVAL`. Da 6.6 a 6.18 il modello usa `vm.memfd_noexec=0`. La modalità predefinita è `0777`. `MFD_NOEXEC_SEAL` sceglie `0666` e inizia solo con `F_SEAL_EXEC`. Combinarlo con `MFD_EXEC` restituisce `EINVAL`. Aggiungere `F_SEAL_EXEC` a un file con bit di esecuzione sigilla anche riduzione, crescita, scrittura e scrittura futura. Questi bit riguardano solo le operazioni su metadati e dati.

In un’apertura ordinaria, `O_NOFOLLOW` su un collegamento simbolico finale restituisce `ELOOP`. Aggiungere `O_DIRECTORY` dà `ENOTDIR`, e la creazione esclusiva restituisce `EEXIST`. I file di memoria e le directory condividono `O_NONBLOCK` tra i duplicati e omettono `O_NOCTTY` all’apertura.

`openat2` accetta `RESOLVE_CACHED` su tutte e otto le versioni. Da 6.1, `O_CREAT | O_DIRECTORY` restituisce `EINVAL`. I profili precedenti non modellano questa modalità di creazione. Fino a 6.12, il controllo dei flag azzera il bit interno 26. 6.18 lo rifiuta come flag sconosciuto.

Con `O_PATH` (`0x200000`), `open` e `openat` conservano solo i flag di percorso, directory, non seguimiento e chiusura all’esecuzione. `O_NOFOLLOW` vale `0x8000` su arm64 e `0x20000` su x86-64. Il descrittore di percorso può servire da base di directory o tenere un collegamento finale dichiarato. Interrogarlo produce `POLLNVAL`. Tutte e otto le versioni fissate includono quel bit in ogni maschera di risultato `pselect6`.

Per gli ospiti LP64, `fallocate` usa la chiamata di sistema 285 su x86-64 e 47 su arm64. I profili nativi API 28 possono usare `fallocate` o `fallocate64` per riservare o rilasciare intervalli nei file di memoria tracciati.

Per gli ospiti LP64, `sendfile` usa la chiamata di sistema 40 su x86-64 e 71 su arm64. `copy_file_range` usa rispettivamente 326 e 285. Entrambi condividono gli [scostamenti dei file Linux e le prenotazioni di scrittura](process-emulation.md#explicit-memory-files). I profili nativi API 28 accettano anche `sendfile` e `sendfile64` per nome. Usare `syscall` o una trap grezza per `copy_file_range`.

## Verifica e copertura futura

`LinuxPIDFDTests.cpp` esegue ELF indipendenti x64/AArch64 O0/O2 per otto rami e trasporti disponibili: flag, tabella condivisa, limiti/riuso, ordine degli errori, metadati inaccessibili, limite/intervalli originali, cataloghi omessi/chiusi, non-leader e ricerca prima dell’esaurimento. `AndroidSyscallTests.cpp` ripete proprietà raw/Bionic, ricerca ed errno nei sei profili O0/O2 con rilocazioni ordinarie, Android packed e RELR. Sorgenti ed esecuzioni provano il sottoinsieme; non esiste evidenza di avvio nativo di ogni immagine GKI fissata. Estendere Linux servizio per servizio conservando versioni, configurazioni e osservazioni.

I casi CPU verificano identità, ordine dell’output, tipi indipendenti, campioni espliciti e separazione dall’avanzamento di parete. `AndroidTimeTests.cpp` verifica output nominati/raw e sentinelle; il syscall cooperativo verifica l’alias del TID corrente non leader.

`ZeroTimeoutPollRetainsReadinessAndOrderedCopies` verifica chiamate raw O0/O2 di otto GKI: descrittori vivi, negativi e chiusi, duplicati, riduzione degli argomenti, ordine timeout/maschera, timespec zero di sola lettura, import completo prima della disponibilità e primi `revents` conservati dopo un errore successivo. `ZeroTimeoutPollKeepsUnobservedBoundaries` mantiene i confini ignoti di kernel, limiti, maschere, attese e disponibilità. Android `ReleasedGKIZeroTimeoutPollSharesRawAndBionicResults` verifica tabella condivisa e proprietà di errno in sei profili di confezionamento.

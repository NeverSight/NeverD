**Sprachen**: [English](../process-emulation.md) | [简体中文](../zh-CN/process-emulation.md) | [繁體中文](../zh-TW/process-emulation.md) | [日本語](../ja/process-emulation.md) | [한국어](../ko/process-emulation.md) | [Français](../fr/process-emulation.md) | [Deutsch](process-emulation.md) | [Español](../es/process-emulation.md) | [Italiano](../it/process-emulation.md) | [Русский](../ru/process-emulation.md) | [العربية](../ar/process-emulation.md)

> Aktualisierung: Für poll/epoll und gepuffertes stdio gilt der [gemeinsame Vertrag](../linux-network-contracts.md#poll-and-epoll-waits). Die Einschränkungen dieser Seite auf Zeitlimit null und GKI beschreiben die frühere poll-Teilmenge.

[← Dokumentationsindex](README.md)

# Gastprozess-Emulation

`neverd emulate` führt ein Image unter einem expliziten Gastbetriebssystemprofil aus. CPU-Transport, Image-Parsing, Prozesseinstieg und OS-Dienste haben getrennte Zuständigkeiten. `NEVERD_ENABLE_CPU_EMULATION=ON` aktiviert die Funktion; Treiberemulation schließt sie ebenfalls ein.

Das erste Profil `linux-elf64-v1` führt x64-/AArch64-ELF-`ET_EXEC` sowie selbstrelokierende statische PIE-`ET_DYN` auf CPL3 beziehungsweise EL0 aus. Es lädt echte ELF-Segmente, erstellt den initialen Stack, setzt die Ausführung in begrenzten Quanten fort und verarbeitet explizite Linux-Systemaufrufe. Dies ist ein freistehendes Prozessmodell, keine vollständige Linux-Distribution und keine Zusage für beliebige libc-Binaries. Dynamisches Linken, Signale, Threads, Dateisysteme und nicht unterstützte Dienste schlagen ausdrücklich fehl.

<!-- i18n-section: cli-sdk -->

## CLI und SDK

```bash
neverd emulate guest.elf --profile=linux-elf64-v1 \
  --options='{"backend":"auto","arguments":["guest","argument"],"environment":["MODE=test"],"instruction_limit":100000}'
neverd emulate guest.elf --profile=linux-elf64-v1 --options-file request.json -o report.json
```

Mit `--options-file` statt `--options` wird eine JSON-Anfrage aus einer Datei gelesen. Mit `-o` landet der Bericht auch bei einem Gastfehler oder unvollständiger Ausführung in der angegebenen Datei statt auf der Standardausgabe. Fehler bei der Anfrage oder beim Schreiben liefern den Status 1.

Passende Linux-Hosts wählen KVM, passende Windows-Hosts WHP; andere Host-/Gast-ISA-Kombinationen verwenden Unicorn. Mit `auto` wird die Hardware-Virtualisierung des Hosts bevorzugt. Kann der Host sie nicht bereitstellen (kein Gerätezugriff, ältere API, fehlende Fähigkeit oder nicht mitgebaut), läuft dieselbe Anfrage auf Unicorn, und `backend_selection_reason` nennt das nicht verfügbare Backend und den Grund. Ein ausdrücklich gewähltes Backend wird nie ersetzt: Ist es nicht verfügbar, ist das der Fehler. Auch unter Windows bleibt das Gastmodell Linux. Die [CPU-Ausführung](cpu-execution.md) beschreibt Befehlsumfang und Grenzen.

Das Linux-Profil führt den Checked-User-Vertrag des Befehlssatzes des Images aus; ein `execution_contract`, das einen anderen Vertrag nennt, wird abgelehnt, bevor Gastcode läuft. Gast-`CPUID`, `RDTSC` und `RDSSP` lesen den [Checked-User-Prozessor](cpu-execution.md), sodass eine C-Bibliothek auf jedem Backend ihre SSE2-Basispfade wählt.

Das CLI schreibt genau einen JSON-Bericht. Rückgabecode 0 bedeutet, dass der Gast zurückgekehrt ist oder sich mit Status 0 beendet hat, 2 steht für einen Gast-Exitstatus ungleich 0, 3 unvollständige Ausführung (einschließlich Fehlern und Limits) und 1 ungültige Einrichtung/API. Der tatsächliche Gaststatus steht in `exit_status`. Der additive C-Einstieg [`neverd_emulate_process_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) erwartet Sitzung, nicht leeren Eingabepfad, explizites Profil und optionale JSON-Optionen. Ergebnis mit `neverd_free_string` freigeben; NULL bedeutet Setupfehler und `neverd_last_error` liefert Details. Gastfehler oder Ressourcenstopps ergeben trotzdem einen Bericht. Ein geladenes Analyse-Image wird weder benötigt noch verändert.

[`neverd_elf_dependencies_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) meldet, was das dynamische Linken einer ELF-Datei unter Linux verlangt, ohne sie zu laden oder auszuführen: ihre Architektur, ihren `PT_INTERP`-Pfad oder null und ihre `DT_NEEDED`-Namen in Dateireihenfolge. Ein Aufrufer löst diese Namen nach eigenen Regeln auf und liefert die Dateien über `linux_files`; die Engine liest keine andere Datei. Namen, die kein gültiges UTF-8 sind, schlagen fehl, da der Interpreter sie Byte für Byte öffnet. Python bietet es als `Session.elf_dependencies`.

```python
report = session.emulate_process(
    "guest.elf", "linux-elf64-v1",
    '{"backend":"unicorn","arguments":["guest"],"environment":[]}',
)
output = bytes.fromhex(report["stdout_hex"])
```

<!-- i18n-section: options-results -->

## Optionen und Ergebnisse

Das JSON-Objekt für die Optionen darf 64 KiB Metadaten und insgesamt 34880 KiB enthalten. Bei geprüften Android-DEX-Abbildern und Protokollschreibvorgängen, regulären Linux-Dateien, Standardeingabe und Offline-TCP/UDP-Daten zählen zwei Hexadezimalzeichen je Byte nicht zu den Metadaten. TCP und UDP teilen sich 1 MiB dekodierter Nutzdaten. Gegenstellenadressen und der Mehraufwand für JSON-Escapes zählen als Metadaten. Unbekannte/null-Felder, falsche Typen, eingebettete NULs und nichtpositive Limits werden abgelehnt.

| Option | Standard | Vertrag |
|---|---|---|
| `backend` | `auto` | `auto`, `unicorn`, `kvm` oder `whp` |
| `arguments` | Eingabedateiname | Vollständiges argv einschließlich argv[0]; leer wählt den Standard |
| `environment` | `[]` | Explizite Gaststrings; Hostumgebung wird nie übernommen |
| `instruction_limit` | 100000 | Gemeinsame Zahl zugelassener Instruktionsversuche |
| `event_limit` | 10000 | Systemaufrufereignisse, vor der OS-Behandlung belastet |
| `timeout_microseconds` | 5000000 | Monotone Deadline ab Ende des Prozess-Setups |
| `memory_limit` | 67108864 | Budget für physischen/gemappten Speicher |
| `stack_size` | 1048576 | Seitenausgerichteter Stack innerhalb des Budgets |
| `output_limit` | 1048576 | Zusammengefasste stdout/stderr-Bytes |
| `instruction_quantum` | 1024 | Zulassungsintervall bis zur Rückgabe an die Runtime |
| `linux_kernel` | Nicht angegeben | Expliziter GKI-Zweig, fester Gastaufgabenkatalog, deklarierte uname-Identität oder beobachtete fehlende Kernelschnittstellen |
| `linux_priority` | Nicht angegeben | Explizite Nice-Werte je Task und Aufruferrechte für rohe Linux-Prioritätsdienste |

`schema_version` ist 1. Der Bericht enthält Profil, Architektur, ausgewähltes Backend samt Grund, `stop_reason`, nullable `exit_status`, Diagnose, Ein-/aktuellen PC, Zähler, Service-Aufzeichnungen und letzten typisierten CPU-Ausgang. Adressen, syscall-Nummern, Registerargumente und rohe Rückgabebits sind Hex-Strings **ohne** `0x`; `stdout_hex`/`stderr_hex` erhalten NUL und ungültiges UTF-8. Ein null syscall-Ergebnis bedeutet keine modellierte Rückgabe (etwa Exit oder nicht unterstützte Anfrage), nicht erfolgreiche Null.

<!-- i18n-section: linux-semantics -->

## Semantik des Linux-Profils

`writev` nutzt diese Ausgaben auf x64/ARM64 und über Android Bionic. Vor der Ausgabe importiert es bis zu 1024 Gast-`iovec`-Einträge, lehnt negative Längen mit `EINVAL` ab, prüft die Benutzerbereiche und wendet die seitenorientierte Linux-Transfergrenze an. Ungültige Deskriptoren liefern vor dem Vektorzugriff `EBADF`; unlesbare Metadaten liefern `EFAULT` ohne Ausgabe. Ein späterer Datenfehler erhält das kopierte Präfix. Das Budget umfasst vor Veröffentlichung den ganzen Vektor und beide Streams. `write` und `writev` nutzen die unteren 32 Deskriptorbits; auch die Anzahl folgt dem 32-Bit-Import von Linux. Nur Bionic wandelt rohe negative Fehler in `-1` und `errno` um. `LinuxOutputNativeTests` führt zehn eigene Fälle auf Host-Linux mit regulären Dateiumleitungen aus; modellierte x64/ARM64-Fälle prüfen zusätzlich Budgets. Siehe den [Linux-Importvertrag](https://github.com/torvalds/linux/blob/v6.12/lib/iov_iter.c).

Die OS-Policy verwendet dekodierte Program-Header des vorhandenen ELF-Loaders. Sie prüft ABI-Tags, Segmentausrichtung, gemappte Program-Header-Tabellen und User-Adressgrenzen. Ein Mapping-Plan prüft Bereiche, Rechte, Überlappungen und Budget vor der Allokation und veröffentlicht nur einen vollständig vorbereiteten privaten Adressraum. Dateiseiten-Präfix/-Reste bleiben erhalten, BSS wird genullt, Segmentrechte werden beachtet und Stack-Guard-Lücken reserviert. Überlappende Seitenlayouts und widersprüchliche Header werden abgelehnt statt erraten.

Statische PIEs erhalten einen deterministischen Load Bias von mindestens `0x40000000`, erhöht für größere `PT_LOAD`-Ausrichtung. Gemappte Segmente, Eintritts-PC und `AT_PHDR`/`AT_ENTRY` verwenden denselben Bias; ursprüngliche Program-Header-Werte bleiben unverändert und `AT_BASE` bleibt ohne Interpreter null. Gemappt werden Originaldateibytes, keine Analyse-Pointer-Fixups; der Gast muss Relokationen und Initialisierung selbst ausführen. Der Loader dekodiert `PT_DYNAMIC` aus begrenzten Originaldatei-Datensätzen, unabhängig von Section-Headers. Falls vorhanden, muss die Tabelle lesbar, terminiert und höchstens 4096 Einträge lang sein. Ein Programm mit `PT_INTERP` startet über diesen Interpreter, der eine `linux_files`-Katalogdatei unter genau dem genannten Pfad sein muss; das Modell liest keinen Hostpfad und bringt keinen eigenen dynamischen Linker mit. Der Interpreter muss ein `ET_DYN`-Image derselben Architektur ohne eigenes `PT_INTERP` sein. Er wird an der ersten mmap-Adresse `0x100000000`, ausgerichtet für seine Segmente, abgebildet und wie bei Linux' [`load_elf_binary`](https://github.com/torvalds/linux/blob/v6.12/fs/binfmt_elf.c) mit diesem Bias als `AT_BASE` betreten; `AT_PHDR` und `AT_ENTRY` des Programms bleiben im Hilfsvektor, und der Program Break folgt dem Programm. Die Abhängigkeiten lädt der Interpreter über den Katalog; ohne `PT_INTERP` werden externe Abhängigkeits-, Filter- und Audit-Tags weiter abgelehnt, da niemand sie laden würde.

Der initiale Stack enthält ausgerichtetes argc/argv/envp/auxv sowie PHDR/PHENT/PHNUM, Entry, Seitengröße und Identitätswerte. Modellierte PID/TID/UID/GID sind 1000. `AT_RANDOM` enthält für reproduzierbare Ausführung die ersten 16 Bytes des Eingabe-SHA-256; das ist eine deterministische Modellpolicy, keine kryptografische Entropie. Auf x64 ist `AT_HWCAP` das CPUID-Leaf-1-EDX des Checked-User-Prozessors, wie Linux es meldet; `AT_HWCAP2` und die AArch64-Werte sind null. Ein vDSO gibt es nicht.

Implementiert sind `write`, `writev`, `exit`, `exit_group`, `getpid` und `gettid`, `mmap`, `mprotect`, `munmap`, `brk`, mit getrennten Nummern für [x64](https://github.com/torvalds/linux/blob/master/arch/x86/entry/syscalls/syscall_64.tbl) und [ARM64](https://github.com/torvalds/linux/blob/master/include/uapi/asm-generic/unistd.h). Ein zurückkehrendes x64-SYSCALL setzt RCX/R11-Clobber, RAX und den nächsten PC. ARM64 nutzt x8 als Nummer und x0 als Ergebnis. Unbekannte Aufrufe stoppen als `unsupported_service`; Host-system calls werden nie ausgeführt.

Implementiert sind außerdem `set_tid_address`, `set_robust_list`, `prlimit64` und `getrandom`. `set_tid_address` speichert das Wort und liefert die TID des Aufrufers; `set_robust_list` akzeptiert nur den 24-Byte-LP64-Kopf und liefert sonst `EINVAL`. Beendet sich eine Task einer Workload mit mehreren Threads, wird ihr `clear_child_tid`-Wort genullt und ein Fehler wie unter Linux ignoriert; hält die Robust-Liste noch einen Futex oder eine ausstehende Sperre, stoppt die Workload, weil der Owner-died-Durchlauf nicht modelliert ist. `prlimit64` sucht die Task per ID (sonst `ESRCH`), prüft die Ressource (`EINVAL` ab 16) und kopiert dann das alte Limit: `RLIMIT_STACK` ist die feste, nie wachsende `stack_size`-Abbildung, `RLIMIT_NOFILE` ist `linux_files.descriptor_limit`. Andere Ressourcen und jedes Setzen eines Limits stoppen als nicht unterstützt. `getrandom` prüft seine Flags wie Linux, begrenzt die Länge auf die Übertragungsgrenze und prüft vor dem Kopieren den ganzen Bereich; ein Fehler nach kopierten Bytes liefert dieses Präfix. Die Bytes stammen aus einem deterministischen Modellstrom: Block N ist der SHA-256 des Eingabe-SHA-256, gefolgt von N als 64-Bit-Little-Endian-Ganzzahl. Wie `AT_RANDOM` ist dies ausdrücklich reproduzierbare Modellentropie, kein kryptografischer Zufall, und keine Anfrage blockiert. Siehe die Linux-Implementierungen von [getrandom](https://github.com/torvalds/linux/blob/v6.12/drivers/char/random.c), [prlimit64](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c) und der [Robust-Liste](https://github.com/torvalds/linux/blob/v6.12/kernel/futex/core.c).

Unter Linux und Android liefert `getppid` den Wert von `linux_files.dynamic_proc.parent_pid`. `prctl` kopiert mit `PR_SET_NAME` bis zu 15 Bytes für den Threadnamen. `PR_GET_NAME` schreibt 16 Bytes und füllt mit Nullen auf. Der Anfangsname stammt aus `dynamic_proc.name`. Neue Threads erben den aktuellen Namen des erzeugenden Threads. `/proc/thread-self/comm` zeigt den eigenen Namen. `get_robust_list` schreibt für eine lokale TID zuerst die Größe 24 und dann den Zeiger auf den Listenkopf, jeweils als 64-Bit-Wert. TID 0 steht für den Aufrufer.

`getresuid` und `getresgid` schreiben die reale, effektive und gespeicherte ID in dieser Reihenfolge als 32-Bit-Werte. Alle drei sind 1000. Ein Fehler lässt frühere Schreibvorgänge bestehen. In `linux_files.dynamic_proc` liefern `groups`, `process_group_id` und `session_id` die Werte für `getgroups`, `getpgid`/`getpgrp` und `getsid`. Eine leere Liste schließt zusätzliche Gruppen aus. Fehlt die angefragte Angabe, hält die lokale Abfrage an. Unter arm64 fragt `getpgid(0)` die eigene Prozessgruppe ab. Bionic bietet `getpgrp()` auf beiden Architekturen an.

Die Pfadsuche beginnt an der Wurzel, im Arbeitsverzeichnis oder, soweit unterstützt, bei einem Verzeichnisdeskriptor. Für jedes durchlaufene Verzeichnis mit bekannten Metadaten gelten die Rechte der ersten passenden Klasse (Eigentümer, primäre oder zusätzliche Gruppe, sonstige Benutzer). Fehlt das Suchrecht, wird auch bei fehlender nächster Komponente `EACCES` zurückgegeben. Relative Pfade prüfen die Vorfahren des Startverzeichnisses nicht erneut.

Statische `PT_TLS`-Vorlagen werden als Loader-Fakten validiert: genau eine Vorlage, begrenzte Datei-/Speicherbereiche, passende Ausrichtung und lesbare initialisierte Bytes. Der Gaststart allokiert und initialisiert TLS-Blöcke und setzt den Thread-Pointer; das Linux-Modell erfindet kein libc-spezifisches TCB oder DTV. Compiler-erzeugtes local-exec TLS in freestanding Programmen wird damit unterstützt. Dynamisches TLS richtet ein geladener Interpreter selbst ein; OS-Threads bleiben außerhalb des Umfangs.

Auf x64 unterstützt `arch_prctl` `ARCH_SET_FS`, `ARCH_GET_FS`, `ARCH_SET_GS` und `ARCH_GET_GS`. Set akzeptiert eine User-Basis auch ohne Mapping; spätere Dereferenzierungen prüfen weiterhin Rechte. Kernel-Basen liefern Gast-`EPERM`, ungültige Get-Ziele Gast-`EFAULT`, ohne CPU-Fault. Andere Operationen schlagen ausdrücklich fehl. ARM64 installiert `TPIDR_EL0` mit `MSR`; `MRS`, FS/GS-Speicherzugriffe und Kontextwiederherstellung erhalten Thread-Pointer über Quanten und Backend-Eintritte. Das implementiert keinen Scheduler.

Deskriptor 1 und 2 sind virtuelle Byte-Senken. `write` prüft lesbare User-Seiten, liefert bei später unzugänglicher Seite das lesbare Präfix und `EFAULT`, wenn kein Byte lesbar ist. Ein falscher Deskriptor ergibt `EBADF`; auch ein Null-Byte-write prüft den Benutzeradressbereich, benötigt aber keine abgebildete Seite und liest keine Daten. Linux-Pipe-Atomicität oder Dateien werden nicht modelliert. Das Ausgabelimit stoppt vor Veröffentlichung eines zu großen Schreibvorgangs.

Anonyme Speicherdienste nutzen denselben Prozessadressraum und dasselbe physische Budget wie Image und Stack. `mmap` akzeptiert `MAP_PRIVATE | MAP_ANONYMOUS`, optional mit `MAP_FIXED` und den von Linux für private Abbildungen ignorierten `MAP_DENYWRITE` und `MAP_NORESERVE`, mit gewöhnlichem `PROT_NONE`, `PROT_READ`, `PROT_READ | PROT_WRITE`, `PROT_READ | PROT_EXEC` oder lesbarem RWX. Freie, seitenausgerichtete Hinweise werden übernommen; sonst beginnt die Lückensuche bei `0x100000000`, danach bei der niedrigsten Benutzeradresse und unter Erhalt der Stack-Schutzbereiche. Das deterministische Verfahren emuliert kein Linux-ASLR. Neue Seiten sind unabhängig und nullinitialisiert; teilweises Entfernen kann nicht fixierte Seiten freigeben. CPU-Projektionen oder gehaltene Backing-Views können entfernte Allokationen bis zum Ende ihrer eigenen Lebensdauer erhalten.

Längen werden auf Seiten aufgerundet. `munmap` toleriert Lücken und wiederholtes Entfernen; `mprotect` ändert das gemappte Präfix und liefert an einer Lücke `ENOMEM`. `PROT_NONE` erhält Allokation und Bytes, verweigert aber Gastzugriffe. Der rohe `brk`-Aufruf liefert bei Erfolg die angeforderte Bytegrenze, sonst die alte Grenze, nicht die Null/Minus-eins-Konvention des libc-Wrappers. Die anfängliche Grenze ist das seitenausgerichtete Image-Ende. Wachstum berücksichtigt andere Mappings und das Budget; Schrumpfen erhält Bytes der verbleibenden Teilseite. Regeln und Fehlerpriorität folgen den Linux-Diensten für [Mapping](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c) und [Schutz](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c).

`MAP_FIXED` liefert für einen Bereich jenseits des Benutzerbereichs `ENOMEM`, dann für eine nicht ausgerichtete Adresse `EINVAL` und unter `0x10000` `EPERM` und ersetzt das dort Abgebildete erst, wenn alle anderen Prüfungen bestanden sind. Ersetzte Seiten gelten für das Speicherbudget als freigegeben; ein Ersatz, der es dennoch überschreiten würde, liefert `ENOMEM` und behält sie, wie Linux sie behält, wenn seine Adressraumgrenze ablehnt. Scheitert danach die Allokation der neuen Seiten, bleibt der Bereich unabgebildet. Das Ersetzen des Stacks, seiner Guards, eines Geräts oder eines GPU-Objekts stoppt. Eine private Abbildung einer Katalogdatei kopiert beim Anlegen ihre Bytes: Dateiinhalt bis zum Dateiende, Nullen bis zum Ende der letzten Seite und kein Zugriff auf Seiten ganz hinter dem Ende, die unabhängig von späterem Schutz unzugänglich bleiben (Linux löst beim Zugriff SIGBUS aus). `MAP_FIXED` und `munmap` ersetzen solche Seiten, wie es ein dynamischer Linker tut, wenn er den ganzen Bereich einer Bibliothek und dann jedes Segment darüber abbildet. Ein nicht ausgerichteter Offset ergibt `EINVAL`, bevor der Deskriptor gesucht wird. Nach der Platzierung ergibt eine letzte Seite jenseits des größten Dateioffsets `EOVERFLOW`; danach muss die Datei lesbar sein, daher ergibt ein als Pipe deklarierter Ausgabestrom `EACCES`, und ein als Pipe deklarierter Eingabestrom, ein Verzeichnis, ein epoll- oder ein Prozessdeskriptor hat keine Abbildung (`ENODEV`). Das Abbilden einer beschreibbaren Speicherdatei, eines Geräts, einer proc-Datei, eines Sockets oder eines nicht deklarierten Standardstroms stoppt, ebenso `madvise(MADV_DONTNEED)` auf Dateiseiten. `pread64` liest am Offset, ohne den Cursor zu bewegen: ein negativer Offset ergibt `EINVAL`, eine Pipe `ESPIPE`, ein Verzeichnis `EISDIR`. `ptrace(PTRACE_TRACEME)` macht den Elternprozess einmal zum Tracer der Task und liefert danach `EPERM`, wie bei einem nicht unter einem Debugger gestarteten Programm; ein späterer Signal-Stopp einer verfolgten Task wartet auf ihren Tracer, der nicht modelliert ist, daher stoppt die Zustellung eines anderen Signals als SIGKILL. Andere ptrace-Anfragen stoppen. Siehe die Linux-Implementierungen von [mmap](https://github.com/torvalds/linux/blob/v6.12/mm/mmap.c) und [ptrace](https://github.com/torvalds/linux/blob/v6.12/kernel/ptrace.c).

`futex` wird beantwortet, solange der Aufrufer die einzige Task seines Prozesses ist, wie in jedem rohen Linux-Prozess hier, nach [`kernel/futex`](https://github.com/torvalds/linux/tree/v6.12/kernel/futex). Für Befehle mit Zeitlimit wird dieses zuerst kopiert und geprüft (`EFAULT`, `EINVAL`); `FUTEX_CLOCK_REALTIME` mit einem Befehl, der auf dieser Uhr kein Zeitlimit misst, oder ein unbekannter Befehl ergibt `ENOSYS`; eine leere Bitmenge oder ein nicht ausgerichtetes Wort ergibt `EINVAL`, ein Wort jenseits des Benutzerbereichs `EFAULT`. Ein Wecken findet dann keinen Wartenden und liefert 0; ein geteiltes Wecken braucht zuvor seine Seite (`EFAULT`), ein privates nicht. Ein Warten liest das Wort (`EFAULT`) und liefert `EAGAIN`, wenn es abweicht; stimmt es überein, würde der Aufrufer schlafen, ohne dass eine andere Task ihn weckt, daher stoppt der Lauf, ebenso bei einem Warten mit Zeitlimit. Requeue-, Wake-Op- und Prioritätsvererbungsbefehle, die auf andere Tasks wirken, stoppen, ebenso jeder Futex, solange ein Android-Gast mehr als eine Task hat.

Gemeinsame Mappings gewöhnlicher Dateien und anonymen Speichers, abwärts wachsender Speicher, große Seiten, Speichersperren, Schutzschlüssel, reine Ausführungs-/Schreibrechte und weitere Flags sind ausdrücklich nicht unterstützt. Sie stoppen vor veröffentlichten Effekten oder erfundenen Rückgabewerten. Normale Bereichs-, Längen- und Ausrichtungsfehler innerhalb der unterstützten Teilmenge liefern Gastfehler und erlauben die Fortsetzung. Kein Gastzeiger oder Mapping-Auftrag wird an das Host-OS weitergereicht.

Für Linux LP64 und native Android-Prozesse beträgt die Gastseitengröße standardmäßig 4096 Byte. AArch64 erlaubt auch 16384 und 65536 Byte. ELF-Segmente, Gerätemappings und Angaben zur Seitenresidenz müssen dazu passen. KGSL setzt 4096 Byte voraus.

```json
{"linux_kernel":{"page_size":16384}}
```

`sched_yield` gibt 0 zurück. Eine einzelne Linux-Gastaufgabe läuft sofort weiter. Bei Android API 28 schreiben der direkte Systemaufruf, `syscall` und die gleichnamige Bionic-Funktion zuerst das Ergebnis zurück. Danach läuft der nächste ausführbare Gastthread oder, wenn kein anderer bereit ist, der Aufrufer. Das gemeinsame Befehlsbudget bleibt erhalten.

Die optionalen Objekte `linux_kernel.cpu` und `linux_kernel.sysinfo` liefern Gastwerte für `getcpu`, `sched_getaffinity`, `sysinfo` und Bionic. Im Beispiel sind sechs CPUs online. Die anfängliche Maske lässt CPU 2 und 3 zu. Für `sched_setaffinity` ordnet `allowed_cpus` jeder zulässigen aktiven CPU einen NUMA-Knoten zu. Neue Threads übernehmen die Maske ihres Erzeugers und ändern sie danach unabhängig. Fällt die aktuelle CPU aus der Maske, wechselt der Thread zur kleinsten erlaubten CPU-ID. Die Werte stammen nicht vom Host.

```json
{"linux_kernel":{
  "cpu":{"current":3,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0},
                         {"cpu":5,"node":1}]},
  "sysinfo":{"uptime":2700,"loads":[32768,65536,98304],
             "totalram":8589934592,"freeram":1073741824,
             "sharedram":4194304,"bufferram":67108864,
             "totalswap":2147483648,"freeswap":1073741824,
             "procs":143,"totalhigh":0,"freehigh":0,"mem_unit":1}
}}
```

Für `rseq` (x86-64 334, arm64 293) trägt `prepare_linux_process.py` bei `CONFIG_RSEQ=n` den Aufruf als fehlend ein. Ohne Nachweis bleibt die Verfügbarkeit offen. Für einen aktiven Aufruf benötigt jeder Thread eine eigene Registrierung. Geben Sie `linux_kernel.cpu` und `linux_kernel.rseq` mit `abi` und `clear_on_register` an. GKI bis 6.1 verwendet `cpu_id`, ab 6.6 `extended`. Für `extended` und `v2` braucht `mm_cids` eine Zuordnung je zulässiger CPU. Eine Migration aktualisiert den Bereich. Muss eine kritische Sequenz unterbrochen werden, endet der Lauf mit `unsupported_service`. [Beispiel und Ausrichtung](../process-emulation.md).

```json
{"linux_kernel":{
  "cpu":{"current":2,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0}]},
  "rseq":{"abi":"extended","clear_on_register":true,
          "mm_cids":[{"cpu":2,"mm_cid":1},{"cpu":3,"mm_cid":0}]}
}}
```

Die optionale Eingabe `linux_kernel` erfasst ausdrücklich beobachtete fehlende Kernelschnittstellen. Ein Fixture ohne `pidfd_open`-Implementierung verwendet beispielsweise:

```json
{"linux_kernel":{"unavailable_syscalls":["pidfd_open"]}}
```

Der ausgewählte rohe Aufruf liefert wie ein fehlender Kerneleinstieg -ENOSYS vor der Argumentprüfung und erzeugt weder Deskriptoren noch Änderungen im Gastspeicher. Bionics `syscall`-Wrapper behält seine übliche -1/errno-Umsetzung bei. Ohne Eingabe oder mit leerer Liste bleibt die bisherige Nichtunterstützung dieser Schnittstelle bestehen; andere unbekannte Aufrufe werden nicht in ENOSYS umgewandelt. Zulässig sind `pidfd_open`, `rseq`, `close_range`, `epoll_pwait2`, `statx` und `faccessat2`; unbekannte Namen, Duplikate und falsche Typen werden abgelehnt. Eine C-Bibliothek registriert rseq beim Start und läuft nach ENOSYS ohne es weiter, wie auf einem Kernel ohne `CONFIG_RSEQ`. Die Eingabe leitet weder Kernelversion noch Hostverfügbarkeit oder eine funktionierende pidfd-Implementierung ab. Siehe die [Kernelimplementierung fehlender Aufrufe](https://github.com/torvalds/linux/blob/master/kernel/sys_ni.c).

Ein optionales Objekt `linux_kernel.uname` deklariert die Identität, die `uname` meldet: genau `nodename`, `release`, `version` und `domainname`, jeweils höchstens 64 Bytes ohne NUL, das `__NEW_UTS_LEN` des Kernels. Der Systemname ist `Linux`, die Maschine folgt der Gastarchitektur, `x86_64` oder `aarch64`. `uname` kopiert den ganzen mit NUL aufgefüllten utsname; ein nicht beschreibbarer Puffer liefert `EFAULT`, ein teilweise beschreibbarer stoppt. Ohne die Deklaration stoppt der Aufruf, da nie eine Host-Identität gelesen wird. Eine C-Bibliothek vergleicht das Release mit dem ältesten Kernel, den sie unterstützt. Siehe [newuname](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c).

Ein explizites `linux_kernel.gki` wählt einen veröffentlichten Android-common-Zweig von 5.10 bis 6.18. Der implementierte Teil umfasst `pidfd_open` für den lebenden Modellprozess und deklarierte Gast-Tasks sowie versionsabhängigen Vektorimport. Er teilt die Deskriptortabelle mit `linux_files`; Bionic und rohe Traps teilen Eigentum und Fehlerreihenfolge. GKI und beobachtetes Fehlen von `pidfd_open` sind unvereinbar. Das optionale Array `linux_kernel.tasks` deklariert einen festen geschlossenen Katalog weiterer lebender Tasks, etwa `{ "id": 2000, "group_leader": true }`. Ohne Array bleibt die Fremdsuche ununterstützt; ein leeres Array kennt nur den laufenden Gruppenführer. Eine PID außerhalb des deklarierten Katalogs liefert ESRCH. Katalog und Prioritätsbeobachtungen müssen konsistent sein; kooperative Android-Gastthreads sind damit unvereinbar. Android-API-Level wählen keinen Kernel. Acht Quellenstände, Deskriptorverhalten, Tests und Grenzen stehen in den [veröffentlichten GKI-Verträgen](android-gki-kernels.md).

Linux ELF64 und Android API 28 verwenden dieselben zwei optionalen Gruppen von Beobachtungen. Das Beispiel enthält Zähler des Prozesses und seiner Kinder sowie die Planungsparameter des ersten Threads. Die Beobachtungen aus dem Szenario bleiben über mehrere Aufrufe konstant.

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":2}]},
 "linux_kernel":{
   "resource_usage":{
     "elapsed_ticks":9001,
     "self":{"user_ns":22999000,"system_ns":4000000,"maxrss_kib":8192,
             "minflt":42,"majflt":0,"inblock":2,"oublock":0,"nvcsw":6,"nivcsw":1},
     "children":{"user_ns":0,"system_ns":0,"maxrss_kib":0,
                 "minflt":0,"majflt":0,"inblock":0,"oublock":0,"nvcsw":0,"nivcsw":0}},
   "scheduling":[{"id":1000,"policy":0,"priority":0,"reset_on_fork":false,
     "rr_interval_ns":0,
     "attributes":{"runtime_ns":4000000,"deadline_ns":0,"period_ns":0,
                   "util_min":0,"util_max":1024,"deadline_flags":0}}]}}
```

- [`getrusage`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1694-L1788) liest `linux_kernel.resource_usage.self`, `children` oder die Zeile des aufrufenden Threads in `threads`. Jede Zeile enthält neun Zähler, bei Threads zusätzlich die `id`. Das 144 Byte lange Ergebnis schneidet CPU-Zeiten auf Mikrosekunden ab und setzt ungenutzte Felder auf null. `maxrss_kib` gibt ganze Gastseiten in KiB an und stimmt für Prozess und Threads überein.
- [`times`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L970-L992) liefert `elapsed_ticks`. Bei einem Zeiger ungleich null sind auch `self` und `children` nötig. Die 32 Byte enthalten deren Benutzer- und Systemzeiten in 100-Hz-Einheiten, unabhängig von `linux_time.tick_hz`. Im Beispiel ergibt das `[2,0,0,0]`.
- [`sched_getscheduler`, `sched_getparam` und `sched_getattr`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L958-L1091) suchen in `linux_kernel.scheduling` nach der Aufgaben-ID. Null bezeichnet den Aufrufer. Andere IDs müssen zu einem lebenden lokalen Thread oder zu `linux_kernel.tasks` gehören. Eine Beobachtung allein erzeugt keinen Thread. FIFO und RR verwenden Prioritäten von 1 bis 99, alle übrigen Verfahren 0. `reset_on_fork` setzt das Bit `0x40000000` im Ergebnis der Strategieabfrage und Bit 0 in den Attributflags.
- `sched_getattr` benötigt alle sechs Felder in `attributes`. Normal-, Stapel-, Leerlauf- und unterstützte erweiterte Verfahren lesen den aktuellen nice-Wert aus `linux_priority` einschließlich Änderungen durch `setpriority`. Es gilt `0 ≤ util_min ≤ util_max ≤ 1024`. Nur das Deadline-Verfahren nutzt `deadline_ns`, `period_ns` und `deadline_flags` (Maske `0x6`). Die Aufrufflags müssen null sein. Bei Größen von 48 Byte bis zu einer Gastseite schreibt der Aufruf höchstens 56 Byte, vermerkt die Länge in `size` und lässt den Rest unverändert.

Fehlende Beobachtungen stoppen den Dienst. Bei einem geschlossenen Katalog liefert eine fehlende ID `ESRCH`. Android bietet für die ersten vier Aufrufe auch [Bionic-Funktionen](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT). Verwenden Sie für `sched_getattr` den direkten Systemaufruf oder `syscall`.

[`sched_rr_get_interval`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1475-L1526) liest `rr_interval_ns` aus dem gewählten Eintrag in `linux_kernel.scheduling`. Null ist gültig. Fehlt das Feld, stoppt die Abfrage. Das Ergebnis in `timespec` (LP64) enthält Sekunden und die restlichen Nanosekunden. Unter Android steht auch die gleichnamige Bionic-Funktion bereit.

Die optionale Eingabe `linux_priority` deklariert den nice-Zustand von Testaufgaben mit der UID des Aufrufers. Rohe `setpriority`- und `getpriority`-Aufrufe teilen diesen Zustand zwischen Linux ELF64 und Android; Hostprioritäten ändern sich nicht.

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":0}],
                   "cap_sys_nice":false,"rlimit_nice":0}}
```

Aufgaben-IDs sind eindeutige positive vorzeichenbehaftete 32-Bit-Werte; anfängliches nice liegt bei -20..19 und `rlimit_nice` bei 0..40. `cap_sys_nice` und `rlimit_nice` sind standardmäßig false und 0. Ein neuer Android-Thread übernimmt den aktuellen nice-Wert des erzeugenden Threads. Spätere Änderungen gelten für jeden Thread getrennt. Die Abfrage eines beendeten Threads liefert `ESRCH`. Bei unbekanntem nice-Wert oder einer Auswahl von PRIO_PGRP/PRIO_USER hält die Ausführung mit einem nicht unterstützten Dienst an. PRIO_PROCESS mit who=0 wählt die aktuelle Gastaufgabe, sonst die benannte. Ungültige Selektoren liefern rohes -EINVAL. Setzen begrenzt das vorzeichenbehaftete 32-Bit-nice auf -20..19. Verringern von nice erfordert CAP_SYS_NICE oder ein ausreichendes RLIMIT_NICE; Ablehnung liefert rohes -EACCES ohne Zustandsänderung. Rohe Abfragen liefern `20 - nice` als Kernelkodierung 40..1, nicht das übersetzte libc-Ergebnis.

[Linux setpriority/getpriority](https://man7.org/linux/man-pages/man2/setpriority.2.html).

`linux_signals` legt die anfänglichen Signalaktionen für den gesamten Prozess fest. Fehlende Einträge sind unbekannt und bedeuten nicht `SIG_DFL`; eine ausdrücklich leere Liste erlaubt das Setzen ohne Abfrage des Vorgängers. Alle fünf Felder sind erforderlich. Für vorzeichenlose 64-Bit-Werte außerhalb des exakten JSON-Zahlenbereichs dienen Dezimalzeichenfolgen.

```json
{"linux_signals":{"actions":[
  {"signal":11,"handler":0,"flags":0,"restorer":0,"mask":0}
]}}
```

Die Signalnummern reichen von 1 bis 64. `rt_sigaction` und Bionic teilen denselben Zustand; Strukturaufbau und Fehlerreihenfolge folgen jeweils der Schnittstelle. Wartende Signale, Zustellung, Handleraufrufe und threadbezogene Masken sind nicht implementiert; Host-Handler werden nicht verwendet. Siehe den [vollständigen Vertrag](../process-emulation.md#linux-profile-semantics).

<a id="windows-pe64-profile"></a>

`linux_kernel.gki` wählt 5.10–6.18 für `pidfd_open` und Vektorimport; Android-API-Stufen wählen keinen Kernel. `linux_kernel.tasks` enthält feste lebende Aufgaben als `{ "id": 2000, "group_leader": true }`. Weglassen lässt fremde Ziele ununterstützt, ein leeres Array kennt nur den laufenden Gruppenführer, außerhalb des Katalogs gilt ESRCH. Prioritäten müssen konsistent sein; kooperative Android-Threads sind ausgeschlossen. Die Tabelle gehört `linux_files`; GKI und ausdrücklich fehlendes pidfd widersprechen sich. Siehe [Vertrag und Grenzen](android-gki-kernels.md).

Die GKI-Teilmenge umfasst auch beobachtete Prozess-CPU-Uhren und pidfd-`ppoll` mit Zeitlimit null. Letzteres verlangt eine explizite Null-timespec, eine Nullmaske und die Grenze aus `linux_files`. Es schreibt nur geordnete `revents`, ohne Zeitlimit oder Wanduhr zu verändern. Geschlossene Deskriptoren liefern POLLNVAL, lebende pidfds keine Bereitschaft. Blockieren und andere Bereitschaft bleiben ununterstützt.

<!-- i18n-section: linux-clocks -->

## Explizite Gastuhren

Die optionale Eingabe `linux_time` liefert feste Zeitwerte für Linux-Systemaufrufe und Android Bionic. Das Modell liest keine Hostuhr, lässt die Zeit nicht mit ausgeführten Anweisungen fortschreiten und nimmt keinen Standardzeitpunkt an.

```json
{"linux_time":{"clocks":[
  {"id":0,"seconds":"4294967297","nanoseconds":987654321},
  {"id":1,"seconds":123,"nanoseconds":456789}],
  "timezone":{"minutes_west":-60,"dst_time":0}}}
```

Eingaben erlauben statische IDs 0–9 und 11 sowie negative Prozess-CPU-IDs des gewählten GKI. Doppelte Identitäten, unbekannte IDs und mehr als 16384 Werte werden abgelehnt. Sekunden sind vorzeichenbehaftete 64-Bit-Werte, CPU-Sekunden nicht negativ; Nanosekunden liegen in `[0, 1000000000)`. JSON-Ganzzahlen liegen innerhalb `±9007199254740991`, Dezimalzeichenfolgen erhalten den gesamten Bereich; Zeitzonen sind vorzeichenbehaftete 32-Bit-Werte. C++ nutzt `ProcessOptions::LinuxTime`; andere OS-Profile lehnen die Option ab.

`-16006` ist SCHED für PID 2000. PROF und VIRT sind unabhängig. Die aktuellen SCHED-IDs 2, -6 (PID null) und -8006 (PID 1000) teilen einen Wert; PROF-Aliase sind -8/-8008, VIRT -7/-8007. Doppelte Aliase werden auch bei gleichem Wert abgelehnt. CPU-Sekunden sind nicht negativ, Nanosekunden normalisiert. Leerlauffortschritt ändert nur Wanduhren 0, 1, 4 und 7; CPU-Werte bleiben fest. Aus Befehlen wird kein CPU-Verbrauch geschätzt.

`advance_on_idle: true` aktiviert relatives `nanosleep` auf x64/ARM64 einschließlich benannter/variadischer Android-Wrapper. Wanduhren 0, 1, 4 und 7 dürfen mit festen CPU-Werten bestehen; andere Arten sind bei dieser Strategie ausgeschlossen. Ausführbare Threads laufen zuerst; sind alle blockiert, geht die Zeit bis zur ersten Frist weiter. Ein einzelner Thread schreitet direkt fort. Dynamische/FD/codierte Thread-Uhren bleiben nicht unterstützt.

Rohes `clock_nanosleep` (x64 230, ARM64 115) prüft zuerst die Uhr: Eine unbekannte Uhr liefert `EINVAL`, Thread-CPU-Zeit, Monotonic Raw und die Coarse-Uhren liefern `EOPNOTSUPP`. Relatives Schlafen auf Realtime, Monotonic, Boottime oder TAI folgt der `nanosleep`-Richtlinie; andere Uhren und gültige `TIMER_ABSTIME`-Anfragen stoppen. x64-`alarm` und x64/ARM64-`getitimer`/`setitimer` teilen sich einen `ITIMER_REAL`, der verstrichene virtuelle Zeit zählt; gemeldete Werte werden auf Mikrosekunden gekürzt, und `alarm` rundet wie Linux auf. Ein Fortschreiten, das eine aktive Frist erreichen würde, stoppt, bevor sich eine Uhr bewegt, da die Zustellung von SIGALRM nicht modelliert ist; `ITIMER_VIRTUAL` und `ITIMER_PROF` stoppen.

Die eigene TID der aktuellen Aufgabe bezeichnet ebenfalls ihre Prozessgruppe, auch bei kooperativen Android-Threads ohne Fremdkatalog. Fehlende fremde PIDs und lebende Nichtführer im geschlossenen Katalog liefern `EINVAL` vor dem Ausgabezugriff. Ein ausgelassener Katalog oder fehlender Wert einer bekannten Gruppe bleibt vor der Kopie nicht unterstützt. Ungültige Arten liefern `EINVAL`, gültige Werte können beim Benutzerkopieren `EFAULT` liefern. Rohe Traps behalten negative Fehler; nur Bionic setzt errno und liefert -1. [GKI](android-gki-kernels.md).

FD-Uhren bleiben ohne Unterstützung. Codierte Thread-CPU-Uhren folgen der Lebensdauer lokaler Threads. ID 3 bezeichnet den Aufrufer.

`clock_getres` prüft die Uhr auch bei einem Nullzeiger. Die Ausgabe verwendet `hrtimer_resolution_ns` für die Systemuhren und `tick_hz` für grobe Uhren, PROF und VIRT. SCHED liefert eine Nanosekunde. Alarmuhren erfordern einen bekannten RTC-Status.

```json
{"linux_time":{"tick_hz":300,"hrtimer_resolution_ns":1,"alarm_rtc":false}}
```

<a id="explicit-memory-files"></a>

<!-- i18n-section: linux-files -->

## Explizite Speicherdateien

Für reguläre Dateien kann `extended_attributes` die [Antworten pro Name und die geordnete Namensliste](android-gki-kernels.md) getrennt festlegen.

Die beiden Hexadezimalstellen pro Wertbyte und die UTF-8-Bytes der abgefragten oder aufgelisteten Namen zählen zum Datenbudget der Linux-Dateien. Anführungszeichen, zusätzliche Escape-Zeichen und Leerraum zählen weiterhin zum Metadatenlimit von 64 KiB.

`linux_files` gibt Linux ELF64 und Android einen geschlossenen Katalog unveränderlicher Dateien. Das erforderliche Array `files` darf leer sein; jeder Eintrag benötigt den kanonischen absoluten Pfad `path` und Binärdaten `bytes_hex`. Hostdateien und implizite `/proc`-Inhalte werden nicht gelesen. Ohne Option bleiben Dateidienste unmodelliert; fehlende Pfade liefern `ENOENT`.

```json
{"linux_files":{"files":[
  {"path":"/fixture/data","bytes_hex":"00ff410a805a"}],
  "descriptor_limit":256}}
```

`stdin_hex` deklariert die Bytes, die eine Pipe auf Deskriptor 0 enthält; sind sie gelesen, meldet die Pipe das Dateiende. Ein Lesevorgang prüft zuerst den ganzen Benutzerbereich, liefert null für eine leere Anfrage und überträgt höchstens die standardmäßige Pipe-Kapazität von 64 KiB. Ein völlig unzugänglicher Puffer liefert `EFAULT`; ein nur teilweise zugänglicher Puffer stoppt, weil Linux eine solche Kopie pro Pipe-Puffer zählt, deren Aufteilung die deklarierte Eingabe nicht festlegt. `lseek` auf Deskriptor 0 liefert dann wie bei den Ausgabeströmen `ESPIPE`. Ohne `stdin_hex` stoppt das Lesen von Deskriptor 0, statt Daten oder ein Dateiende zu erfinden. Optionale `stream_metadata`-Beobachtungen für `stdin`, `stdout` und `stderr` verwenden die Objektform von `metadata` und müssen ein pipefs-FIFO beschreiben: Modus `S_IFIFO` mit Rechtebits, Größe und Blöcke null und eine Blockgröße von 4096 Byte. `fstat` und `newfstatat` mit leerem Pfad melden sie; ein nicht deklarierter Strom stoppt weiterhin. Eine deklarierte Pipe beantwortet `TCGETS`, `TIOCGPGRP` und `TIOCGWINSZ` wie das Pipe-ioctl von Linux mit `ENOTTY`; andere Strom-ioctls stoppen. Eingabebytes zählen zum Bytebudget des Katalogs. Siehe die [Linux-Pipe-Implementierung](https://github.com/torvalds/linux/blob/v6.12/fs/pipe.c).

```json
{"linux_files":{"files":[],"stdin_hex":"666c61670a",
  "stream_metadata":{"stdin":{"device":13,"inode":41,"mode":4480,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,
    "blocks":0,"access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}}}
```

Jedes Öffnen hat einen eigenen Cursor; Bionic, `syscall`, rohe Traps und Gastthreads teilen Deskriptoren. Schließen erlaubt die Wiederverwendung der kleinsten freien Nummer. Unterstützt werden schreibgeschütztes `open/openat`, `read/close`, normales `lseek`, `O_CLOEXEC` und das architekturspezifische `O_LARGEFILE`. Nur Bionic wandelt errno um. Lesefehler erhalten das kopierte Präfix. stdin enthält nur, was `stdin_hex` deklariert. Absolute Pfade ignorieren den Verzeichnisdeskriptor. Relative Pfade beginnen in einem geöffneten Verzeichnis. Für `AT_FDCWD` muss `working_directory` angegeben sein. Öffnen, Zugriffsprüfung, Statusabfrage, Lesen von Links, erweiterte Attribute, Verzeichniserstellung, Umbenennen und Löschen werten `.` und `..` der Reihe nach aus. Daher liefert `missing/../data` den Fehler `ENOENT`. Beim Anlegen, Umbenennen oder Löschen einer regulären Datei müssen alle Lesepositionen des Elternverzeichnisses am Anfang stehen. `dup` teilt die Position, die sich mit `lseek(fd, 0, SEEK_SET)` zurücksetzen lässt. Verzeichnisse, Schreiben und Links brauchen ihre expliziten Deklarationen.

C++: `ProcessOptions::LinuxFiles`. `descriptor_limit`: 3–4096 (256); `files` ≤ 256; `path` < 4096 bytes; component ≤ 255 bytes; data + paths + NUL ≤ 16 MiB; JSON-Metadaten ≤ 64 KiB. [Contract](../process-emulation.md#explicit-memory-files).

Ein Lesezugriff der Länge null darf an der Grenze des Benutzeradressraums beginnen. Nach Prüfung des ursprünglichen Adressbereichs führt eine Dateiposition plus ursprünglicher Anforderungslänge oberhalb von `INT64_MAX` auch bei EOF zu `EINVAL`; der Cursor bleibt unverändert.

Ein Eintrag kann vollständige `metadata` enthalten; C++ verwendet `LinuxFileOptions::Metadata` mit bereits vorhandenen Dateipfaden. `fstat`/`fstat64` und syscall teilen feste Beobachtungen, ohne Hostmetadaten, Größenableitung aus Dateibytes oder Cursoränderung. Nur reguläre Dateien und vollständige Felder sind zugelassen; volle Integerbreiten verwenden Dezimalstrings. x64/AArch64 schreiben 144/128 Bytes, rdev und Padding bleiben null. Ungültige Deskriptoren ergeben `EBADF`, vollständig unbeschreibbare Ausgaben `EFAULT`. Fehlende Metadaten, unbekannte Standardstreams und gemischte Schreibrechte stoppen ohne Byteänderung. Felder und Grenzen stehen im verlinkten Vertrag.

```json
{"linux_files":{"files":[{"path":"/fixture/virtual","bytes_hex":"616263",
  "metadata":{"device":1,"inode":"18446744073709551615","mode":33060,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,"blocks":0,
    "access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}]}}
```

<!-- i18n-section: windows-pe64 -->

## Windows-PE64-Profil

`windows-pe64-v1` unterstützt begrenzte Windows-x64/ARM64-Konsolenprozesse mit PEB/TEB, statischem und dynamischem TLS, `DllMain`, benannten Win32-APIs und expliziten azyklischen DLL-Graphen. Gastmodule unterstützen Code-/Datenimporte nach Name oder Ordinal, DIR64, weitergeleitete Exports und echte Loader-Listen. `LoadLibraryA` / `LoadLibraryW`, `FreeLibrary` und `GetProcAddress` verwenden den konfigurierten Katalog. CRT/GUI, ARM64-Frame-basiertes Benutzer-SEH, Threads und allgemeine Windows-Kompatibilität bleiben unvollständig; native ARM64-KVM/WHP-Belege fehlen weiterhin.

`WindowsProcessTime.cpp` verwaltet `GetSystemTimeAsFileTime`, `GetTickCount`, `QueryPerformanceCounter`, `QueryPerformanceFrequency` und `ZwDelayExecution` mit Host-Uhren. FILETIME zählt Einheiten von 100 ns seit 1601; der Leistungszähler verwendet eine monotone Uhr und seine gemeldete Frequenz von 10 MHz, während Millisekunden-Ticks bei 32 Bit umlaufen. Nicht alarmierbare relative Wartezeiten bis 500 ms und das Nullintervall werden abgeschlossen. Alarmierbare Wartezeiten, positive absolute Zeitpunkte und längere Wartezeiten stoppen ausdrücklich, ohne die Wartezeit zu verkürzen oder Erfolg zu melden. Die Dienste erhalten LastError und verwenden bei allen CPU-Backends dasselbe Modell. `ZwDelayExecution` liest nur die unteren 8 Bits von `BOOLEAN`; ungenutzte obere Bits des Argumentregisters ändern die Wartepolitik nicht.

[Windows x64 ABI](https://learn.microsoft.com/cpp/build/x64-calling-convention), [QueryPerformanceFrequency](https://learn.microsoft.com/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency), [FILETIME](https://learn.microsoft.com/windows/win32/api/minwinbase/ns-minwinbase-filetime).

Der virtuelle Windows-Speicher ergänzt `VirtualAlloc`, `VirtualFree`, `VirtualProtect`, `VirtualQuery` und `FlushInstructionCache` für den aktuellen Prozess. Die OS-Schicht verwaltet Reservierungen; `AddressSpace` bleibt maßgeblich für zugesicherte Seiten, Zugriffsrechte und deren Speicher. Tests prüfen Codeänderungen, Zugriffsfehler und die Wiederverwendung des Speicherbudgets.

`WriteProcessMemory` folgt bei Schreibzugriffen von höchstens 4 KiB auf den aktuellen Prozess dem auf x64/ARM64 beobachteten Verhalten zugesicherter Seiten. Der Schutz jedes Bereichs, kopierte Präfixe, Bytezahlen und LastError bleiben erhalten, einschließlich `ERROR_NOACCESS`, `ERROR_PARTIAL_COPY` und Erfolg nach einem RX-Präfix. `WindowsMemoryWriteTests.cpp` prüft alle 25 Schutzpaare; `check_windows_memory_write.py` überprüft dieselbe selbst erstellte ausführbare Datei in nativer Windows-CI. Nicht zugesicherte Zielbereiche bleiben ausdrücklich nicht unterstützt.

Private Zuweisungen unterstützen `MEM_RESERVE`, `MEM_COMMIT`, `MEM_DECOMMIT`, `MEM_RELEASE` und `MEM_TOP_DOWN` mit 64 KiB Reservierungsausrichtung und 4 KiB Seiten. Reservierungen allein verbrauchen kein Gast-RAM. Erneute Zusicherung erhält die Bytes und aktualisiert Rechte; deren Aufhebung gibt einzelne Seiten frei. Bereichsprüfung und vorbereitete Zuweisungen verhindern Teiländerungen bei gewöhnlichen Fehlern. Die Abfrage liefert die 48 Byte große x64/ARM64-Struktur und fasst nachfolgende Seiten nur innerhalb derselben Zuweisung zusammen. Abbild, Umgebung, Heap, API-Einstiege und Stapelränder werden bei der Platzierung berücksichtigt; die Stapelidentität stimmt mit dem TEB überein. Macht ein erfolgreiches `VirtualProtect` den Ausgabebereich für die alten Rechte schreibgeschützt, bleiben die neuen Rechte wirksam und die Ausgabebytes unverändert; der Aufruf meldet weiterhin Erfolg. Eine Rechteänderung über nicht zugesicherte Seiten liefert `ERROR_INVALID_ADDRESS`, schreibt `PAGE_NOACCESS` in die Ausgabe der alten Rechte und lässt die Seitenrechte unverändert.

Unterstützt werden `PAGE_NOACCESS`, `PAGE_READONLY`, `PAGE_READWRITE`, `PAGE_EXECUTE_READ` und `PAGE_EXECUTE_READWRITE`. Schutzseiten, reine Ausführung, Copy-on-Write, Cacheattribute, große Seiten, reset/write-watch/Platzhalter und Änderungen modellinterner Laufzeitabbildungen bleiben ausdrücklich nicht unterstützt. Nur private virtuelle Zuweisungen können zurückgenommen oder freigegeben werden.

[VirtualAlloc](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [VirtualFree](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualfree), [VirtualProtect](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect), [VirtualQuery](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-memory_basic_information).

```bash
neverd emulate guest.exe --profile=windows-pe64-v1 \
  --options='{"backend":"auto","arguments":["guest.exe","argument"],"environment":["MODE=test"]}'
```

Das PE32+-EXE mit einem Thread behält seine bevorzugte Basis und erlaubt explizite DLLs mit optionalem Einstieg und statischem TLS. `WindowsProcessOptions::Modules` oder JSON `windows.modules` gibt bis zu 64 Gast-Basisnamen und Host-Eingabepfade über `name` und `path` an; Host-DLLs werden weder gesucht noch ausgeführt. ASCII-Namen sind ohne Groß-/Kleinschreibung eindeutig; Duplikate und Überschreiben von Systemanbietern werden abgelehnt. Nur erreichbare Dateien werden gelesen. Namens-/Ordinalimporte binden echte Exports; Lücken, fehlende Symbole, Zyklen, gebundene/verzögerte Imports und nicht unterstützte Load-Config/CFG schlagen fehl. DIR64 verschiebt bewegliche DLLs bei Kollision; feste Konflikte und Relokationen in Link-Metadaten scheitern vor der Veröffentlichung des betroffenen Abbilds.

`readPEProgramExports` besitzt Original-Exports und Lesebereiche; `WindowsProcessModules` besitzt Graph und prozessweite API-Gates je Anbieter/Name. `VirtualMemory` reserviert alle Images vor dem Mapping, `AddressSpace` verwaltet Seiten und Rechte. PEB/LDR enthält reale Images; die Initialisierungsliste bewahrt die Registrierungsreihenfolge des Loaders. Diese wird getrennt von der abhängigkeitsbasierten Attach-Reihenfolge geführt. `GetModuleHandleW` akzeptiert NULL oder ASCII-Basisnamen, ignoriert Groß-/Kleinschreibung und ergänzt ohne Erweiterung `.dll`. Pfade, Nicht-ASCII und abschließende Punkte bleiben ununterstützt. Fehlende Namen liefern Fehler 126; Erfolg erhält LastError. API-Modelle sind keine installierten DLLs.

Eingabebytes und gesamte Image-Ausdehnungen teilen jeweils `memory_limit`; Laufzeit-Mappings zählen zum Image-Budget. Vorbereitung teilt 65,536 Datensätze, 64 MiB Metadatenlesezugriffe, begrenzte Namen und die Arbeitsfrist, ohne harte Host-E/A-Zeitgarantie. Das eigene EXE→DLL→DLL-Fixture prüft Rebasing, Ordinale, gemeinsame Daten, API-Identität, `MEM_IMAGE`, Listen und EXE-TLS-Attach/Detach. `NeverDWindowsProcessTests` enthält das native Windows-Orakel, `NeverDPEProgramExportsTests` ungültige Metadaten und Budgets, `NeverDProcessPublicTests` C-ABI/CLI-Parität. Nicht verfügbare Backends werden explizit übersprungen.

`WindowsProcessLifetime` führt DLL-TLS und danach `DllMain` in Abhängigkeitsreihenfolge aus, anschließend EXE-TLS und Einstieg, auf einer CPU mit gemeinsamem Budget. Jedes Modul erhält einen eigenen TLS-Index und ausgerichteten Block aus dem relokierten, verknüpften Image im gemeinsamen 64-KiB-Bereich. Das reservierte TLS-Argument ist null; `DllMain` erhält bei Start/Prozessende einen undurchsichtigen Nicht-NULL-Wert. Explizites Prozessende trennt fertig initialisierte DLLs in umgekehrter Loaderlisten-Reihenfolge und danach EXE-TLS, auch vor dessen Initialisierung. Start-`DllMain(FALSE)` beendet mit `0xc0000142` ohne Detach. Fehler und erschöpfte Budgets erfinden keine Bereinigung. PE-Einstiegsreturn mit Gast-DLLs benötigt nicht unterstütztes Thread-Ende und stoppt explizit. Ein von null verschiedenes `SizeOfZeroFill` bleibt ausgeschlossen; Nullbytes im tatsächlichen TLS-Template sind unterstützt. DLLs ohne Einstieg erhalten TLS-Attach, aber keine Prozess-Detach-Benachrichtigung.

`WindowsProcessExports` löst statische Imports und `GetProcAddress` über dieselben Namens-/Ordinalidentitäten auf, einschließlich Code, Daten, Aliasen und Weiterleitungsketten. Nur tatsächlich verwendete Startweiterleitungen ergänzen Katalogmodule und Initialisierungsabhängigkeiten; unbenutzte laden keine Dateien. Namen unterscheiden Groß-/Kleinschreibung; fehlende Namen liefern NULL/Fehler 127, direkt abgefragte fehlende Ordinale einschließlich Lücken NULL/Fehler 182 und ein NULL-Abfrageargument Fehler 87, Erfolg erhält LastError. Unbekannte Modulhandles bleiben ununterstützt. Exakte Anbieter-/Namens-API-Einstiege werden einmal aus dem begrenzten Register reserviert. Die Auflösung prüft aktuelle PE-Header und Exportmetadaten jedes Abbilds, lehnt Änderungen oder unlesbare Bytes ab, begrenzt Ketten auf 64 Einträge und teilt verbleibende Metadatenbudgets und die Ausführungsfrist. Eine Weiterleitung auf eine Lücke liefert die Zielbildbasis und erhält LastError; Ordinal null liefert Fehler 87. Die Basis ist eine Datenadresse und erteilt keine Ausführungsrechte für Image-Header. Laufzeitweiterleitungen können konfigurierte Module laden und vor Rückgabe des Ergebnisses initialisieren. Änderungen aktiver Exporttabellen bleiben ununterstützt.

`WindowsProcessLoader` lädt ASCII-DLL-Basisnamen aus `windows.modules` und verwaltet explizite Referenzen, gemeinsame Abhängigkeiten und den Erhalt von Startmodulen. Wiederholte Weiterleitungsabfragen erhöhen die Referenzzahl nicht. Beim erneuten Laden erhält ein Katalogplatz eine neue residente Generation. TLS und `DllMain` laufen auf derselben CPU unterhalb angehaltener API-Stackframes; die Registerwiederherstellung erhält Gastspeicheränderungen und verwendet die aktuelle Rücksprungadresse. Reservierte Zeiger bei dynamischem Attach/Detach sind null. Fehlgeschlagenes Attach beim expliziten Laden liefert nach Bereinigung Fehler 1114, behält aber erfolgreiche unabhängige verschachtelte Ladevorgänge. Entladen gibt Abbild und TLS frei; erneutes Laden stellt Originalbytes her. Fremde Änderungen an Loader-Listen oder TLS-Zeigern werden abgewiesen. Datei-, Abbild- und Metadatenbudgets bleiben auch nach Fehlern kumulativ. Systemanbieter verwenden ihre eingeblendeten PE-Basen als Modulhandles. Dateisuche, Nicht-ASCII-Pfade, `LoadLibraryEx`-Flags, Importzyklen und reentrante Übergänge desselben gerade initialisierten oder entladenen Moduls bleiben ununterstützt.

Eine DLL als Prozesseingabe nutzt `WindowsLibraryHost.cpp`: Eine modellierte PE-EXE führt `LoadLibraryA` → `FreeLibrary` → `ExitProcess` auf derselben Gast-CPU aus. Die Eingabe belegt einen der 64 Katalogplätze, behält ihren Basisnamen und teilt Vorbereitungs- und Ausführungsbudgets mit Host und Abhängigkeiten. `GetModuleHandle(NULL)` bezeichnet den Host; `GetModuleFileNameA` akzeptiert Handles residenter Module. Das Öffnen der eigenen Datei bleibt auf die explizite Eingabedatei beschränkt. Anfügefehler folgen dem normalen Fehler 1114 und der Bereinigung; Exportsignaturen werden nicht geraten.

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` verwenden denselben aktuellen Gastumgebungsblock in den PEB-Prozessparametern. ASCII-Namen werden ohne Beachtung der Großschreibung verglichen; Werte sind UTF-16. Änderungen prüfen Eingaben, Kapazität und Schreibrechte vor der Veröffentlichung. Momentaufnahmen bleiben unabhängig von späteren Änderungen und geben ihren Gastspeicher beim Freigeben zurück. Das Modell begrenzt den Block auf 64 KiB; Zeichenketten und Ersetzungen sind begrenzt und prüfen die Ausführungsfrist. Unbekannter Zeigerbesitz, fehlerhafte Blöcke, ANSI-Codepages und überlappende Ersetzungspuffer bleiben ununterstützt. `WindowsEnvironmentTests.cpp` vergleicht eigene x64/ARM64-Fixtures auf verfügbaren Backends; CI verlangt ein unabhängiges natives Windows-Orakel.

`WindowsProcessHeap` verwaltet Allokation, [`HeapReAlloc`](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaprealloc), Freigabe und Größenabfragen des Prozessheaps gemeinsam. Größenänderungen erhalten die verbleibenden Bytes; `HEAP_ZERO_MEMORY` löscht hinzugefügte Bytes, `HEAP_REALLOC_IN_PLACE_ONLY` verbietet Verschiebungen. Fehlgeschlagene Größenänderungen erhalten den alten Block und liefern NULL mit `ERROR_NOT_ENOUGH_MEMORY` (8), entsprechend den nativen Beobachtungen. Separate Seiten geben bei Verkleinerung und Freigabe Kapazität zurück; vorbereitetes Wachstum und begrenzte Kopien prüfen die Ausführungsfrist. Eigene Heaps, Ausnahmeflags, unbekannter Besitz und unzugängliche Kopier- oder Löschbereiche stoppen ausdrücklich. `WindowsHeapTests.cpp` prüft beide ISAs, erzwungene Verschiebung, Budgetwiederverwendung und Fehleratomarität; CI führt dieselbe eigene EXE auch auf nativem Windows aus.

`windows.peb_version` gibt die PEB-Felder `major`, `minor`, `build` und `platform` ausdrücklich vor. Alle vier vorzeichenlosen Ganzzahlen sind erforderlich; `build` hat 16 Bit, die übrigen Felder 32 Bit. Ohne diese Option bleiben die Versionsfelder des Profils nullinitialisiert. `WindowsProcessEnvironment` übernimmt die Initialisierung für x64 und ARM64. Die Eingabe wählt keine nativen Dienstnummern und belegt keine Kompatibilität mit dieser Windows-Version. Umgebungsbytes, von denen der erhaltene Code abhängt, müssen bei Erfassung und nativer Ausführung übereinstimmen.

`WindowsSystemModules` erzeugt begrenzte PE64-Modellabbilder für `ntdll.dll`, `kernelbase.dll` und `kernel32.dll` auf beiden ISAs. ASCII-Abfragen über `GetModuleHandleA` / [`GetModuleHandleW`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandlew), `LoadLibraryA` / `LoadLibraryW` und [`GetProcAddress`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress) teilen deren eingeblendete Basisadressen; PEB/LDR und `MEM_IMAGE` beschreiben dieselben Abbilder. Statische Importe, Namensabfragen und Gastweiterleitungen nutzen dieselben API-Gates und Exportauflösung. Anbieter bleiben fest resident, haben keine Gastinitialisierungs-Callbacks und verhindern nach Entladen gewöhnlicher Gast-DLLs keine Rückkehr vom Einstiegspunkt. Geänderte Header oder Exportmetadaten stoppen die Suche. Unmodellierte Systemexportnamen und von null verschiedene Systemordinale stoppen ausdrücklich; reine Schreibungsabweichungen modellierter Namen sowie leere Namen liefern Fehler 127, eine NULL-Abfrage liefert 87. Erzeugte Bytes und Adressen sind Modellregeln; Windows-Versionslayouts, native Ordinale und anbieterübergreifende Aliase werden nicht rekonstruiert. `WindowsSystemTests.cpp` vergleicht eigene x64/ARM64-EXEs mit nativem Windows und beobachtet acht Rückgaben des Anfangsthreads unabhängig.

`WindowsProcessExceptions` implementiert `AddVectoredExceptionHandler`, `RemoveVectoredExceptionHandler` und `RaiseException` auf derselben CPU mit dem Prozessbudget. Geordnete Handler dürfen Registrierungen ändern, verschachtelte Ausnahmen auslösen, modellierte APIs aufrufen, DLLs laden und den Prozess beenden. Datenzugriffsverletzungen auf x64/ARM64 und x64-Ganzzahldivisionsfehler können nach Prüfung der Gaständerungen an `CONTEXT` fortgesetzt werden; allgemeine Register, SIMD und unterstützter FP-Zustand bleiben erhalten. Softwareausnahmen kehren über eine echte Rücksprunganweisung im modellierten Anbieter zurück. Grenzen sind 128 aufbewahrte Registrierungen und 16 verschachtelte Frames. Ungültige Ergebnisse, geänderte Ausnahmezeiger, nicht unterstützte Felder und Grenzüberschreitungen scheitern ausdrücklich. Stackbasiertes ARM64-SEH/Unwinding, Debugger-Zustellung und Ausführungs-/Schutzseitenfehler bleiben offen. `WindowsExceptionTests.cpp` vergleicht eigene EXE/DLL-Szenarien mit nativem Windows; native ARM64-KVM/WHP-Belege fehlen weiterhin. [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler), [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler), [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception), [CONTEXT x64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context), [ARM64_NT_CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-arm64_nt_context). Datensätze für Softwareausnahmen tragen `EXCEPTION_SOFTWARE_ORIGINATE` (`0x80`), unabhängig vom durch den Aufrufer gesetzten Flag für nicht fortsetzbare Ausnahmen; die ursprüngliche Windows-Programmdatei prüft die exakten Flagwerte für Software- und Hardwareausnahmen. [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record).

`WindowsProcessContext` behält den Ursprung jedes Dispatch-Frames bei. Unterstützte x64-Datenzugriffs- und Divisionsfehler setzen RF (`0x10000`) in `CONTEXT.EFlags`; `RaiseException` behält auch bei Software-Zugriffsverletzungen den aktuellen Kontext. Der Ursprung bleibt während VEH/VCH und SEH-Suche/Unwinding erhalten. Eine gültige Fortsetzung stellt logische CPU-Flags ohne RF wieder her; RF-Änderungen des Gasts werden vor der Zustandsübernahme abgewiesen. Dieses begrenzte Profil modelliert weder Befehls-Breakpoints noch gastgesteuertes RF. `WindowsExceptionTests.cpp` prüft gespeicherte Daten, Wiederherstellung und unveränderte CPU/RAM bei Ablehnung.

Nach unabhängigen nativen Beobachtungen bildet Windows ring3 checked-x64-Fehler mit `operand_alignment` auf `STATUS_ACCESS_VIOLATION` mit `[read, UINT64_MAX]` ab, auch bei Schreibbefehlen. Die CPU-Schicht liefert die Ursache; Windows errät sie nicht aus Vektor 13 und dekodiert den Befehl nicht erneut. `WindowsAlignmentProcessTests.cpp` führt originale PE-Befehle in 72 Fehlerszenarien und 9 Wiederholungen nach Adresskorrektur (`72 + 9`) aus und prüft PC, RF, XMM und RAM. Unklassifizierte oder widersprüchliche Fehler werden abgelehnt. Prozess- und Treiberberichte bewahren nullable `cause` und hexadezimales `error_code`; fehlende Werte bleiben vom Zahlenwert Null verschieden. Diese Zustellung gilt für das checked-x64-Benutzerprofil.

`AddVectoredContinueHandler` und `RemoveVectoredContinueHandler` verwalten eine eigene geordnete Liste; beide Handlerfamilien teilen die Grenze von 128 aufbewahrten Registrierungen. Akzeptiert ein vektorisierter Ausnahmehandler die Fortsetzung, sehen die Fortsetzungshandler denselben veränderbaren Ausnahmedatensatz und `CONTEXT`. Die abschließende Kontextprüfung erfolgt nach diesen Rückrufen, einschließlich verschachtelter Ausnahmen und DLL-Benachrichtigungen. Handles lassen sich nicht über die andere Handlerfamilie entfernen. `WindowsContinuationTests.cpp` vergleicht eigene EXE-Szenarien für Reihenfolge, vorzeitiges Ende, Listenänderungen, Kontextreparatur, Verschachtelung, Loader-Rückrufe und Prozessende mit nativem Windows. Der geprüfte Windows-x64-Vektorpfad erlaubt die Fortsetzung mit `EXCEPTION_NONCONTINUABLE`; dies belegt kein stackbasiertes SEH-Verhalten. Native ARM64-Ausführung bleibt ungeprüft. [AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler), [RemoveVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredcontinuehandler).

`RtlCaptureContext` ist über `kernel32.dll` und `ntdll.dll` für x64 und ARM64 verfügbar. Das gemeinsame `WindowsProcessContext` und `IntegerABI` speichern PC/SP des Aufrufers, ohne CPU-Zustand oder LastError zu ändern. Native Windows-Beobachtungen bestätigen x64-Flags `0x10000f`, unveränderte nicht beschriebene Home-/Debug-/Vektorbereiche und die klassischen 32-Bit-x87-Adressfelder; ARM64 übernimmt LR als PC und setzt X0/LR im Datensatz auf null. Register, SIMD und Gleitkommasteuerung stammen vom Gast; x64-Selektoren und MXCSR-Fähigkeitsmaske folgen der konfigurierten Gast-CPU. Ungültige, falsch ausgerichtete oder teilweise unzugängliche Ziele scheitern vor dem Schreiben. `WindowsContextTests.cpp` prüft direkte Importe, Anbieterabfragen, VEH-Rückrufe, seitenübergreifende Ausgaben und atomare Fehler. `scripts/check_windows_context.py` führt das Originalprogramm unter Windows x64/ARM64 aus und prüft nicht leeren x87-Zustand mit einem eigenen nativen Orakel. Diese ARM64-API-Beobachtungen belegen keine native KVM/WHP-Ausführung. Kontextwiederherstellung, Stack-Walking und dynamische Funktionstabellen bleiben getrennte Aufgaben. `WindowsProcessServices.def` legt genaue Modulbeschränkungen fest: Die Suche in `kernelbase.dll` liefert entsprechend den nativen Beobachtungen `ERROR_PROC_NOT_FOUND` (127), ohne einen zusätzlichen Export zu erfinden. [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` nutzt das gemeinsame `X64SEH` unter `os/windows/exception/` (`NeverDEmulationWindowsException`, auch ohne Treiber) für x64 `__C_specific_handler` und UNWIND_INFO V1. Nach der VEH-Suche folgen Filter, finally-Aufrufe, nichtlokale Handlerübergänge, verschachtelte/kollidierte Abwicklungen und verschobene EXE/DLL-Frames; nichtflüchtige GPR/XMM bleiben erhalten. Bei Filterfortsetzung läuft VCH mit demselben `CONTEXT`. `WindowsSEHTests.cpp` vergleicht 23 eigene Szenarien mit nativem Windows; KVM/WHP/Unicorn teilen die Semantik. Das Prozessbudget umfasst erneute Prüfungen von Image-Generationen, Headern, Unwind-/Scope-Bytes, Codebereichen der Sprachhandler und IAT-Bindungen. Veränderte Metadaten oder entladene beibehaltene Images scheitern ausdrücklich. ARM64-Frame-SEH, C++ EH, dynamische Funktionstabellen, allgemeines RtlUnwind/NtContinue und Abwicklung über Loader-/VEH-/VCH-Callback-Grenzen bleiben ununterstützt.

Bei `EXCEPTION_NONCONTINUABLE` löst ein x64-Filter mit Rückgabe `EXCEPTION_CONTINUE_EXECUTION` eine `STATUS_NONCONTINUABLE_EXCEPTION` (`0xc0000025`, Flags `0x81`, verknüpfter Datensatz null) mit neuem Kontext aus. VEH läuft erneut vor der Suche im erhaltenen logischen Stack; finally-Reihenfolge, EXE/DLL-Frame-Identität sowie Tiefen- und Ausführungsbudgets bleiben erhalten. Die 23 nativen Szenarien umfassen 21 erfolgreiche Ausführungen und zwei Beendigungen: Eine in VEH/VCH akzeptierte Fortsetzung dieser sekundären Ausnahme bleibt auch nach Wiederherstellung des ursprünglichen `CONTEXT` unbehandelt. Das Modell meldet einen Laufzeitfehler. Software-Ausnahmeadressen entsprechen dem gespeicherten PC; interne Dispatcher-Adressen und Registerlayouts sind Modellvorgaben. [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

Vor dynamischen Entlade-Callbacks verlässt das Modul die Initialisierungsliste; Abbildung, Namenssuche sowie Lade- und Speicherlisten bleiben während der Callbacks verfügbar. Native Vergleiche der Einstiegsrückkehr beobachten den initialen Thread unabhängig von System-Worker-Threads.

`WindowsDynamicTests.cpp` vergleicht originale x64/ARM64-DLLs und EXEs mit unabhängigen nativen Windows-Beobachtungen: Referenzen, gemeinsame Abhängigkeiten, verschachteltes Laden, Fehlerbereinigung, Weiterleitungen, Prozessende, DLLs ohne Einstieg und frisches TLS beim Neuladen. Zusätzliche Tests lehnen manipulierte Loader-Metadaten und veraltete Codezeiger ab, erhalten kumulative Budgets und lassen unterbrochene API-Ergebnisse unvollständig. Windows-CI verlangt natives Orakel und WHP-Fälle; Cross-Kompilierung und Unicorn ARM64 belegen keine native ARM64-Ausführung.

Eine fehlende Bibliothek in der Weiterleitungskette von `GetProcAddress` ergibt Fehler 127; ein explizites `LoadLibrary` für ein fehlendes Katalogmodul ergibt 126. Das native Orakel und jedes verfügbare Backend prüfen alle 41 deklarierten Ladeszenarien. Unter Windows wird die Rückkehr nach dem Entladen aller DLLs je DLL-Variante 16-mal beobachtet. Fehlgeschlagene Initialisierung über eine `GetProcAddress`-Weiterleitung liefert nach Bereinigung ebenfalls 127. Prozess-Detach-Callbacks erhalten den Stackinhalt des beendenden Aufrufers.

`WindowsExportTests.cpp` prüft mit ursprünglichen x64/ARM64-DLLs und einem EXE weitergeleitete Code-/Daten-/Ordinalaufrufe, Aliase, Initialisierungsabfragen, Rebasing, Groß-/Kleinschreibung, fehlende Exports, LastError, Zyklen, nicht residente Ziele, ungültige Zeiger und Metadatenänderungen nach erfolgreichen Abfragen. Dasselbe EXE dient einem unabhängigen nativen Windows-Orakel; WHP-Fälle sind in nativer CI Pflicht. C-ABI/CLI-Tests vergleichen vollständige Berichte. Native ARM64-Hardwarebelege stehen noch aus. EXE-Varianten mit und ohne Exporttabelle prüfen beide Graphen, PEB- und Detach-Reihenfolge sowie Fehler für Namen, Ordinale und NULL.

`WindowsLifetimeTests.cpp` vergleicht feste Traces mit unabhängigen nativen Windows-Prozessen und KVM/WHP/Unicorn: normales Ende, Einstiegsreturn, beide DLL-Fehler, vier frühe Enden und DLLs ohne Einstieg. Hinzu kommen Callback-Fehler, gemeinsame Budgets, relokierte TLS-Felder und Gesamtkapazität. Die native Return-Prüfung behält das Handle des Anfangsthreads und prüft 64-mal dessen Exitcode sowie die genaue Thread-/Prozess-Benachrichtigungsfolge. Verbleibende Kindthreads werden nach der Beobachtung beendet; der Prozess-Exitcode gilt nicht als Einstiegsrückgabe.

```json
{"windows":{"modules":[{"name":"middle.dll","path":"inputs/middle.dll"},{"name":"leaf.dll","path":"inputs/leaf.dll"}]}}
```

x64 GS und ARM64 x18 zeigen auf den TEB mit Stack-Grenzen, Selbstzeiger, PID/TID, PEB, Prozessparametern, LastError und TLS. Striktes UTF-8 wird zu UTF-16; argv wird nach Microsoft-CRT-Regeln zitiert. Umgebungsnamen sind ASCII; Duplikate ohne Beachtung der Großschreibung werden abgelehnt. Werte dürfen Unicode enthalten; der sortierte Block endet doppelt mit NUL. Hostumgebung und Dateisystem werden nicht übernommen. Statisches TLS kopiert Vorlage und Null-BSS und setzt einen 32-Bit-Index; dynamisches TLS verwendet eigene TEB-Slots. Attach/Detach liest die jeweils aktuellen Callback-Einträge in Reihenfolge bei gemeinsamem Zeit- und Ressourcenbudget. Normales Prozessende führt Detach aus. Der Eintrittspunkt darf nur ohne residente Gast-DLLs zurückkehren; ein zweites `ExitProcess` während der Prozessbereinigung bleibt ununterstützt.

`WindowsProcessServices.def` definiert `ExitProcess`, `RtlExitUserProcess`, Ausgabehandles und synchrones `WriteFile`, LastError, Prozess-/Thread-IDs und Pseudohandles, `GetCommandLineW` / `HeapReAlloc`, Heap-Allokation/Freigabe/Größe, dynamisches TLS und `LoadLibraryA` / `LoadLibraryW` / `FreeLibrary` / `GetModuleHandleA` / `GetModuleHandleW` / `GetProcAddress`. Aufgelöst werden exakte Namen aus `kernel32.dll`, `kernelbase.dll` und `ntdll.dll`. Direkte Syscalls und gefälschte Callback-Gates wählen keine Modelle. Heap-Speicher gehört dem Prozess und wird freigegeben; Ausgabe bleibt binär. Win32-Fehler sind von nicht unterstützter asynchroner E/A und Benutzerexception-Verarbeitung getrennt. Aliase berücksichtigen das anfängliche Nullsetzen des Ausgabezählers und den tatsächlichen Rückkehrslot.

`windows.native_calls` bewahrt Modul/Funktion, deklarierte skalare Argumente und nullable Ergebnisse ohne erfundene NT-Nummern. `NeverDWindowsProcessTests` prüft echte PE-Dateien, Compiler-TLS, Callback-Änderungen, Heap, Aliase, fehlerhafte Metadaten, Privilegien und Budgets; `NeverDProcessPublicTests` prüft CLI/C ABI. Windows-CI führt dasselbe EXE als unabhängiges Orakel aus und verlangt WHP-Tests. Native ARM64-Laufzeitnachweise benötigen weiterhin passende Hardware.

Bei einem nicht leeren, nicht lesbaren Eingabepuffer liefert `WriteFile` den Fehler `ERROR_INVALID_USER_BUFFER` (1784), setzt die Anzahl geschriebener Bytes auf null und gibt keine Bytes aus.

`windows.defer_unmodeled` lädt ein Abbild, dessen Laderfakten das Modell nicht implementiert, und stoppt nur, wenn die Ausführung von einem davon abhängt. Exporte außerhalb des API-Inventars und Module außerhalb des Katalogs werden an opake Einstiege gebunden: Jede Identität wird zu genau einer Adresse aufgelöst, und ihre Ausführung stoppt als `unsupported_service` unter Nennung von `module!export`. Verzeichnisse, die das Modell nicht interpretiert, bleiben uninterpretiert, Metadaten, die die Datei nicht hinterlegt, werden beim Laden nicht gelesen, und rahmenbasierte Ausnahmebehandlung durch ein solches Abbild stoppt. `observeProcess` ergänzt einen `ProcessObserver`, der den angehaltenen Prozess bei seinem Start und an jeder Ausführungsüberwachung liest; er kann den Gastzustand nicht ändern, und beendet er den Lauf, wird `observer` gemeldet. Das [Entpacken](unpack.md) baut auf beidem auf.

[PE/COFF](https://learn.microsoft.com/windows/win32/debug/pe-format), [ARM64 ABI](https://learn.microsoft.com/cpp/build/arm64-windows-abi-conventions), [WriteFile](https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-writefile), [TLS](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue), [Wine 10.0 loader](https://github.com/wine-mirror/wine/blob/wine-10.0/dlls/ntdll/loader.c). [GetProcAddress](https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress).

<!-- i18n-section: verification -->

## Verifikation

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
# In einem Shared-Library-/CLI-Build:
cmake --build build-cpu --target NeverDProcessPublicTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDProcessPublicTests$' --output-on-failure
```

Tests übersetzen eigenständige ELF-Einstiege in Assembler und C für beide ISAs. Sie prüfen data/BSS, Startmetadaten, Systemaufruffehler, Binärausgabe, Berechtigungsfehler, Teilzugriffe, nicht unterstützte Dienste und Budgets über Quanten hinweg. TLS-Fixtures initialisieren unabhängige ausgerichtete Blöcke, BSS und Thread-Zeiger und prüfen deren Erhalt; x64 prüft zusätzlich `arch_prctl`-Fehler ohne Verlust der alten Basis. Nicht verfügbare Backends werden ausdrücklich übersprungen. Die öffentliche Suite prüft gemeinsame C-ABI/CLI-Berichte und Exitcodes. PIE-Fixtures prüfen auxv und anfangs leere RELA-Slots vor eigenen Daten-/Funktionszeiger-Relokationen. Mapping-Tests erhalten Analyse-Fixups bei entsprechend gewählter Bytequelle; dynamische Tabellen decken fehlende Sections sowie fehlerhafte/abhängige Eingaben ab. Beide ISAs testen Allokation, Schutz, Lücken, Remapping, Heap-Wachstum/-Schrumpfen und behandelte Fehler. Echte Gastschreibzugriffe prüfen Fehler nach vollständigen und teilweisen Schutzänderungen. x64 ersetzt Code an derselben Adresse zwischen RW und RX und ruft beide Versionen auf; dasselbe ELF läuft unter Linux nativ als unabhängiges Ergebnis-/Fehlerorakel. Reine Speichertests prüfen Budgeterschöpfung, Rückgewinnung und maßgebliche Mapping-Snapshots ohne RAM festzuhalten. Cross-Compilation und Unicorn ARM64 sind kein Nachweis für natives ARM64 KVM/WHP.

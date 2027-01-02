**Sprachen**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← NeverD-Projekt](project.md)

# NeverD-Dokumentation

Projektüberblick, Build und CLI stehen in der Repository-README. Architektur- und Testreferenzen für Mitwirkende sind hier gebündelt.

Installieren oder aktualisieren Sie die eigenständige CLI unter Linux oder macOS mit `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. Unter Windows PowerShell verwenden Sie `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Legen Sie `NEVERD_CHANNEL=stable` oder `NEVERD_VERSION=v3389.0.1` fest und führen Sie danach `neverd update` aus. Ab dem Nightly `v3389.0.1-nightly.20270101` ist die eigenständige CLI für macOS mit Developer ID signiert und von Apple notarisiert. Das Installationsskript mit `curl ... | sh` verwendet `neverd-<version>-cli-macos-arm64.tar.xz`; `neverd-<version>-cli-macos-arm64.zip` steht zum manuellen Herunterladen bereit. Installationen mit `curl ... | sh` funktionieren direkt, und eine manuell im Browser heruntergeladene ZIP-Datei erfordert kein `xattr` mehr, da macOS die Notarisierung beim ersten Start online prüft. CLI-Pakete enthalten auf keiner Plattform die Signaturdatenbank; sie wird bei Bedarf heruntergeladen. Das CLI-Paket enthält außerdem den Terminal-Arbeitsbereich von Harness und die dafür benötigte Laufzeit. Starten Sie ihn mit `neverd-harness-tui` oder dem Kurznamen `ndh-tui`.

**Installation der Desktop-Version.** Laden Sie die Desktop-Pakete von [GitHub Releases](https://github.com/NeverSight/NeverD/releases) herunter. Ab dem Nightly `v3389.0.1-nightly.20270101` gibt es für macOS zwei Desktop-Pakete:

- **Signiert und notarisiert (empfohlen):** `neverd-<version>-macos-arm64.pkg` ist mit Developer ID signiert und von Apple notarisiert. Installieren Sie es direkt, ohne Gatekeeper-Warnung und ohne `xattr`-Schritt. Es enthält nicht die umfangreiche Signaturdatenbank. Wenn Sie zum ersten Mal Signaturen anwenden, bietet die Desktop-Arbeitsumgebung an, die Datenbank von GitHub nach `~/Library/Application Support/NeverD/signature` herunterzuladen; dafür ist eine Internetverbindung erforderlich. Wenn `NEVERD_SIGNATURE_DIR` auf ein Verzeichnis mit einer vorhandenen Signaturdatenbank verweist, kann NeverD die Datenbank stattdessen von dort lesen.
- **Unsigniert:** `neverd-<version>-macos-arm64.tar.xz` ist nicht signiert, enthält aber die Signaturdatenbank und funktioniert daher offline. Führen Sie vor dem ersten Start `xattr -dr com.apple.quarantine <path>` aus.

Unter Linux und Windows enthalten die vollständigen Desktop-Pakete weiterhin die Signaturdatenbank.

**Installation unter Windows.** Wählen Sie passend zu Ihrem Computer `<arch>` = `x64` oder `arm64`. Beide Desktop-Pakete enthalten die Signaturdatenbank.

- **Installationsprogramm (empfohlen):** Führen Sie `neverd-<version>-windows-<arch>-setup.exe` aus. Standardmäßig werden Administratorrechte angefordert und NeverD wird für alle Benutzer in `%ProgramFiles%\NeverD` installiert. Alternativ können Sie es nur für den aktuellen Benutzer in `%LOCALAPPDATA%\Programs\NeverD` installieren. Es erstellt Startmenü-Verknüpfungen für NeverD und NeverD Harness sowie standardmäßig Desktop-Verknüpfungen und einen PATH-Eintrag für die Kommandozeilenwerkzeuge. Die integrierte Updatefunktion aktualisiert die installierte Version automatisch mit dem neueren Installationspaket. Sie können das neuere Installationsprogramm auch manuell ausführen, um die vorhandene Installation zu aktualisieren. Zum Deinstallieren verwenden Sie Windows-Einstellungen → Apps; Benutzerdaten in AppData bleiben erhalten.
- **Portable ZIP-Datei:** Entpacken Sie die gesamte `neverd-<version>-windows-<arch>.zip` in einen leeren Ordner und führen Sie `bin\neverd-gui.exe` oder `bin\neverd-harness-gui.exe` aus. Die ZIP-Datei erstellt keine Verknüpfungen.
- **PowerShell-CLI:** Installieren Sie nur die eigenständigen Kommandozeilenwerkzeuge einschließlich des Terminal-Arbeitsbereichs mit `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

Die Windows-Pakete sind derzeit nicht signiert. Wenn Sie ein im Browser heruntergeladenes Installationsprogramm zum ersten Mal ausführen, zeigt Windows SmartScreen möglicherweise eine Warnung über einen unbekannten Herausgeber an. Wählen Sie einmalig **Weitere Informationen → Trotzdem ausführen**. Die installierten Anwendungen zeigen diese Warnung nicht erneut an. Die Installation der CLI mit dem PowerShell-Befehl löst SmartScreen nicht aus.

**Mobile Unterstützung (experimentelle CLI):** `neverd mobile` rekonstruiert Java aus [Android](android.md)-APK, DEX und smali sowie natives C und unterstützte Objective-C-/Swift-Quellen aus [iOS](ios.md)-IPA, `.app` und Mach-O. JSON-Berichte beschreiben Ergebnisse und Abdeckung. Beginnen Sie mit dem [mobilen Überblick](mobile.md); Befehle und Grenzen stehen in den Plattformleitfäden.

Englische Anleitungen liegen direkt unter `docs/`. Übersetzungen sind in `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/` und `zh-TW/` gruppiert. Jedes Sprachverzeichnis enthält den Index `README.md`, die Projektübersicht `project.md`, Fachanleitungen, `CONTRIBUTING.md`, `ATTRIBUTION.md` und `roadmap.md`. Gemeinsame Bilder liegen unter `assets/`.

| Dokument | Beschreibung |
|----------|--------------|
| [README (Deutsch)](project.md) | Überblick, Schnellstart, Build, SDK, CLI |
| [Mitwirken](CONTRIBUTING.md) | Entwicklungsumgebung, Build-Profile, Ablauf, Stil und PR-Anforderungen |
| [Architektur](architecture.md) | IR-Pfade, Komponentengrenzen, striktes Lifting, Supporttiefe und Änderungsorte |
| [Architekturdetails](architecture-details.md) | Instruktions-, Format- und Backend-Verträge hinter dem Architekturleitfaden |
| [Implementierungsprinzipien](../development-principles.md) | Validierung, Fehlerzuständigkeit und spekulative Absicherungen für Implementierung und Review |
| [Instruktionsreferenz](../instruction-reference.md) | Lokale, modellfreie Erklärungen von Maschineninstruktionen in den 11 Oberflächensprachen |
| [IR-Referenz](../ir-reference.md) | Lokale, modellfreie Erklärungen der LowIR- und MedIR-Operationen |
| [Breite Ganzzahlargumente ohne C-Prototyp](../neverd-highc-unprototyped-arguments.md) | Den vollständigen Ganzzahlträger behalten, wenn HighC auf einen Aufruf ohne Prototyp zurückfällt |
| [Gemeinsame terminale Fortsetzungen](../neverd-highir-common-terminal-continuations.md) | Äquivalente terminale HighIR-Fortsetzungen nach einem optionalen Präfix teilen |
| [Bewachte Adressbasen](../neverd-highir-guarded-address-bases.md) | Eine dekodierte Adressbasis benennen, wenn eine Wache sie bereits gegen null prüft |
| [Gemeinsame indirekte Aufrufziele](../neverd-highir-shared-indirect-call-targets.md) | Ein berechnetes indirektes Aufrufziel behalten, das Wachen oder Argumente noch verwenden |
| [Literal-XOR-Gleichheit](../neverd-mba-literal-xor-equality.md) | Ein Literal-XOR in einer Gleichheit fester Breite umkehren, einschließlich abgeflachter Operanden |
| [Beobachtete Flag-Verbraucher](../neverd-mba-observed-flag-consumers.md) | Einzelne beobachtete Flag-Fenster im gemeinsamen MBA-Vereinfacher projizieren |
| [Strukturierte Ausgänge in HighC und LLVMC](../neverd-structured-exception-exits.md) | Wachen, Schleifen und Ausnahmebereichsausgänge in strukturiertem C lesen |
| [x87-Semantikverträge](../x87-semantics.md) | Instruktionserkennung, Darstellung, numerisches Verhalten, Fähigkeitsabfragen und aktuelle Grenzen |
| [x87-Fähigkeitsinventar](../x87-capabilities.md) | Erzeugtes Inventar implementierter x87-Pfade, numerischer Genauigkeit und Architekturzustands |
| [Objektinspektor](object-inspector.md) | Gespeicherte Felder, physische Bereiche und geprüfte Kopien über CLI, Workbench und SDK |
| [Binärvergleich](../binary-diff.md) | Struktureller Vergleich nativer Funktionen, Blöcke und Instruktionen sowie gespeicherte Berichte |
| [Versionsvergleichsgraphen](../binary-diff-lineage.md) | Gespeicherte `.nddiff`-Berichte ohne die ursprünglichen Binärdateien zu einem Versionsgraphen verbinden |
| [Offline-Funktionskorpus](../function-corpus.md) | ELF-Funktionspaare mit bekanntem Einstieg, schreibgeschützte SDK-Ansichten und unabhängige Ausführungsprüfungen |
| [Quellcode- und native Objektpatches](source-patching.md) | Compilerwahl, native Objekte, Bindungen, Ausnahmen, Veröffentlichung und geprüfte Profile |
| [Quellpatch-Verträge](../source-patching-details.md) | Compiler-, Bindungs- und Validierungshistorie hinter dem Quellpatch-Leitfaden |
| [Offline-Sicherheitsprüfung von Modellen](model-scan.md) | GGUF, Safetensors-Shards, zugehörige Vorlagen, ONNX-Struktur und lokale Referenzmodelle |
| [Offline-Webanalyse](web-analysis.md) | C++-Prüfung von Artefakten, Quellen, Bindungen und Maps, Metadatenrichtlinie, SDK und aktueller Prüfumfang |
| [Primitive JavaScript-Umschreibungen](web-source-rewrite-profile.md) | Explizite Durchläufe, lokale Ersetzungsprüfungen, exakte Umkehrung und beleggebundener lokaler Export |
| [Profil für eigenständige Bun-Programme](web-bun-profile.md) | Abgegrenzte ELF-, Thin-Mach-O- und PE-Extraktion für x64/ARM64, ursprüngliche Bereiche und Herkunft festgelegter Testdateien |
| [ASAR-Extraktionsprofil](web-asar-profile.md) | Zuordnung interner und externer Erfassungen, Integritätszustände, Nutzer der Archiveinträge und native Unicode-Abhängigkeit |
| [Electron-Evidenzprofil](web-electron-profile.md) | Erfasste Einstiegspfade, Manifest- und Quellumfang, Fenster- und Bridge-Evidenz sowie mögliche IPC-Kanäle |
| [HTML-Quellprofil](web-html-profile.md) | Begrenztes C++-Skriptinventar, erfasste lokale Referenzen und ursprüngliche Inline-Quellanker |
| [MIPS-Analyse](mips.md) | MIPS32/64-ELF-Profile, Delay-Slots, Ganzzahl-ABI, Validierung und TP-Link-Firmware-Beispiel |
| [RISC-V und PowerPC](riscv-powerpc.md) | RISC-V- und PowerPC-ELF-, EFI- und Modulprofile, Validierung und aktuelle Grenzen |
| [SPARC](../sparc.md) | SPARC32- und SPARC64-ELF-Ganzzahlteilmenge, Delay-Slots und Registerfenster |
| [Xtensa](../xtensa.md) | Xtensa-ELF- und ESP-App-Images, Registerfenster, Literal-Pools und aktuelle Grenzen |
| [AVR](../avr.md) | 8-Bit-AVR-ELF-Programme, Registerpaare, Stackframes und Programmspeicher |
| [Game-Boy-Advance-Cartridges](../game-boy-advance.md) | Lineare Cartridge- und ausdrückliche Multiboot-Erkennung, Cartridge-I/O, das GPIO-Ladungen dynamisch hält, ARM/Thumb-Eintritt, Header-Prüfung und Save-Library-IDs |
| [Motorola 68000](architecture-details.md#motorola-68000) | Experimentelles Integer-Lifting und C-Ausgabe für Big-Endian-68000-ELF-Objekte, statische Programme und lineare Mega-Drive-Cartridges. Flache Images unterstützen außerdem die ausdrückliche Wahl von 68010 und 68020 |
| [Cell SPU](architecture-details.md#cell-spu) | Experimentelle Unterstützung für statische Big-Endian-ELF32-Images im lokalen Speicher. Die C-Ausgabe umfasst Ganzzahl- und Gleitkommaoperationen. Gerätezugriffe brauchen externe Hilfsfunktionen |
| [16-Bit-NE-Module](../ne.md) | Segmentierte NE-Listen, C-Ausgabe der Routinen und aktuelle Grenzen |
| [Tests](testing.md) | Testsuiten, generierte Fixtures, Unicorn-Roundtrips und inkrementelle Befehle |
| [Testdetails](testing-details.md) | Suite-Abdeckung, Fixtures und Validierungsnachweise hinter dem Testleitfaden |
| [Desktop-Arbeitsplatz](gui.md) | Klassische Disassembler-Aufteilung, separater Worker, Projektdatenbanken, Lokalisierung und MCP-Verbindungen |
| [Stackrahmen-Korrekturen](../gui-stack-frame.md) | Kompaktes und vollständiges Stacklayout, Zeigerlokale, Ausrichtung und Projektrahmenkorrekturen |
| [Arrays, Ausrichtung und Enum-Operanden](../gui-data-presentation.md) | Array anlegen, Ausrichtung anlegen und Enum-Operanden im Arbeitsplatz bearbeiten |
| [Anweisungsnavigation](../gui-instruction-navigation.md) | Suche nach Sofortwerten und Anweisungsfolgen, Prüfung einer einzelnen Anweisung und Navigation physischer Register |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Projektgespräche, Modellprotokolle, delegierte Analyse, portable Erinnerungen und GUI-Chat-Plugin |
| [Tool-Center und MCP-Gateway für Harness](harness-tools.md) | Gemeinsamer Katalog lokaler MCP-Server und Prozess-Plugins mit getrennten Freigaben für Harness und externe Clients |
| [Architektur von Harness und der Arbeitsumgebung](harness-architecture.md) | Objektübergreifende Untersuchungen, Belegprüfung und Prüfung von Änderungen im aktiven Projekt |
| [Abschnitte des Analyseabbilds](analysis-sections.md) | Materialisierten Code und Daten über C-ABI, Worker, CLI und Arbeitsoberfläche hinzufügen; native Ansichten und Projektspeicherung |
| [Bibliothekserkennung](library-recognition.md) | Belegte STL-, ATL/MFC-, COM- und libc-Identitäten, Profile und umkehrbares Einklappen von C-Code |
| [Automatische Signaturauswahl](signature-selection.md) | Auswahl gebündelter FLIRT-Pakete für `sigs --auto`, das SDK und die Workbench |
| [Microsoft-Windows-Typbibliotheken](../microsoft-windows-types.md) | Windows-Benutzer- und Kernel-Typbibliotheken aus SDK/WDK erzeugen und die Deklarationspriorität behalten |
| [Reproduzierbare Typbibliotheksdaten](../type-generation-reproducibility.md) | `SOURCE_DATE_EPOCH` für die Hinweisdaten erzeugter Typbibliotheken |
| [Desktop-Validierung](gui-qualification.md) | Gemessene GUI-Nachweise, Paketierungsgrenzen und offene Plattformvalidierung |
| [Quelltextrekonstruktion aus Interpretern](interpreter-recovery.md) | Experimentelle Spezialisierung mit `--devirtualize`, CLI-Kontrollgrößen, Ausführungsvertrag, Nachweise und Grenzen; Beweisvorschläge für verschachtelte Schleifen; explizite Erkennungsbudgets und versionierte C-API; API für exakte Beweise von nativem Code zu LLVM |
| [Windows-Ausnahmerekonstruktion](windows-exception-reconstruction.md) | SEH/C++-Supportmatrix, IR-Vertrag, native Patch-Regeln und PE-Validierung |
| [CPU-Ausführung und Gastumgebungen](emulation.md) | Backend-Auswahl, Gastumgebungen, native Validierung und aktuelle Grenzen |
| [CPU-Ausführung](cpu-execution.md) | Konfiguration, Fähigkeitsabfragen, Backend-Verfügbarkeit und typisierte CPU-Ergebnisse |
| [Remote-Debugging](../remote-debugging.md) | Ein Programm unter einem GDB-Remote-Stub wie gdbserver, lldb-server oder QEMU steuern |
| [Offline-Prüfung von QEMU-Sicherungen](../qemu-save-snapshot.md) | Eine abgeschlossene libvirt-Sicherung auf erfasste CPU/APIC-Felder, ausgewählten Gerätezustand und begrenzte RAM-Lesungen prüfen |
| [Bitvektor-Beweisbackends](solver.md) | Optionale Z3-Beweise, abgesicherte Synthese, unabhängige Tests und Query-Export |
| [Kernel-Images und -Module für Linux und Android](../linux-kernel.md) | Bootformate, Symbolwiederherstellung, Kernel-Exporte, Modullinkung, begrenzte skalare Aufrufe auf i386 und begrenzte Aufrufe auf x86-64 und arm64 |
| [Veröffentlichte Android-GKI-Kernel](android-gki-kernels.md) | Prozess-, I/O- und Modulverträge der veröffentlichten Android-GKI 5.10–6.18 |
| [Gastprozess-Emulation](process-emulation.md) | Linux-ELF-Profil, Prozessstart, Dienste, Grenzen und Tests |
| [Offline-Linux-Netzwerkverträge](../linux-network-contracts.md) | Explizite Resolver-, TCP/UDP-, poll- und epoll-Eingaben für Gastprozess-Workloads |
| [Live-Beobachtungen von Linux-Prozessen](../linux-live-proc.md) | Begrenzte proc-Sichten auf den modellierten Prozess, einschließlich Maps, Tasks und Live-Deskriptorlinks |
| [Explizite Linux-Gerätetransaktionen](../linux-device-contracts.md) | Deskriptoreigene ioctl-Transaktionen und schreibgeschützte Mapping-Schnappschüsse als Analyseeingaben |
| [Native Android-Emulation](../android-native-emulation.md) | Begrenzte API-28-Profile für native Bibliotheken, explizite Eingaben und beobachtbare Fehler |
| [Android-Anwendungsschnappschüsse](../android-application-runtime.md) | Anwendungs-, Klassenlader- und JNI-Laufzeiteingaben für begrenzte native Android-Workloads |
| [Android-Protokoll-Leser](../android-log-reader.md) | Explizite liblog-Schnappschüsse, Text- und Ereignisschreibvorgänge sowie Abbruchprotokolle |
| [Android-Verzeichniserstellung](../android-directory-creation.md) | Begrenzter noatime-tmpfs-Verzeichnisanbieter für explizite Eltern-Schnappschüsse |
| [macOS/iOS-Prozessumgebungen](darwin-emulation.md) | Mach-O-Start, Geräte- und Simulatorplattformen, Darwin-Dienste und Seitenregeln |
| [macOS HVF](macos-hvf.md) | Hardwareausführung mit der Host-ISA, Signaturrechte, Paketierung und Prüfung |
| [Emulation von Windows-Treibern](driver-emulation.md) | Begrenzter x64-WDM/KMDF-Lebenszyklus, Anforderungen, Hardwareszenarien, SEH, PnP-Teilmengen, Backend-Auswahl und Grenzen |
| [Präemptives Treiberscheduling](driver-scheduling.md) | Optionale deterministische Präemption und virtuelle Zeit für x64-Windows-Treiber |
| [Speichersicherheitsprüfung](memory-safety.md) | Heap-Lebensdauer- und Copy-Überlaufanalyse: Identitätsvertrag je Format, Senken-/Quellenkatalog, Urteile, Budgets und JSON-Schema |
| [Native Speichersicherheitsprüfung](memory-safety-scan.md) | CLI- und Workbench-Befehle für Lebensdauer, Initialisierung, Grenzen und Formatstrings |
| [Prozess-Plugin-SDK](process-plugin-sdk.md) | Eigenständiger Python-Helfer, Protokoll und unabhängige Beispiele |
| [Tools-Schicht](tools-layer.md) | Exakte Pluginaufrufe, eingefrorene Verbraucherschritte und Vorgangsprotokolle |
| [GUI-Prozess-Plugins](gui-plugins.md) | Manager, Menüplatzierung, Aufgabenergebnisse und Anbieterprotokoll |
| [NPH-Prozess-Pluginhost](plugin-host.md) | Gemeinsame Eigentümer, Aufgabenzulassung, Protokoll und Prozesslebensdauer |
| [Native Plugins](plugins.md) | Reine C-Deskriptor-ABI, Callbacks und Ereignisse, Build-/Link-Ablauf, Erkennung und Kompatibilitätsregeln |
| [Java-Artefakte wiederherstellen](jvm-recovery.md) | JVM-Klassendateiversionen, JAR-Auswahl, typisierte IR und Rekonstruktion einzelner Java-Methoden |
| [Python-Artefakte wiederherstellen](python-recovery.md) | CPython-Versionsmatrix, PyInstaller-Komponenten, native Analyse und Quelltextvalidierung |
| [Lua-Quelltextwiederherstellung](lua-recovery.md) | Wiederherstellung von Lua-, LuaJIT- und Luau-Quelltext und aktuelle Grenzen |
| [WebAssembly](../wasm.md) | WebAssembly-Binärmodule nach C dekompilieren, mit aktuellen Grenzen |
| [.NET-Assemblys](../cil.md) | CLI-Assemblymethoden nach C dekompilieren, mit aktuellen Grenzen |
| [Externe Bytecode-Profile](../bytecode-profiles.md) | Vom Aufrufer vorgegebene Instruktionssprachen, Kodierungsprofile und begrenzte Beobachtungen |
| [Python-Plugins](python-plugins.md) | Plugin-Entwicklung, Session-/Event-API, Isolation, Tests und Veröffentlichung |
| [Architektur-Plugins](architecture-plugins.md) | Dateien mit dem mitgelieferten Zenella öffnen oder Tiny8 registrieren: Disassemblierung, Kontrollflussgraph und Pseudocode mit F5 |
| [Mobile-Überblick](mobile.md) | Experimentelle Android-/iOS-CLI, Eingaben, Ausgaben, Berichte und Grenzen |
| [Java-Rekonstruktion für Android](android.md) | APK (einschließlich Multidex), DEX, smali-Dateien/-Verzeichnisse → Java; CLI, JSON-Bericht, Fehlerbehandlung, Grenzen und Verifikation |
| [iOS-Quelltextrekonstruktion](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → natives C und unterstützte Objective-C-/Swift-Quelltexte; Layouts, CLI/Export, JSON-Abdeckung, Grenzen und Ausführungstests |
| [EVM-Dekompilation](evm.md) | Eingaben, Hardforks, IR-Stufen, C-/LLVM-Host-ABI, Solidity-Rekonstruktion und Grenzen |
| [Solana-SBF-Dekompilation](sbf.md) | SBF v0-v4, LLVM IR, C-/Rust-Ausgabe, Verifikation und bekannte Grenzen |
| [Qualifikation des festgelegten Solana-SBF-Korpus](../sbf-corpus.md) | Authentifiziertes Programminventar, CALLX-Nachweisbuch und Qualifikationsbefehle |
| [Roadmap](roadmap.md) | Status: Native Formate, EVM und Solana SBF implementiert |
| Übersetzte Dokumentation | Die Sprachlinks oben öffnen den jeweiligen Index und die Projektübersicht |
| [Entpacken gepackter ausführbarer Dateien](unpack.md) | Wiederherstellung gepackter PE32+-Abbilder durch Beobachtung eines begrenzten Gastprozesses: Einstiegsregeln, neu aufgebautes Abbild, Identifikation und Grenzen |
| [Explizite Laufzeitmodule und persistente Ausführung](runtime-modules.md) | Vom Aufrufer gelieferte Binär- und Debug-Dateien, transaktionale Gastzuordnungen und JSON-Zeilen-Ausführung |

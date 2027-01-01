**Sprachen**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: c0788a2ab798f04f35b63c42d39ab22e4bea54ed4c559e3e02df28c57c8ee8b7 -->

[← NeverD-Projekt](project.md)

# NeverD-Dokumentation

Projektüberblick, Build und CLI stehen in der Repository-README. Architektur- und Testreferenzen für Mitwirkende sind hier gebündelt.

Installieren oder aktualisieren Sie die eigenständige CLI unter Linux oder macOS mit `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. Unter Windows PowerShell verwenden Sie `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Legen Sie `NEVERD_CHANNEL=stable` oder `NEVERD_VERSION=v3389.0.1` fest und führen Sie danach `neverd update` aus. Ab dem Nightly `v3389.0.1-nightly.20270101` ist die eigenständige CLI für macOS mit Developer ID signiert und von Apple notarisiert. Das Installationsskript mit `curl ... | sh` verwendet `neverd-<version>-cli-macos-arm64.tar.xz`; `neverd-<version>-cli-macos-arm64.zip` steht zum manuellen Herunterladen bereit. Installationen mit `curl ... | sh` funktionieren direkt, und eine manuell im Browser heruntergeladene ZIP-Datei erfordert kein `xattr` mehr, da macOS die Notarisierung beim ersten Start online prüft. CLI-Pakete enthalten auf keiner Plattform die Signaturdatenbank; sie wird bei Bedarf heruntergeladen.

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
| [Objektinspektor](object-inspector.md) | Gespeicherte Felder, physische Bereiche und geprüfte Kopien über CLI, Workbench und SDK |
| [Quellcode- und native Objektpatches](source-patching.md) | Compilerwahl, native Objekte, Bindungen, Ausnahmen, Veröffentlichung und geprüfte Profile |
| [Offline-Sicherheitsprüfung von Modellen](model-scan.md) | GGUF, Safetensors-Shards, zugehörige Vorlagen, ONNX-Struktur und lokale Referenzmodelle |
| [Offline-Webanalyse](web-analysis.md) | C++-Prüfung von Artefakten, Quellen, Bindungen und Maps, Metadatenrichtlinie, SDK und aktueller Prüfumfang |
| [Primitive JavaScript-Umschreibungen](web-source-rewrite-profile.md) | Explizite Durchläufe, lokale Ersetzungsprüfungen, exakte Umkehrung und beleggebundener lokaler Export |
| [Profil für eigenständige Bun-Programme](web-bun-profile.md) | Abgegrenzte ELF-, Thin-Mach-O- und PE-Extraktion für x64/ARM64, ursprüngliche Bereiche und Herkunft festgelegter Testdateien |
| [ASAR-Extraktionsprofil](web-asar-profile.md) | Zuordnung interner und externer Erfassungen, Integritätszustände, Nutzer der Archiveinträge und native Unicode-Abhängigkeit |
| [Electron-Evidenzprofil](web-electron-profile.md) | Erfasste Einstiegspfade, Manifest- und Quellumfang, Fenster- und Bridge-Evidenz sowie mögliche IPC-Kanäle |
| [HTML-Quellprofil](web-html-profile.md) | Begrenztes C++-Skriptinventar, erfasste lokale Referenzen und ursprüngliche Inline-Quellanker |
| [MIPS-Analyse](mips.md) | MIPS32/64-ELF-Profile, Delay-Slots, Ganzzahl-ABI, Validierung und TP-Link-Firmware-Beispiel |
| [Tests](testing.md) | Testsuiten, generierte Fixtures, Unicorn-Roundtrips und inkrementelle Befehle |
| [Desktop-Arbeitsplatz](gui.md) | Klassische Disassembler-Aufteilung, separater Worker, Projektdatenbanken, Lokalisierung und MCP-Verbindungen |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Projektgespräche, Modellprotokolle, delegierte Analyse, portable Erinnerungen und GUI-Chat-Plugin |
| [Tool-Center und MCP-Gateway für Harness](harness-tools.md) | Gemeinsamer Katalog lokaler MCP-Server und Prozess-Plugins mit getrennten Freigaben für Harness und externe Clients |
| [Architektur von Harness und der Arbeitsumgebung](harness-architecture.md) | Objektübergreifende Untersuchungen, Belegprüfung und Prüfung von Änderungen im aktiven Projekt |
| [Abschnitte des Analyseabbilds](analysis-sections.md) | Materialisierten Code und Daten über C-ABI, Worker, CLI und Arbeitsoberfläche hinzufügen; native Ansichten und Projektspeicherung |
| [Bibliothekserkennung](library-recognition.md) | Belegte STL-, ATL/MFC-, COM- und libc-Identitäten, Profile und umkehrbares Einklappen von C-Code |
| [Desktop-Validierung](gui-qualification.md) | Gemessene GUI-Nachweise, Paketierungsgrenzen und offene Plattformvalidierung |
| [Quelltextrekonstruktion aus Interpretern](interpreter-recovery.md) | Experimentelle Spezialisierung mit `--devirtualize`, CLI-Kontrollgrößen, Ausführungsvertrag, Nachweise und Grenzen; Beweisvorschläge für verschachtelte Schleifen; explizite Erkennungsbudgets und versionierte C-API; API für exakte Beweise von nativem Code zu LLVM |
| [Windows-Ausnahmerekonstruktion](windows-exception-reconstruction.md) | SEH/C++-Supportmatrix, IR-Vertrag, native Patch-Regeln und PE-Validierung |
| [CPU-Ausführung und Gastumgebungen](emulation.md) | Backend-Auswahl, Gastumgebungen, native Validierung und aktuelle Grenzen |
| [CPU-Ausführung](cpu-execution.md) | Konfiguration, Fähigkeitsabfragen, Backend-Verfügbarkeit und typisierte CPU-Ergebnisse |
| [Bitvektor-Beweisbackends](solver.md) | Optionale Z3-Beweise, abgesicherte Synthese, unabhängige Tests und Query-Export |
| [Kernel-Images und -Module für Linux und Android](../linux-kernel.md) | Bootformate, Symbolwiederherstellung, Kernel-Exporte, Modullinkung und begrenzte Aufrufe auf x86-64 und arm64 |
| [Gastprozess-Emulation](process-emulation.md) | Linux-ELF-Profil, Prozessstart, Dienste, Grenzen und Tests |
| [macOS/iOS-Prozessumgebungen](darwin-emulation.md) | Mach-O-Start, Geräte- und Simulatorplattformen, Darwin-Dienste und Seitenregeln |
| [macOS HVF](macos-hvf.md) | Hardwareausführung mit der Host-ISA, Signaturrechte, Paketierung und Prüfung |
| [Emulation von Windows-Treibern](driver-emulation.md) | Begrenzter x64-WDM/KMDF-Lebenszyklus, Anforderungen, Hardwareszenarien, SEH, PnP-Teilmengen, Backend-Auswahl und Grenzen |
| [Speichersicherheitsprüfung](memory-safety.md) | Heap-Lebensdauer- und Copy-Überlaufanalyse: Identitätsvertrag je Format, Senken-/Quellenkatalog, Urteile, Budgets und JSON-Schema |
| [Prozess-Plugin-SDK](process-plugin-sdk.md) | Eigenständiger Python-Helfer, Protokoll und unabhängige Beispiele |
| [Tools-Schicht](tools-layer.md) | Exakte Pluginaufrufe, eingefrorene Verbraucherschritte und Vorgangsprotokolle |
| [GUI-Prozess-Plugins](gui-plugins.md) | Manager, Menüplatzierung, Aufgabenergebnisse und Anbieterprotokoll |
| [NPH-Prozess-Pluginhost](plugin-host.md) | Gemeinsame Eigentümer, Aufgabenzulassung, Protokoll und Prozesslebensdauer |
| [Native Plugins](plugins.md) | Reine C-Deskriptor-ABI, Callbacks und Ereignisse, Build-/Link-Ablauf, Erkennung und Kompatibilitätsregeln |
| [Java-Artefakte wiederherstellen](jvm-recovery.md) | JVM-Klassendateiversionen, JAR-Auswahl, typisierte IR und Rekonstruktion einzelner Java-Methoden |
| [Python-Artefakte wiederherstellen](python-recovery.md) | CPython-Versionsmatrix, PyInstaller-Komponenten, native Analyse und Quelltextvalidierung |
| [Python-Plugins](python-plugins.md) | Plugin-Entwicklung, Session-/Event-API, Isolation, Tests und Veröffentlichung |
| [Architektur-Plugins](architecture-plugins.md) | Dateien mit dem mitgelieferten Zenella öffnen oder Tiny8 registrieren: Disassemblierung, Kontrollflussgraph und Pseudocode mit F5 |
| [Mobile-Überblick](mobile.md) | Experimentelle Android-/iOS-CLI, Eingaben, Ausgaben, Berichte und Grenzen |
| [Java-Rekonstruktion für Android](android.md) | APK (einschließlich Multidex), DEX, smali-Dateien/-Verzeichnisse → Java; CLI, JSON-Bericht, Fehlerbehandlung, Grenzen und Verifikation |
| [iOS-Quelltextrekonstruktion](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → natives C und unterstützte Objective-C-/Swift-Quelltexte; Layouts, CLI/Export, JSON-Abdeckung, Grenzen und Ausführungstests |
| [EVM-Dekompilation](evm.md) | Eingaben, Hardforks, IR-Stufen, C-/LLVM-Host-ABI, Solidity-Rekonstruktion und Grenzen |
| [Solana-SBF-Dekompilation](sbf.md) | SBF v0-v4, LLVM IR, C-/Rust-Ausgabe, Verifikation und bekannte Grenzen |
| [Roadmap](roadmap.md) | Status: Native Formate, EVM und Solana SBF implementiert |
| Übersetzte Dokumentation | Die Sprachlinks oben öffnen den jeweiligen Index und die Projektübersicht |
| [Entpacken gepackter ausführbarer Dateien](unpack.md) | Wiederherstellung gepackter PE32+-Abbilder durch Beobachtung eines begrenzten Gastprozesses: Einstiegsregeln, neu aufgebautes Abbild, Identifikation und Grenzen |

- [Explizite Laufzeitmodule und persistente Ausführung](runtime-modules.md)

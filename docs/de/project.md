**Sprachen**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**KI-freundliche Engine für Binäranalyse und Dekompilierung – 1:1-Lifting auf LLVM-Basis**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; C- und Python-SDKs

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#bauen)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-und-plugins)

[Dokumentation](README.md) · [Android](android.md) · [iOS](ios.md) · [Roadmap](roadmap.md) · [Mitwirken](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## Zulässige Nutzung

KI-gestütztes Reverse Engineering kann inzwischen die Schutzmechanismen von Clients so gut rekonstruieren, dass sich ein reproduzierbarer Bypass veröffentlichen lässt – das erschwert denen die Verteidigung, die diese Clients pflegen. Um das Ökosystem der Client-Sicherheit zu schützen, verwenden Sie NeverD nicht, um Methoden, Code oder Write-ups zu veröffentlichen, die Schutzmechanismen von Clients umgehen, deaktivieren oder zerstören.

Für sicherheitsbezogene Arbeiten setzen Sie NeverD ausschließlich zur Analyse von Malware oder Claude Code ein. Nutzen Sie NeverD nicht, um in ein System einzudringen, einen Dienst zu stören oder zu zerstören, Daten oder Zugangsdaten zu stehlen oder die Netzwerksicherheit anderweitig zu gefährden. Sie sind verpflichtet, die für Sie geltenden Gesetze einzuhalten, und tragen die Folgen eines Missbrauchs; die Autoren und Mitwirkenden haften dafür nicht.

NeverD wird unter der [GNU AGPL Version 3](../../LICENSE) veröffentlicht. Dieser Hinweis ändert die Lizenz nicht – auch nicht deren Gewährleistungsausschluss und Haftungsbeschränkung.

<!-- i18n-section: overview -->

## Überblick

NeverD ist eine Analyse- und Dekompilierungs-Engine für nativen Code und Smart Contracts, die auf **1:1-Lifting auf Instruktionsebene** basiert: Die Semantik ist von Hand geschrieben, sodass jede unterstützte Instruktion ihr beobachtbares Verhalten in der Ausgabe behält. NeverD lädt **PE**, **ELF**, **Mach-O**, klassischen **EVM**-Bytecode und Solana-**SBF**-Programme und erzeugt **LLVM IR**, **C**, **Rust** für SBF, **Solidity** für EVM oder – bei nativen Zielen – eine **umgeschriebene Binärdatei**. Nativer Code wird mit [Capstone](https://www.capstone-engine.org/) dekodiert; EVM und SBF nutzen eigene, versionsabhängige Decoder und eine gestufte IR.

- **Keine stillen Fehler** – Der strikte Modus ist standardmäßig aktiv: Eine Instruktion ohne Lifting-Implementierung löst die Ausnahme `UnliftedInstruction` aus; sie wird weder übersprungen noch erraten noch stillschweigend durch ein `NOP` ersetzt.
- **Eine Pipeline, mehrere Ausgaben** – `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → umgeschriebene PE- / ELF- / Mach-O-Datei (Abschnitts-Trampoline oder direktes Überschreiben).
- **Für KI und Integratoren entwickelt** – CLI, Integratoren und Agenten teilen sich eine Engine, **`libneverd`**, über eine reine C-API mit deterministischen Fehlern und strukturierter Ausgabe in C, LLVM IR und JSON. Keiner von ihnen linkt Capstone, LLVM oder internes C++ direkt.
- **Analyse-Toolkit** – Debug-Informationen, Signaturen, Plugins und optionale Obfuskations-Passes.
- **Gastausführung** – Eingeschränkte Prozesse, native Android-Bibliotheken, [Kernelfunktionen und -module für Linux und Android](../linux-kernel.md) und x64-Windows-Treiber laufen auf Unicorn (x64/ARM64-Softwareausführung) oder, auf passenden Hosts, auf KVM (Linux), WHP (Windows) oder HVF (macOS). Siehe [CPU-Ausführung und Gastumgebungen](emulation.md).

<!-- i18n-section: supported-targets -->

## Unterstützte Ziele

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

Jede Zelle ist implementiert, auch wenn die Integrationstiefe variiert; siehe die [Abdeckungsmatrix der Architektur](architecture.md#support-and-test-depth). Mach-O i386 verwendet Thin-Objektdateien (eine Architektur), weil aktuelles macOS ältere i386-Programme nicht mehr linken kann. Eine statische Bibliothek (`.a` oder `.lib`) wird ein Objektmitglied nach dem anderen geladen; `--archive-member` wählt es aus. Nicht verschlüsselte Programme und Bibliotheken der PlayStation Vita (SELF oder ELF) werden als ARM32-Code geladen; die importierten Systemfunktionen erhalten ihre veröffentlichten Namen.

Die übrigen Ziele haben jeweils eine eigene Anleitung:

| Ziel | Umfang | Anleitung |
|------|--------|-----------|
| **MIPS** ELF | Disassemblierung, CFG-Rekonstruktion, C- und LLVM-Ausgabe. Zugelassene Funktionen lassen sich zu verschiebbarem ELF neu kompilieren, und `neverd patch --relink` baut ausführbare Dateien mit fester Adresse, PIEs und Shared Libraries neu auf. R5900-Dateien der PlayStation 2 (EABI, n32 und o32) werden mit ihrem Integer-Kern, den Multiplikationen der Emotion Engine und ihren 128-Bit-Lade- und Speicherbefehlen dekompiliert. | [MIPS](mips.md) |
| **RISC-V** ELF, UEFI PE, ESP-App-Image | Experimentell. ELF unterstützt Little-Endian-RV32 (ILP32, ILP32D) und -RV64 (LP64, LP64D) mit den Erweiterungen M, A, C und ausgewählten Zba-, Zbb-, Zbs-, Zbkb-, Zcb-, Zicond-, Zicntr-, Zihpm- und Zicsr-Funktionen. Gelinkte EFI-Images für RV32 und RV64 verwenden das Integer-ABI mit M, A, C und Zicsr. App-Images für ESP32-C2, ESP32-C3, ESP32-C6 und ESP32-H2 werden als RV32IMC oder RV32IMAC unter dem Integer-ABI geladen. | [RISC-V und PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF, Wii-U-Modul | Experimentell. PPC32 System V und PPC64 ELFv1 / ELFv2, Big- und Little-Endian: eine skalare Ganzzahl-Teilmenge, skalare Gleitkommaarithmetik auf PPC32, POWER10-Präfixinstruktionen und ein Teil von VMX. Programme und Bibliotheken der Wii U (RPX, RPL) werden als PPC32 geladen. | [RISC-V und PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | Experimentell. SPARC32 (V8, V8+) und SPARC64 (V9), Big-Endian: eine Ganzzahl-Teilmenge mit Delay-Slots, Registerfenstern, PLT-Importen und positionsunabhängigem GCC-Code. | [SPARC](../sparc.md) |
| **Xtensa** ELF, ESP-App-Image | Experimentell. Little-Endian-Code für ESP32 und ESP8266 unter dem Fenster- und dem CALL0-ABI sowie App-Images für ESP32, ESP32-S2 und ESP32-S3: Registerfenster, Literal-Pools, Zero-Overhead-Schleifen, Gleitkomma einfacher Genauigkeit, atomare Operationen und die eigenen Register des Prozessors. | [Xtensa](../xtensa.md) |
| **AVR** ELF | Experimentell. Ausführbare Dateien für 8-Bit-AVR-Mikrocontroller der Kerne avr2 bis avr6, wie avr-gcc und Clang sie linken: 16-Bit-Operationen auf Registerpaaren, der Stack-Frame, Flags, Skip-Befehle und der Programmspeicher. | [AVR](../avr.md) |
| Spielmodul für den **Game Boy Advance** | Experimentell. Erkennung des Headers, Einbindung des ROMs in den Adressraum und Analyse des erreichbaren ARM/Thumb-Codes. | [Spielmodulanalyse](../game-boy-advance.md) |
| **Motorola 68000** ELF und flache Binärdateien | Experimentelle Überführung von Ganzzahlbefehlen in die IR und C-Ausgabe für Big-Endian-Objektdateien, statisch gelinkte Programme und linear abgebildete Mega-Drive-Module. Für flache Binärdateien lässt sich auch der 68010 oder 68020 auswählen. | [68000-Analyse](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | Experimentelle Unterstützung für statisch gelinkte Big-Endian-ELF32-Abbilder im lokalen Speicher. Die C-Ausgabe umfasst Ganzzahl- und Gleitkommaoperationen. Gerätezugriffe erfordern externe Hilfsfunktionen. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Alle 150 bis Fusaka vergebenen Opcodes → LLVM `i256`, C23 `_BitInt(256)` und Solidity. | [EVM](evm.md) |
| **Solana SBF** | ELF-Programme v0–v4 → LLVM, portables C11 und sicheres Rust. | [Solana SBF](sbf.md) |
| **Android / iOS** | Experimentelles `neverd mobile`: APK, DEX und smali → Java; IPA, `.app` und Mach-O → C, Objective-C und Swift; JSON-Berichte. | [Überblick](mobile.md), [Android](android.md), [iOS](ios.md) |

RISC-V, PowerPC, SPARC, Xtensa und AVR unterstützen striktes Lifting, CFG-Rekonstruktion sowie strukturierte C- und LLVM-Ausgabe; natives Umschreiben ist für sie noch nicht verfügbar.

<!-- i18n-section: how-it-works -->

## So funktioniert es

```text
Binärdatei (PE / ELF / Mach-O)
  → Loader + DebugInfo
  → Capstone-Dekodierung
  → LowIR     architekturneutrale NdOps · CFG
  → MedIR     Typen · ABI · Aufrufe · Speicher · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → Binärdatei

EVM (roh / hex / Compiler-Artefakt)
  → Runtime-Normalisierung + Hardfork-abhängige Dekodierung
  → EVM LowIR → EVM-Stack-SSA-MedIR → rekonstruierte EVM HighIR
       ├─ lift        → verifiziertes LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) oder Solidity-Rekonstruktion

Solana SBF ELF (v0-v4)
  → versionsabhängiger Legacy-/Strict-Loader + Verifier
  → SBF LowIR → normalisierte MedIR → rekonstruierte SBF HighIR
       ├─ lift        → verifizierte LLVM-i64-Runtime-ABI
       └─ decompile   → portables C11 oder sicheres stabiles Rust
```

| Stufe | Aufgabe |
|-------|---------|
| **LowIR** | Rund 80 `NdOp`-Opcodes + CFG |
| **MedIR** | Typen, Aufrufkonventionen, Speichermodell, SSA |
| **HighIR** | Strukturierter Kontrollfluss (`if` / `while` / `for`) |
| **LLVM** | Optimieren, C ausgeben oder Maschinencode erzeugen |

<!-- i18n-section: quick-start -->

## Schnellstart

```bash
# Bauen (der erste Build kompiliert auch den LLVM-Fork; siehe „Bauen“)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Liften, dekompilieren, patchen
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# Untersuchen
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## CLI-Installation und Update

Installieren oder aktualisieren Sie die eigenständige CLI unter Linux oder macOS:

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Installieren oder aktualisieren Sie die eigenständige CLI in Windows PowerShell:

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Die ZIP-Archive der CLI und der Desktopversion für Windows enthalten `bin/` direkt im Stammverzeichnis. Entpacken Sie bei der manuellen Installation das gesamte Archiv in einen leeren Ordner nur für NeverD. Bei Updates wird dieser Ordner ersetzt.

Der Standardkanal ist nightly. Legen Sie Kanal oder veröffentlichtes Tag mit `NEVERD_CHANNEL=stable` oder `NEVERD_VERSION=v3389.0.1` fest. Nach der Installation lädt `neverd update` das passende CLI-Archiv für diese Installation.

Das CLI-Paket enthält außerdem den Terminal-Arbeitsbereich von Harness und die dafür benötigte Laufzeit. Starten Sie ihn mit `neverd-harness-tui` oder dem Kurznamen `ndh-tui`.

Ab dem Nightly `v3389.0.1-nightly.20270101` ist die eigenständige CLI für macOS mit Developer ID signiert und von Apple notarisiert. Das Installationsskript mit `curl ... | sh` verwendet `neverd-<version>-cli-macos-arm64.tar.xz`; `neverd-<version>-cli-macos-arm64.zip` steht zum manuellen Herunterladen bereit. Installationen mit `curl ... | sh` funktionieren direkt. Wenn Sie die ZIP-Datei manuell im Browser herunterladen, müssen Sie `xattr` nicht mehr ausführen: macOS prüft die Notarisierung beim ersten Start online.

CLI-Pakete enthalten auf keiner Plattform die Signaturdatenbank; sie wird bei Bedarf heruntergeladen.

**Mit einem KI-Assistenten:** Fügen Sie den Pfad, der nach `AI skill:` angezeigt wird, in eine Anfrage wie diese ein:

> Lies `<path-to-SKILL.md>` und zeige mir, wie ich mit NeverD das Format und die Architektur einer Binärdatei bestimme.

Wenn Sie das Archiv selbst entpackt haben, verwenden Sie `bin/skills/neverd-cli/SKILL.md` im entpackten Verzeichnis. Lassen Sie `references/` neben dieser Datei. Das Installationsprogramm registriert den Skill nicht und ändert keine Einstellungen Ihres Assistenten.

Im interaktiven Terminal gibt `neverd update` denselben Pfad nach erfolgreichem Austausch der portablen Installation auf der Standardfehlerausgabe aus. Hat eine ältere CLI das Update ausgeführt, zeigt der erste interaktive Textbefehl den Pfad einmalig an, sofern das passende CLI-Archiv noch im Update-Cache liegt. Bei JSON-Ausgabe, umgeleiteten Datenströmen, CI und unbeaufsichtigten Updates (`--yes` oder `--apply`) erscheint der Hinweis nicht und bleibt für später vorgemerkt.

<!-- i18n-section: building -->

## Bauen

**Voraussetzungen:** CMake ≥ 3.20 · Ninja · ein C++20-Compiler · Git-Submodule (einschließlich LLVM-Fork und Capstone)

Beim ersten Build kompiliert NeverD den LLVM-Fork aus dem Quellcode, was oft 30–60 Minuten dauert; spätere Builds sind inkrementell. Die Presets in `CMakePresets.json` heißen `release`, `relwithdebinfo` und `debug`.

| Ausgabe | Beschreibung |
|---------|--------------|
| `build/bin/neverd` | Einheitliche CLI |
| `build/bin/libneverd.*` | Shared Library der Engine |
| `build/bin/sdk/` | Kanonisches Include-Stammverzeichnis des C-SDK; behalten Sie die Hierarchie `neverd/sdk/` bei, etwa in `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | Typisiertes Python-Plugin-Paket mit Beispielen |
| `build/bin/signature/` | Mitgelieferte Signaturbibliotheken |
| `build/bin/skills/neverd-cli/SKILL.md` | Offline-Skill für die CLI und lokale Referenzen |

Tests führen Sie so aus:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` führt alle Tests aus; `check-neverd-semantic` nur die semantischen Unicorn-Roundtrips. [NeverD testen](testing.md) behandelt gezielte Targets, CTest-Labels, Fixture-Voraussetzungen und das formatübergreifende Rewrite-Raster.

| CMake-Option | Standard | Beschreibung |
|--------------|----------|--------------|
| `NEVERD_BUILD_SHARED` | `ON` | `libneverd` bauen |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Plugin-Unterstützung für CPython 3.10+ einbetten |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Die Beispiel-Plugins bauen |
| `BUILD_TESTING` | `OFF` | Die Unit-Tests bauen |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Von Unicorn abhängige semantische Tests (bei `BUILD_TESTING=ON`) |

Wenn Gatekeeper einen selbst kompilierten macOS-Build wegen der Quarantäne blockiert, führen Sie vor dem Start `xattr -dr com.apple.quarantine <path>` für diesen Build aus.

<!-- i18n-section: desktop-workbench -->

## Desktop-Arbeitsumgebung

Die optionale [Desktop-Arbeitsumgebung](gui.md) folgt Layout und Tastenkürzeln klassischer interaktiver Disassembler und bietet Ansichten für Disassembly, Graph, Pseudocode, IR, Hex und Listen, ein Theme im Stil von Visual Studio Code, 11 Oberflächensprachen und `.nddb`-Projektdatenbanken. Die Analyse läuft in einem separaten Worker-Prozess ohne Qt-Abhängigkeit, sodass reine CLI-Builds unabhängig von Qt bleiben. Der [Validierungsnachweis](gui-qualification.md) listet die unterstützten Workflows und die vor einem Release noch nötigen Plattformprüfungen auf.

![Desktop-Arbeitsumgebung von NeverD im dunklen Theme: Funktionsliste, AArch64-Disassembly, Pseudocode und Ausgabefenster](../assets/neverd-workbench.jpg)

**Installation der Desktop-Version.** Laden Sie die Desktop-Pakete von [GitHub Releases](https://github.com/NeverSight/NeverD/releases) herunter. Ab dem Nightly `v3389.0.1-nightly.20270101` gibt es für macOS zwei Desktop-Pakete:

- **Signiert und notarisiert (empfohlen):** `neverd-<version>-macos-arm64.pkg` ist mit Developer ID signiert und von Apple notarisiert. Installieren Sie es direkt, ohne Gatekeeper-Warnung und ohne `xattr`-Schritt. Es enthält nicht die umfangreiche Signaturdatenbank. Wenn Sie zum ersten Mal Signaturen anwenden, bietet die Desktop-Arbeitsumgebung an, die Datenbank von GitHub nach `~/Library/Application Support/NeverD/signature` herunterzuladen; dafür ist eine Internetverbindung erforderlich. Wenn `NEVERD_SIGNATURE_DIR` auf ein Verzeichnis mit einer vorhandenen Signaturdatenbank verweist, kann NeverD die Datenbank stattdessen von dort lesen.
- **Unsigniert:** `neverd-<version>-macos-arm64.tar.xz` ist nicht signiert, enthält aber die Signaturdatenbank und funktioniert daher offline. Führen Sie vor dem ersten Start `xattr -dr com.apple.quarantine <path>` aus.

Unter Linux und Windows enthalten die vollständigen Desktop-Pakete weiterhin die Signaturdatenbank.

**Installation unter Windows.** Wählen Sie passend zu Ihrem Computer `<arch>` = `x64` oder `arm64`. Beide Desktop-Pakete enthalten die Signaturdatenbank.

- **Installationsprogramm (empfohlen):** Führen Sie `neverd-<version>-windows-<arch>-setup.exe` aus. Standardmäßig werden Administratorrechte angefordert und NeverD wird für alle Benutzer in `%ProgramFiles%\NeverD` installiert. Alternativ können Sie es nur für den aktuellen Benutzer in `%LOCALAPPDATA%\Programs\NeverD` installieren. Es erstellt Startmenü-Verknüpfungen für NeverD und NeverD Harness sowie standardmäßig Desktop-Verknüpfungen und einen PATH-Eintrag für die Kommandozeilenwerkzeuge. Die integrierte Updatefunktion aktualisiert die installierte Version automatisch mit dem neueren Installationspaket. Sie können das neuere Installationsprogramm auch manuell ausführen, um die vorhandene Installation zu aktualisieren. Zum Deinstallieren verwenden Sie Windows-Einstellungen → Apps; Benutzerdaten in AppData bleiben erhalten.
- **Portable ZIP-Datei:** Entpacken Sie die gesamte `neverd-<version>-windows-<arch>.zip` in einen leeren Ordner und führen Sie `bin\neverd-gui.exe` oder `bin\neverd-harness-gui.exe` aus. Die ZIP-Datei erstellt keine Verknüpfungen.
- **PowerShell-CLI:** Installieren Sie nur die eigenständigen Kommandozeilenwerkzeuge einschließlich des Terminal-Arbeitsbereichs mit `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

Die Windows-Pakete sind derzeit nicht signiert. Wenn Sie ein im Browser heruntergeladenes Installationsprogramm zum ersten Mal ausführen, zeigt Windows SmartScreen möglicherweise eine Warnung über einen unbekannten Herausgeber an. Wählen Sie einmalig **Weitere Informationen → Trotzdem ausführen**. Die installierten Anwendungen zeigen diese Warnung nicht erneut an. Die Installation der CLI mit dem PowerShell-Befehl löst SmartScreen nicht aus.

<!-- i18n-section: cli -->

## CLI

`neverd --version` zeigt die Version von NeverD und die zum Erstellen verwendete LLVM-Version an.

Mit `neverd objdump` im [Objektinspektor](object-inspector.md) lassen sich gespeicherte Felder prüfen. `neverd objedit` zeigt eine Änderungsvorschau und exportiert eine Kopie.

```text
neverd <command> [options] <binary>
```

`neverd --help` listet alle Befehle auf, `neverd <command> --help` deren Optionen.
`neverd --check-update` meldet die aktuelle Release-Kennung und ob eine neuere Version vorliegt. `neverd update` lädt das passende Release für diese Installation herunter und prüft es.

<!-- i18n-section: pipeline -->

### Pipeline-Befehle

| Befehl | Ausgabe | Beschreibung |
|--------|---------|--------------|
| `lift` | `.ll` | Nach LLVM IR liften |
| `decompile` | `.c` / `.sol` / `.rs` | C, EVM-Solidity oder SBF-Rust, per `--language` gewählt |
| `decompile --check-all` | Zähler | Erzeugt für jede geladene Funktion Standard-C; jeder Rumpf wird nach der Prüfung verworfen |
| `decompile --llvm` | `.c` | Über LLVM IR und den Optimierer |
| `decompile --stack-layout` | `.c` | Im C-Text das vollständige Stacklayout statt der kompakten lokalen Variablen anzeigen, auch mit `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | Eigenständige lokale Variablen nach dem [Versatz zum Stackpointer (SP) beim Funktionseintritt](../gui-stack-frame.md) benennen, z. B. `local_C` für SP − 12 |
| `decompile --devirtualize` | `.c` + optionales JSON | Experimentelle x64-Interpreter-Rekonstruktion; erfordert `--func`; siehe [Vertrag und Beispiele](interpreter-recovery.md) |
| `fast-decompile` | `.c` | Schneller Pseudocode zum Lesen; nicht rekompilierbar |
| `decompile --inline-asm` | text / JSON | Schreibgeschützte Liste in der Funktionssignatur; `--asm-syntax=auto|intel|att` auf x86; `--language=c` erzwingt die C-Hülle |
| `wasm` | `.c` / JSON | [WebAssembly-Binärmodule](../wasm.md) |
| `cil` | `.c` / JSON | [Verwaltete .NET-Assemblys](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [Externe Dekodierprofile und begrenzte Beobachtungen](../bytecode-profiles.md) |
| `web` | JSON | [Offline-Analyse von JavaScript, Source Maps, Archiven und Paketen](web-analysis.md) |
| `java` | Java / JVM-IR / Bytecode / JSON | [Class-Dateien und Multi-Release-JARs](jvm-recovery.md) |
| `python` | `.py` / JSON / native Komponenten | [Rekonstruktion von CPython- und PyInstaller-Artefakten](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Quelltextrekonstruktion für Lua, LuaJIT und Luau](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Experimentell: [Android](android.md), [iOS](ios.md) |
| `patch` | Binärdatei | Maschinencode umschreiben |
| `patch-bytes` | Binärdatei | Byte-Patches an Ort und Stelle vorschauen, anwenden, zurücknehmen oder exportieren |
| `ne` | Listing / C | [16-Bit-NE-Module](../ne.md) |
| `unpack` | Binärdatei | [Entpacken gepackter ausführbarer Dateien](unpack.md) |

Zur Ansicht behalten `decompile --func` (standardmäßig C) und die Seiten für C und LLVM-zu-C in der Workbench eine Teilansicht bei, wenn ein Befehl das vollständige Lifting verhindert. Sie zeigt Pseudocode pro Befehl und markiert abgelehnte Stellen mit Inline-Assembler und Adresse. Eine unbekannte Befehlslänge stoppt nur diesen Pfad, nicht die anderen bekannten Blöcke. Die Ausgabe lässt sich nicht als C neu kompilieren. `--check-all`, die Ausgabe der gesamten Einheit und das native Lifting melden weiterhin die ursprüngliche Ablehnung.

```bash
# Pseudocode in der Sprache des Programms (C++, Rust, Go oder C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# Optionale Transformationen für eine native Funktion (gewöhnliches HighC überspringt sie)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# Schreibgeschützte native Anweisungen in der Funktionssignatur
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# Interpreter-Rekonstruktion
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

Quellcode-Patches können Clang, den gewöhnlichen NeverC-Modus oder GCC über die [verifizierten Quell-/Objektprofile](source-patching.md) nutzen. Native Objekte behalten den ursprünglichen Maschinencode; Compiler-/Runtime-Kompatibilität und Ausnahmeweitergabe werden pro Profil geprüft.

Gibt eine 32-Bit-ARM-Binärdatei den ARM/Thumb-Modus einer Funktion nicht an, legen Sie den Modus des Einstiegspunkts vor dem Dekompilieren fest. Wiederholen Sie die Option für weitere Einstiegspunkte und verwenden Sie bei Bedarf `:arm`:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

Eine Angabe, die den verifizierten Metadaten der Binärdatei widerspricht, lässt das Laden fehlschlagen; eine gültige wirkt sich nur auf ihren eigenen Einstiegspunkt aus. Die C-API bietet dieselbe Einstellung vor dem Laden über `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### Analysebefehle

| Befehl | Zweck |
|--------|-------|
| `info` / `dashboard` / `headers` | Metadaten und Überblick |
| `funcs` | Gefundene Funktionen |
| `identify` | Arten, wie NeverD eine Datei laden kann, wie im Ladedialog |
| `disasm` | Disassembliert eine Funktion per Name oder Adresse mit `--func`; mit `--instruction` und einer Hexadezimaladresse lässt sich ihre rekonstruierte LowIR untersuchen |
| `objdump` / `objedit` | [Objektinspektor](object-inspector.md) |
| `isa` | [Maschineninstruktionen in den 11 Oberflächensprachen erklären](../instruction-reference.md) |
| `ir` | [LowIR- und MedIR-Operationen in den 11 Oberflächensprachen erklären](../ir-reference.md) |
| `sym-explore` | Begrenzte Pfadexploration der nativen LowIR (`--func`; JSON-Ausgabe) |
| `concolic` | Durch Wiedergabe geprüfte LowIR-Seeds für bedingte Zweige |
| `simplify` | [Einen Bitvektorausdruck vereinfachen](solver.md) |
| `optimize-ir` | Textuelles LLVM IR transaktional optimieren |
| `scan --gguf` | [Lokale Modelle prüfen, Tensoren vergleichen und einen separaten GGUF-Neuaufbau verifizieren](model-scan.md) |
| `scan` | [Objektlebensdauer, Initialisierung, Grenzen und Formatstrings prüfen (JSON)](memory-safety-scan.md) |
| `hex` | Hexdump an einer Adresse |
| `cfg` / `callgraph` | CFG / Aufrufgraph (JSON; optional DOT oder SVG) |
| `paths` | Aufrufpfade zwischen Funktionen über Wegpunkte |
| `calltree` | Aufrufer und Aufgerufene einer Funktion bis zu einer gewählten Tiefe |
| `xrefs` | Querverweise |
| `switches` | Switch-Sprungtabellen aus der Ganzprogrammanalyse |
| `types` | Lokale Typen, Layout und Quellwiedergabe |
| `items` | Datenelemente definieren oder auflisten |
| `operands` | Operanden in einer gewählten Basis anzeigen oder diese Formate auflisten |
| `function-edits` | Funktionsänderungen erstellen, löschen oder auflisten |
| `analysis-sections` | [Analyse-Imageabschnitte auflisten, hinzufügen oder entfernen](analysis-sections.md) |
| `strings` / `search` | Strings / Byte- oder Textsuche |
| `imports` / `exports` / `symbols` / `relocs` | Tabellen |
| `segments` / `sections` / `entrypoints` | Layout |
| `diff` | Zwei Binärdateien vergleichen (`-a` / `-b`) |
| `lineage` | [Funktionen über behaltene Binärvergleiche verfolgen](../binary-diff-lineage.md) |
| `bench` | Benchmark-Harness (JSON-Zeitmessungen) |
| `sigmaker` / `sigmaker --verify` | Erzeugt `.pat`-Dateien aus statischen Bibliotheken |
| `emulate` | [Emulation von Gastprozessen](process-emulation.md) |
| `emulate-driver` | [Emulation von Windows-Treibern](driver-emulation.md) |
| `execution` | [Eine dauerhafte Arbeitslast mit JSON-Zeilen steuern](runtime-modules.md) |
| `cpu-capabilities` | [CPU-Konfiguration, Fähigkeiten und Backends abfragen](cpu-execution.md) |
| `x87-capabilities` | [Begrenzte x87-Semantikfähigkeiten melden](../x87-semantics.md) |
| `translate-object` | [Eine begrenzte x86-64-Teilmenge in ein geprüftes AArch64-Objekt übersetzen](architecture-details.md) |
| `debug` | [Remote-Debugging](../remote-debugging.md) |
| `sigs` | Signaturmuster (`--auto`) |
| `modules` | Explizite Laufzeitmodulressourcen prüfen oder validieren |
| `rename` / `annotate` / `bookmarks` | Sitzungsannotationen |
| `export` | Ergebnisse exportieren |
| `arch` | [Mit einem Prozessor-Plugin in Python Disassemblierung, Kontrollflussgraph oder Pseudocode anzeigen (Beispiele: Tiny8 und Zenella)](architecture-plugins.md) |
| `plugins` | Plugins auflisten oder ausführen |
| `setup-git` / `merge-project` | Git-Freigabe und Drei-Wege-Merge für NeverD-Projekte einrichten |

Die meisten Analysebefehle akzeptieren `--json`. `sigs --auto` wählt den mitgelieferten Signatursatz, der zu Format, Architektur und Bitbreite passt (siehe [Signaturauswahl](signature-selection.md)). `sigs --fetch` installiert die Bibliothek in `signature/` neben dem Programm bzw. der `.app`. Nur mit einem Zertifikat signierte macOS-Pakete verwenden den Benutzerordner Application Support. Im Terminal zeigt `sigs --fetch` die Downloadgröße an und fragt nach einer Bestätigung. Mit `--yes` startet der Download ohne Rückfrage. Diese Option ist erforderlich, wenn die Standardeingabe kein Terminal ist. Große geparste Bibliotheken werden im Cache-Verzeichnis des Benutzers zwischengespeichert; `NEVERD_SIGNATURE_CACHE` benennt ein anderes Verzeichnis, und `off` deaktiviert den Cache.

<!-- i18n-section: sdk-and-plugins -->

## SDK und Plugins

Integratoren nutzen die **reine C-API** von `libneverd`:

| Header | Aufgabe |
|--------|---------|
| `NeverDCAPI.h` | Sitzung, Lift, Dekompilierung, Patch, IR / CFG, Annotationen |
| `NeverDPlugin.h` | ABI für Plugins als dynamische Bibliothek |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

Für EVM wählt `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` ausdrücklich Solidity; das ältere `neverd_decompile_all` gibt weiterhin C aus. Siehe die [EVM-C-API-Beispiele](evm.md#c-api).

Native Shared Libraries und Python-`.py`-Dateien teilen sich einen Plugin-Lebenszyklus und werden in `<neverd-dir>/plugins`, `~/.neverd/plugins` und `$NEVERD_PLUGIN_PATH` automatisch erkannt. Das native Beispiel bauen Sie mit `-DNEVERD_BUILD_PLUGINS=ON`; der [Leitfaden zu nativen Plugins](plugins.md) behandelt Deskriptor, Callbacks, Build-Schritte und ABI-Regeln. Die Python-Unterstützung ist standardmäßig aktiv und lässt sich mit `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF` deaktivieren; der [Leitfaden zu Python-Plugins](python-plugins.md) beschreibt das typisierte SDK und den Paket-Workflow.

Registrieren Sie lokale stdio-MCP-Server und Prozess-Plugins einmal im [Tool-Center von Harness](harness-tools.md). Erteilen Sie Harness und externen Clients getrennt Zugriff. Pro Client genügt ein Eintrag für das MCP-Gateway.

<!-- i18n-section: contributing -->

## Mitwirken

Die gesamte Entwicklung wird im Branch **`dev`** zusammengeführt. [CONTRIBUTING.md](CONTRIBUTING.md) behandelt Einrichtung, Release- und Debug-Builds, Code-Stil, gezielte Tests und die Anforderungen an Pull Requests. Die Leitfäden zu [Architektur](architecture.md), [Architekturdetails](architecture-details.md), [Implementierungsprinzipien](../development-principles.md), [Tests](testing.md) und [Testdetails](testing-details.md) ordnen gängige Änderungen dem Code und den Test-Suites zu, die dafür zuständig sind.

<!-- i18n-section: license -->

## Lizenz

NeverD steht ausschließlich unter der [GNU AGPL Version 3](../../LICENSE). Wenn Sie unter dieser Lizenz stehenden Code oder Anpassungen davon weitergeben (auch bei KI-/LLM-gestützter Wiederverwendung und LLVM-basierten Codetransformationen), behalten Sie dessen Urheberrechts-, Lizenz- und Gewährleistungshinweise sowie die in [NOTICE](../../NOTICE) genannte Projektzuordnung und den Quellverweis bei. [Urheberangaben und Quellenangaben](ATTRIBUTION.md) beschreibt Anforderungen, Geltungsbereich und Beispiele; für nachvollziehbare Verweise zitieren Sie die Quelldatei und die genaue Version oder den Commit. [CITATION.cff](../../CITATION.cff) liefert Metadaten zur Softwarezitierung, doch eine Zitierung ersetzt nicht die Einhaltung der Lizenz.

LLVM-Komponenten behalten ihre Lizenz Apache-2.0 WITH LLVM-exception, und Capstone sowie die übrigen [Drittquellen](../../third_party/README.md) behalten ihre eigenen Lizenzen.

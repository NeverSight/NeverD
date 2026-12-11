**Sprachen**: [English](../gui-qualification.md) | [简体中文](../zh-CN/gui-qualification.md) | [繁體中文](../zh-TW/gui-qualification.md) | [日本語](../ja/gui-qualification.md) | [한국어](../ko/gui-qualification.md) | [Français](../fr/gui-qualification.md) | [Deutsch](gui-qualification.md) | [Español](../es/gui-qualification.md) | [Italiano](../it/gui-qualification.md) | [Русский](../ru/gui-qualification.md) | [العربية](../ar/gui-qualification.md)

[← Dokumentationsindex](README.md)

# Desktop-Validierung

> Diese Seite fasst die [englische Dokumentation](../gui-qualification.md) zusammen. Sie enthält das Gelieferte, die jüngste Linux-Validierung und die noch offene Abnahmearbeit; die historischen Ergebnisse zu macOS und Qt Quick stehen in der englischen Dokumentation.

Hier ist die erste lauffähige Implementierung für Issue #108 festgehalten. Sie behauptet nicht, dass alle Release-Kriterien von P0 bis P4 erfüllt sind, und ihre historischen Ergebnisse sagen nichts über die aktuelle Qt-6.12-Basis aus.

## Geliefert und lokal erprobt

- Eine optionale Qt-Widgets-Anwendung, ein getrennter, Qt-freier Worker mit C-ABI und eine eigenständig gebaute CLI. Die GUI-Programmdatei hängt weder von der Engine noch von LLVM ab.
- Der klassische Disassembler-Desktop ab dem ersten Start: Funktionsliste, lineares Disassembly und Graph, Pseudocode und IR, Hex, Importe, Exporte, Namen, Strings, Segmente, Lesezeichen, Querverweise, Ausgabe mit Befehlszeile, Navigationsband und Statusleiste, dazu die klassischen Standardkürzel, die Visual-Studio-Code-Farben Dark+ und Light+ und SVG-Symbole, meist Codicons (CC BY 4.0) in je einer Farbe pro Befehlsart.
- `.nddb`-Projektdatenbanken, die Eingabe, Begleitzustand und Zustand der Arbeitsumgebung enthalten und transaktional mit paralleler Blockkompression geschrieben werden.
- Atomare Kommentare und Umbenennungen, ein an die Eingabe gebundener Verlauf für Rückgängig und Wiederholen, ein Wiederherstellungsjournal, eine von CLI und Worker gemeinsam genutzte Schreibsperre sowie Speichern, Verwerfen oder Abbrechen bei Sitzungswechseln.
- Schreibgeschützte deklarative Abfragebeiträge, Headless-MCP, ausdrücklich aktivierte Anbindung an das aktive GUI-Projekt und manuelle stdio- und Streamable-HTTP-Verbindungen mit begrenztem Verlauf und Abbruch.
- Alle 11 mitgelieferten Sprachen: 469 übersetzte Quellschlüssel, Prüfungen auf Platzhalter und Zeilenumbrüche, Englisch als Standard beim ersten Start, Umschalten im laufenden Betrieb und Prüfungen für Arabisch von rechts nach links.

## Jüngste Validierung: Linux, 2026-10-06

Die vom Desktop-GUI-Workflow verwendete Konfiguration mit Fixture-Engine bestand auf Ubuntu 26.04 x86-64 mit Qt 6.8.3 **14 von 14 CTest-Tests**. Sie decken Abfrage-Dispatch, Bibliotheksfaltung, Unit-Tests der Arbeitsumgebung, Controller-Tests, eine In-Anwendung-Widget-Probe mit 25 Stufen (Öffnen, Sprungdialog, Verlauf, Graph, Pseudocode, Hex, Andocken, Wiederherstellen des Desktops, Sprachwechsel im laufenden Betrieb und Abfrage bei ungespeicherten Änderungen), Smoke-Tests, Sprachen, MCP und Worker ab. Dieselbe Probe bestand mit der echten Engine auf dem 11 MB großen `ls`-Muster alle 25 Stufen.

Frühere macOS-Läufe mit der Qt-Quick-Arbeitsumgebung und mit den Widgets-Builds für Qt 6.11.1 und 6.8.3 (20 und 22 CTest-Tests, ohne Fehler und ohne übersprungene Tests) sind historisch.

## Offene Abnahmearbeit

| Bereich | Verbleibende Validierung oder Funktion |
| --- | --- |
| P0 Leistung | Messungen von Ende-zu-Ende-Latenz im Produktivbetrieb, Speicher des gesamten Prozessbaums, erster nutzbarer Ansicht und paralleler Last auf Referenzhardware; Bestätigung der Bildraten-Ziele. |
| P2 Zuordnungen | Vollständige Herkunft der Beiträge und Quellzuordnungen für C, HighIR, LLVM und VM; die aktuellen Low- und Med-Anker sind präzise, aber unvollständig. |
| P2 Unabhängige Bereiche | Mehrere Instanzen und benutzerdefinierte Synchronisationsgruppen. |
| P3 Erweiterungen | Umfangreiche deklarative Menüs und Panels sowie dauerhafte Einstellungen für importierte Manifeste. |
| P4 Plattform-Builds | Native Paketierung und Validierung unter Linux und Windows, dokumentiert aus tatsächlichen Läufen; der Qt-Vertragsworkflow für drei Plattformen ist vorhanden. |
| P4 Barrierefreiheit und Eingabe | Native Screenreader, CJK-IME-Komposition, Kopieren bei gemischter Schreibrichtung, Tests mit gemischtem DPI und mehreren Monitoren sowie Qualifizierung unter Linux X11 und Wayland. |
| P4 Release | Signierung oder Notarisierung, Plattform-Installer, Verteilung des zugehörigen Quellcodes und Release-Artefakte. |

Lassen Sie Issue #108 offen, bis die verbleibenden Abnahmepunkte geprüft sind oder die Maintainer den Umfang ausdrücklich ändern. Eine funktionierende macOS-GUI ist bereits verfügbar, aber Quellcode-Portabilität und Offscreen-Prüfungen allein belegen noch nicht, dass das Release auf jeder Zielplattform bereit ist.

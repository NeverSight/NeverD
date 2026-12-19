**Sprachen**: [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Dokumentationsindex](README.md)

# Architektur von NeverD Harness und der Arbeitsumgebung

> [Englische Anleitung](../harness-architecture.md)

**Vorschlag, keine Änderung der Standardeinstellungen.** Eine gemeinsame Desktop-Distribution mit zwei Einstiegspunkten bleibt erhalten. Beginnen Sie in Harness, wenn sich eine Frage über mehrere Dateien oder Sitzungen erstreckt. Öffnen Sie die Arbeitsumgebung direkt, wenn Sie die gesuchte Stelle bereits kennen oder ein Projekt bearbeiten möchten. Bei eigenständigen Aufgaben sollte das jeweils andere Fenster geschlossen bleiben können.

## Heutiger Lieferumfang

| Einstiegspunkt | Aufgabe | Abgrenzung |
|---|---|---|
| `neverd-harness-gui` und `neverd-harness run` | Objektübergreifende Untersuchungen mit Zielen, Gesprächen, Belegen und geprüften Änderungsvorschlägen verwalten. | Die [Harness-Laufzeitumgebung](../../tools/neverd-harness/README.md) verwaltet das Projekt. Beide nutzen das ausgewählte Gespräch, aber keinen gemeinsamen laufenden Prozess. |
| `neverd-gui` und `neverd-harness-ui` | Code, Graphen, Referenzen und Typen prüfen. Harness zur aktuellen Auswahl befragen und von einer Antwort zur Adresse springen. | Das [Plugin](gui-plugins.md) ist ein Client, nicht die Laufzeitumgebung. Es führt einen eigenen Chat. Ein Projektwechsel bricht die an die Sitzung gebundene Anfrage ab. |
| `neverd`, `neverd-worker` und `libneverd` | Kommandozeilenanalyse, Worker-Sitzungen und die Semantik des Binärcodes bereitstellen. | Harness liest normalerweise über einen Worker je Objekt. Das Plugin der Arbeitsumgebung liest über eine lokale Brücke aus der aktiven Sitzung. Das Modell legt die Bedeutung der Maschinenbefehle nicht fest. |

Das [Desktop-Paket](../../tools/neverd-gui/PACKAGING.md) lässt sich auch ohne Harness ausliefern. Beide grafischen Clients starten `neverd-harness serve --stdio` in unterschiedlichen Sitzungsmodi. Die gleiche ausführbare Datei bedeutet nicht, dass sich die Clients ein Gespräch, eine Schreibsperre oder eine Berechtigung teilen.

## Werkzeuge freigeben heißt nicht, Projekte freizugeben

Im [Tool-Center](harness-tools.md) registrieren Sie lokale MCP-Server und geeignete Prozess-Plugins einmalig. `ToolHub` wählt die Quellen für Harness und externe Clients getrennt über die bestehende [Werkzeugschicht](tools-layer.md) aus. Anfangs sind beide Freigaben deaktiviert. Die Installation eines Plugins in der Arbeitsumgebung erteilt keine der beiden Berechtigungen.

Externe Clients verwenden `neverd-harness gateway --stdio` ohne geöffnetes Fenster. Sie teilen sich einen Katalog, aber keine laufenden Provider, Zugangsdaten oder Gespräche. Um eine bestimmte Eingabe oder eine ausdrücklich freigegebene Sitzung der Arbeitsumgebung zu untersuchen, verwenden Sie [NeverD MCP](../../tools/neverd-mcp/README.md) mit `--file` oder `--attach`. Beide Registrierungswege verwenden standardmäßig den Namen `neverd`. Wenn Sie beide in derselben Clientkonfiguration nutzen, geben Sie der direkten Verbindung mit `--name` einen eigenen Namen.

## Vorgeschlagene Übergabe

1. **Belege am Ursprungsort öffnen.** Heute übergibt die [Schaltfläche in der Belegansicht](../../tools/neverd-harness-gui/ui/EvidenceView.qml) nur die Objekt-ID. Ordnen Sie den gespeicherten Beleg dem vorgesehenen Analyseprojekt zu. Nutzen Sie die vorhandenen [Links der Arbeitsumgebung](gui.md) mit dem Hash der Eingabedatei, einer überprüften relativen Adresse und der gewünschten Ansicht. Weisen Sie abweichende Builds zurück. Fragen Sie bei mehrdeutiger Projektzuordnung den Analysten. Lässt sich die Stelle oder die Revision nicht bestätigen, zeigen Sie den historischen Eintrag an, statt zu raten.
2. **In einer Untersuchung fortfahren.** Lassen Sie den Analysten das Ziel auswählen und vorab die zu übertragende Frage, Auswahl und Belege prüfen. Bewahren Sie Herkunft und Geltungsbereich. Führen Sie private Gespräche oder Freigaben niemals allein deshalb zusammen, weil zwei Objekte denselben Hash haben. Ein Abbruch muss das Ziel unverändert lassen.
3. **Änderungen prüfen, ohne die Arbeitsumgebung zu schließen.** Ein an die Sitzung gebundener Chat kann derzeit `propose_change` nicht nutzen. Ein eigenständiger Schreibprozess muss warten, bis die Arbeitsumgebung ihre Sperre freigibt. Verwenden Sie das in [#2206](https://github.com/NeverSight/NeverD/issues/2206) beschriebene Verfahren zur Umbenennung nach Prüfung. Zeigen Sie beide Namen, die Begründung und die Belege an. Speichern Sie keine anderen Änderungen mit. Nach der Freigabe prüft der aktuelle Schreibprozess Eingabe, Revision und alten Wert erneut, speichert einmal und liefert eine Bestätigung. Weisen Sie veraltete Änderungen zurück. Wiederholen Sie keinen Schreibvorgang mit ungewissem Ergebnis. Machen Sie eine Änderung nicht rückgängig, wenn es seitdem weitere Änderungen gab.

Akzeptiert eine Funktion beispielsweise nur die Bytewerte 1 und 2, belegt das nicht, dass das Byte eine „Version“ bezeichnet. Trennen Sie die beobachtete Prüfung von ihrer Interpretation. Ein gültiger Quellenverweis bestätigt die Herkunft, nicht die Schlussfolgerung des Analysten.

## Abnahme und Produktentscheidung

Testen Sie die Übergabe in beide Richtungen mit einer umbenannten Eingabedatei, einem anderen Build, zwei Projekten mit identischen Bytes, einer zwischenzeitlichen Änderung und einer verlorenen Antwort. Prüfen Sie, dass eine abgelehnte Änderung das Projekt unberührt lässt, dass eine angenommene Änderung am passenden Stand der Änderungshistorie rückgängig gemacht werden kann und dass ein Gateway-Client keinen Zugriff auf die Untersuchung erhält.

Vergleichen Sie die Analyse allein in der Arbeitsumgebung, den eingebetteten Assistenten, einen externen Agenten mit derselben Engine und den verknüpften Harness-Arbeitsbereich. Messen Sie die Zeit bis zu einer richtigen, unabhängig geprüften Antwort, die Anzahl akzeptierter Fehländerungen, die Zeit bis zur Wiederaufnahme der Arbeit am Folgetag und die Modellkosten. Weisen Sie die Ergebnisse für einzelne Funktionen und für objektübergreifende Aufgaben getrennt aus. Ändern Sie den voreingestellten Einstiegspunkt nur, wenn die Ergebnisse dies rechtfertigen. Der Vorschlag erfordert weder eine neue Engine noch einen globalen Daemon, einen zweiten Schreibprozess für das Projekt oder ein separates Installationsprogramm.

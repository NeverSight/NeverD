**Sprachen**: [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Dokumentationsindex](README.md)

# Architektur von NeverD Harness und der Arbeitsumgebung

> [Englische Anleitung](../harness-architecture.md)

**Die Architektur ist umgesetzt. Der Standardeinstieg bleibt unverändert.** Ein Desktop-Paket bietet zwei unabhängige Einstiege. Starten Sie in Harness, wenn eine Frage mehrere Dateien oder Sitzungen betrifft. Öffnen Sie die Arbeitsumgebung direkt, um eine bekannte Stelle zu prüfen oder ein Projekt zu bearbeiten. Kein Fenster setzt das andere voraus.

## Heutiger Lieferumfang

| Einstiegspunkt | Aufgabe | Abgrenzung |
|---|---|---|
| `neverd-harness-gui` und `neverd-harness run` | Objektübergreifende Untersuchungen mit Zielen, Gesprächen, Belegen und geprüften Änderungsvorschlägen verwalten. | Die [Harness-Laufzeitumgebung](../../tools/neverd-harness/README.md) verwaltet das Projekt. Beide nutzen das ausgewählte Gespräch, aber keinen gemeinsamen laufenden Prozess. |
| `neverd-gui` und `neverd-harness-ui` | Code, Graphen, Referenzen und Typen prüfen. Harness zur aktuellen Auswahl befragen und von einer Antwort zur Adresse springen. | Das [Plugin](gui-plugins.md) ist ein Client, nicht die Laufzeitumgebung. Es führt einen eigenen Chat. Ein Projektwechsel bricht die an die Sitzung gebundene Anfrage ab. |
| `neverd`, `neverd-worker` und `libneverd` | Kommandozeilenanalyse, Worker-Sitzungen und die Semantik des Binärcodes bereitstellen. | Harness liest normalerweise über einen Worker je Objekt. Das Plugin der Arbeitsumgebung liest über eine lokale Brücke aus der aktiven Sitzung. Das Modell legt die Bedeutung der Maschinenbefehle nicht fest. |

Das [Desktop-Paket](../../tools/neverd-gui/PACKAGING.md) lässt sich auch ohne Harness ausliefern. Beide grafischen Clients starten `neverd-harness serve --stdio` in unterschiedlichen Sitzungsmodi. Die gleiche ausführbare Datei bedeutet nicht, dass sich die Clients ein Gespräch, eine Schreibsperre oder eine Berechtigung teilen.

Jeder Client stellt seinen eigenen Chat wieder her. [HarnessProcess](../../tools/neverd-harness/client/HarnessProcess.cpp) setzt große Aktualisierungen vor der Anzeige vollständig zusammen. Das Plugin erhält nur die zur Anzeige bestimmten Chatfelder. Das interne Desktop-Protokoll ist kein MCP. Gateway und `neverd-mcp` nutzen dieselbe [Versionsaushandlung](../../tools/common/transport/McpProtocol.h), teilen aber weder Werkzeuge noch Berechtigungen.

**Automatischer Denkaufwand.** Beginnen Sie im Automatikmodus die Chatnachricht mit `ultrathink`, um für diese Runde die höchste bestätigte Stufe anzufordern. Ein Zitat ist kein Befehl. Sonst bewertet Harness Aufgabe, Kontext und Werkzeugergebnisse lokal. Mehrere Bedingungen können direkt hohen Aufwand rechtfertigen, eine lange Übersetzung dagegen geringen.

Nur bei unklarer Aufgabe und mindestens zwei nutzbaren Stufen ist **eine zusätzliche, möglicherweise kostenpflichtige Prüfung pro Runde** möglich. Standardmäßig prüft das aktuelle Modell. Für ein anderes Modell auf demselben Server unter `/advisor` „Automatischen Denkaufwand vom Berater einschätzen lassen“ aktivieren und speichern. Diese Wahl ist unabhängig von der automatischen Beratung. Das Hauptmodell antwortet weiterhin. Manuelle Stufen überspringen die Prüfung, Wiederholungen und Werkzeugaufrufe lösen keine weitere aus.

Die Prüfung erhält nur Auszüge aus der aktuellen und, falls verfügbar, der vorherigen Nutzereingabe. Sie verwendet keine Werkzeuge und ist auf 128 Ausgabetoken und 8 Sekunden begrenzt. Bei ungültiger Einstufung greifen die lokalen Regeln. Die Uhr zeigt Zeit und Token für die Prüfung gesondert an. Beides ist bereits in den Gesamtwerten enthalten. Mit `NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` beim Start bleibt die Auswahl lokal.

Verlangt der erste Schritt ausdrücklich `read_project_file` und sind das Werkzeug und die übliche Gesprächsstufe verfügbar, beginnt eine sonst unklare Aufgabe ohne zusätzliche Prüfung auf der üblichen Gesprächsstufe. Die Oberfläche zeigt den Grund. Danach zählen tatsächliche Ergebnisse und Fehler.

Ist der Dateipfad bekannt, empfiehlt Harness, die Datei direkt zu lesen, statt parallel danach zu suchen. Wurden für eine Anfrage im normalen Chat ausschließlich Projektdateien gelesen und alle Lesevorgänge erfolgreich abgeschlossen, empfiehlt Harness bei ausreichenden Ergebnissen eine direkte Antwort. Fehlende Fakten und verlangte Gegenprüfungen darf es weiterhin einholen. Es gibt dadurch weder ein Aufruflimit noch eine Sperre für Suche oder Wiederholung. Mit `--baseline-cli PATH --paired-rounds 3` vergleicht der kostenpflichtige Test unten die hybride Automatik zweier Builds in drei Durchgängen mit wechselnder Reihenfolge. `toolSteps` erfasst pro Modellanfrage die Werkzeugkategorien ohne Argumente.

Der optionale kostenpflichtige Test [`ChatEffort.py --study`](../../tools/neverd-harness/README.md#opt-in-text-quality-trials) vergleicht die lokale und die hybride Automatik mit vier festen Stufen anhand von Denkaufgaben und aufeinanderfolgenden Dateizugriffen im Lesemodus. Er prüft Antworten, Dateiinhalte und Lesereihenfolge und zählt Zeit und Token der Einstufung mit. Bewertet wird die gesamte angezeigte Antwort. Ist nur ein Wert gefragt, soll das Modell den Rechenweg nicht als Anmerkung anhängen. Tatsächlich gelieferte Anmerkungen bleiben sichtbar.

Bei Paarvergleichen zuerst die angezeigte Antwort und die tatsächliche Lesefolge prüfen, dann die Geschwindigkeit. `judgeMs`, `answerMs` und `toolMs` getrennt betrachten. Eine entfallene Prüfung spart nicht unbedingt Tokens oder Zeit bei den langsamsten Anfragen: Höherer Denkaufwand kann die Antwortphase verlängern.

Neben dem Median auch `p90Ms` und `p95Ms` vergleichen. `atOrAboveP90` umfasst alle Runden ab dem Grenzwert. `answerAfterProgressMs` enthält auch Erzeugung und Übertragung, nicht nur Denkzeit. Bei Paarvergleichen trennt `byWorkload` Text- und Dateiaufgaben. Addieren Sie `p90AnswerQueueMs` und `p90AnswerAfterProgressMs` nicht: Die Werte können aus verschiedenen Runden stammen.

Vergleichen Sie in `auto.vsBaseline` die neu falschen mit den neu richtigen Antworten. Ein positiver Wert für `tokenDelta` bedeutet höheren Verbrauch.

**Denkbudget aus früheren Aufgaben (standardmäßig aus).** [`EffortBudget.py`](../../tools/neverd-harness/README.md#historical-effort-budget) vergleicht bewertete Messungen offline, ohne private Chats zu lesen. Nur bei einer unklaren ersten Frage ohne Werkzeuge kann `medium` oder `high` die Einschätzung durch das Modell ersetzen. Modell, Endpunkt und Ausgabelimit müssen übereinstimmen. Manuelle Wahl, aktivierter Berater, ausdrücklich gewünschtes tiefes Nachdenken und Werkzeugketten bleiben unverändert. Die Desktop-App zeigt Stufe und Grund an. Der Paarvergleich mit `--history-budget` ist kostenpflichtig. Bei einer falschen Antwort oder einem fehlgeschlagenen Pflichtlesevorgang oder wenn nicht sowohl P90-Latenz als auch Tokenverbrauch sinken, wird der Vorschlag verworfen. Setzen Sie `NEVERD_HARNESS_EFFORT_BUDGET` für einen Prozess auf den geprüften JSON-Inhalt. Ein Neustart ohne die Variable deaktiviert die Funktion.

In vier gepaarten Durchläufen mit `morph-dsv41flash-1214` erreichten beide Varianten bei den tatsächlich geänderten Entscheidungen 20/20. Dort sanken die P90-Latenz um 20,1 % und der Tokenverbrauch um 16,2 %. Über alle 80 Paare sank der Verbrauch um 4,1 %, aber die P90-Latenz stieg um 7,4 %. Beide Unterschiede in der strengen Wertung (78/80 gegenüber 80/80) betrafen unveränderte Werkzeugabläufe. Das Experiment bleibt deaktiviert.

**Latenz bei hohem Denkaufwand.** [`--high-budget`](../../tools/neverd-harness/README.md#high-effort-latency-study) ermittelt offline aus früheren erfolgreichen Durchläufen einen Richtwert. Die Stufe `high`, das Ausgabelimit und die Prüfungen bleiben erhalten. Nur der isolierte Textversuch erhält den Hinweis, nicht normale Chats oder Werkzeugketten. Die langsamen Aufgaben werden vor dem Vergleich anhand der früheren Referenz festgelegt.

In vier Runden mit `morph-dsv41flash-1214` erzielten beide Varianten bei den zuvor langsamen Aufgaben 7/8. Eine richtige Antwort wurde jedoch falsch und eine andere richtig. Die P90-Latenz (bei acht Werten das Maximum) stieg von 17,730 auf 37,861 s, der Verbrauch von 18.584 auf 24.669 Token. Der Versuch bestand die Prüfung nicht. Auto bleibt unverändert.

Im Haupt- und im Seitenchat stehen unter der Antwort die zuletzt gesendete Stufe und der Grund. War die erste Wahl anders, lässt sie sich über das Uhrsymbol vergleichen. Die Anbietervorgabe bedeutet, dass keine Stufe ausdrücklich gesendet wurde. Die Anzeige misst nicht den internen Denkaufwand des Modells.

## Werkzeuge freigeben heißt nicht, Projekte freizugeben

Im [Tool-Center](harness-tools.md) registrieren Sie lokale MCP-Server und geeignete Prozess-Plugins einmalig. `ToolHub` wählt die Quellen für Harness und externe Clients getrennt über die bestehende [Werkzeugschicht](tools-layer.md) aus. Anfangs sind beide Freigaben deaktiviert. Die Installation eines Plugins in der Arbeitsumgebung erteilt keine der beiden Berechtigungen.

Externe Clients verwenden `neverd-harness gateway --stdio` ohne geöffnetes Fenster. Sie teilen sich einen Katalog, aber keine laufenden Provider, Zugangsdaten oder Gespräche. Um eine bestimmte Eingabe oder eine ausdrücklich freigegebene Sitzung der Arbeitsumgebung zu untersuchen, verwenden Sie [NeverD MCP](../../tools/neverd-mcp/README.md) mit `--file` oder `--attach`. Beide Registrierungswege verwenden standardmäßig den Namen `neverd`. Wenn Sie beide in derselben Clientkonfiguration nutzen, geben Sie der direkten Verbindung mit `--name` einen eigenen Namen.

Der Beleginspektor verwendet den ausgewählten Worker oder MCP-Anbieter ab dem nächsten Lesevorgang. Laufende Abfragen behalten ihre Quelle. Im Plugin-Chat ist eine Adresse aus der Frage kein Sprungziel. Nur ein vollständig und erfolgreich gelesener Beleg mit einer vom selben, noch verbundenen Worker aufgelösten Adresse erlaubt den Sprung. Die Workbench prüft Projekt, Sitzung und Revision erneut. Frühere Belege bleiben lesbar. Eine leere Disassemblierung liefert kein Sprungziel. Eine Funktion ohne Querverweise lässt sich weiterhin aufrufen, wenn der Worker ihre Adresse in derselben Revision bestätigt.

Harness prüft, ob die Seiten eines Schnappschusses lückenlos bis zum angegebenen Ende reichen. Bei Lücken oder vorzeitigem Ende bleibt nur der geprüfte Anfang erhalten, als unvollständig gekennzeichnet. Nur für eine [geprüfte gespeicherte Position](../../tools/neverd-harness/runtime/WorkbenchLink.cpp) bietet der Inspektor den Sprung zur Arbeitsumgebung und einen Umbenennungsvorschlag an. Die Laufzeit liest den Beleg bei jeder Aktion erneut. Änderungen am geöffneten Projekt erfordern die Zustimmung des Nutzers in der passenden Arbeitsumgebung und werden dort ausgeführt.

Auch ohne Chat-Plugin meldet die Workbench ihre `handoff`-Operationen über `get_info`. Harness prüft vor dem Vermerken der Schreibabsicht, ob die Operation und die Abfrage der Bestätigung unterstützt werden. Meldet das Offline-Öffnen vor dem Schreiben `project_locked`, bleibt die Umbenennung zur Prüfung in der Workbench auf `pending`. Geht die Antwort nach dem Schreiben in der aktiven Sitzung verloren, nur die Bestätigung abfragen, nicht erneut schreiben.

## Verknüpfte Fenster ohne Modell

1. **Beleg öffnen.** In der [Belegansicht](../../tools/neverd-harness-gui/ui/EvidenceView.qml) mit dem nativen Worker nach einer Funktion suchen und im NeverD-Arbeitsbereich öffnen. Der [Link](gui.md) verwendet aufgelöste relative Adresse und Ansicht statt Suchtext. Nach einem Umzug oder bei mehreren Projekten mit identischen Bytes das Ziel auswählen. Andere Builds werden abgelehnt. Ohne bestätigte Position oder Revision bleibt der historische Beleg sichtbar.
2. **Eine Beobachtung zurückgeben.** Code markieren, im Plugin eine Frage eingeben und statt Senden ↗ wählen. Untersuchung, Gespräch, Adresse, Auswahl und Beleg-ID prüfen. Bestätigen ergänzt nur den Entwurf, ohne Modellanfrage. Abbruch und Projektwechsel übertragen nichts. Private Chats, Zugangsdaten und Berechtigungen bleiben getrennt.
3. **Umbenennung prüfen.** Am Funktionseinstieg einen Namen vorschlagen und unter Änderungen die Prüfung im Arbeitsbereich wählen. Der eingebettete Chat hat kein `propose_change`. Der [geprüfte Befehl](https://github.com/NeverSight/NeverD/issues/2206) erfordert das passende, neben der Eingabe gespeicherte Projekt ohne offene Änderungen. Beide Namen und Belege vor der Freigabe prüfen. Notizen separat bearbeiten und Belege aktualisieren. Bei verlorener Antwort liest die Belegprüfung nur Verlauf und Namen. Rückgängig nur bei passendem letztem Eintrag.

Akzeptiert eine Funktion beispielsweise nur die Bytewerte 1 und 2, belegt das nicht, dass das Byte eine „Version“ bezeichnet. Trennen Sie die beobachtete Prüfung von ihrer Interpretation. Ein gültiger Quellenverweis bestätigt die Herkunft, nicht die Schlussfolgerung des Analysten.

## Abnahme und Produktentscheidung

Testen Sie die Übergabe in beide Richtungen mit einer umbenannten Eingabedatei, einem anderen Build, zwei Projekten mit identischen Bytes, einer zwischenzeitlichen Änderung und einer verlorenen Antwort. Prüfen Sie, dass eine abgelehnte Änderung das Projekt unberührt lässt, dass eine angenommene Änderung am passenden Stand der Änderungshistorie rückgängig gemacht werden kann und dass ein Gateway-Client keinen Zugriff auf die Untersuchung erhält.

Vergleichen Sie die Analyse allein in der Arbeitsumgebung, den eingebetteten Assistenten, einen externen Agenten mit derselben Engine und den verknüpften Harness-Arbeitsbereich. Messen Sie die Zeit bis zu einer richtigen, unabhängig geprüften Antwort, die Anzahl akzeptierter Fehländerungen, die Zeit bis zur Wiederaufnahme der Arbeit am Folgetag und die Modellkosten. Weisen Sie die Ergebnisse für einzelne Funktionen und für objektübergreifende Aufgaben getrennt aus. Ändern Sie den voreingestellten Einstiegspunkt nur, wenn die Ergebnisse dies rechtfertigen. Die Architektur erfordert weder eine neue Engine noch einen globalen Daemon, einen zweiten Schreibprozess für das Projekt oder ein separates Installationsprogramm.

Kopieren Sie die [leere CSV-Vorlage](../../tools/neverd-harness/tests/fixtures/handoff-study-template.csv) für jede teilnehmende Person und vergeben Sie jeweils eine eigene anonyme Blocknummer. [HandoffStudy.py](../../tools/neverd-harness/tests/HandoffStudy.py) fasst die Einträge zusammen und kennzeichnet fehlende Messwerte mit `NA`. Ergebnisse aus Nutzertests sind nicht enthalten.

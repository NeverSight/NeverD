**Sprachen**: [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← Dokumentationsindex](README.md)

# Tools-Schicht: modellunabhängige Plugin-Aufrufe

> Diese Seite fasst den [englischen Leitfaden](../tools-layer.md) zusammen. Sie enthält die Architektur, die Regeln für Registrierung und Aufruf, das Vorgangsprotokoll, das Protokoll für den Betrieb ohne Oberfläche und die Prüfbefehle; die ausführliche Semantik von Fortsetzungen, Abbruch und Beenden steht im englischen Leitfaden.

`neverd_tools` ist eine C++20-Bibliothek oberhalb von NPH. Sie erkennt Tools, friert einen Verbraucherschritt ein, ruft exakte Aktionsregistrierungen auf, behält Vorgangsprotokolle und leitet ausdrückliche Folgeaufrufe weiter. Sie hängt weder von Qt noch von Harness, einem Modell-Client oder der Analyse-Engine ab, und die Programme `neverd-plugin-host tools` und `neverd-harness` nutzen die Registrierung.

[Tool-Center und MCP-Gateway für Harness](harness-tools.md) — Gemeinsamer Katalog lokaler MCP-Server und Prozess-Plugins mit getrennten Freigaben für Harness und externe Clients

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## Umgesetzte Fähigkeiten

| Fähigkeit | Aktuelle Umsetzung |
| --- | --- |
| Tool-Registrierung | NPH-Eigentümerressource und exaktes Aktionstoken; die Aktivierung veröffentlicht alle Registrierungen gemeinsam |
| Erkennung | Schemata, aufgelöste Standardwerte, benötigte Dienste, Wirkung, Eignung für den Betrieb ohne Oberfläche und Grund der Nichtverfügbarkeit |
| Ausführung | Synchrone oder asynchrone Aktion, Fortschritt, Inspektion, kooperativer Abbruch, validierte Daten und Artefakte |
| Eingefrorene Verbraucherschritte | Exakte Generationen von Tool und Aktion, Standardwerte, Konfiguration und Projektkontext |
| Fortsetzungen | Ausdrückliche frühere Aktion plus ein gespeicherter erfolgreicher Elternvorgang |
| Deduplizierung | Ein aktiver Vorgang je Verbrauchersitzung, Schritt und Aufruf-ID |
| Externer Provider | Optionaler Katalog `tools.json`, der gewöhnliche Manifest-Aktionen referenziert |
| Projektadapter | Die CLI liest über den Worker; ausdrücklich aktivierte Umbenennungsbefehle nutzen das Revisionsjournal |

Der GUI-Aufgabenbereich erkennt Tools-Kataloge noch nicht, und die C++-Header sind Host-Bibliotheksschnittstellen, keine eingefrorene native Plugin-ABI.

## Registrierung und Ausführung

[plugin/Actions.h](../../include/neverd/plugin/Actions.h), [plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h), [tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) und [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) enthalten die Aktionsdeklarationen, den Provider-Adapter, die Tool-Registry und die atomare Katalog-Installation.

Handler registrieren Sie mit `Actions::add(owner, definition, handler, error)`, Tools mit `ToolRegistry::add({toolId, actionToken, continuationOf}, error)`. Verbraucher können eine Definition erst erkennen oder aufrufen, wenn ihre Komponente aktiviert ist, und `failActivation` zieht nur die Registrierungen dieser Komponente zurück.

`resolve(session, step, user, profile, error)` erfasst genau einen unveränderlichen Tool-Satz. Der NPH-Resolver wendet Standardwerte → Benutzereinstellungen → Projektparameter → ausdrückliche Aufrufparameter an und prüft jede Ebene. Prozesseingaben sind die vorhandenen v1-Felder für Boolesche Werte, Ganzzahlen, Zeichenfolgen und Auswahlwerte, und nicht unterstützte Schlüsselwörter im Ausgabeschema lassen die Registrierung scheitern.

`call(set, exactToolToken, callId, parameters, parentOperation, error)` prüft vor dem NPH-Aufruf die aktuelle Richtlinie, die benötigten Dienste, den Eigentümer und den erfassten Kontext. Die Richtlinie ist eine Funktion des Verbrauchers, die bei der Auflösung und erneut bei der Zulassung geprüft wird; der Host schließt nie aus dem Plugin-Text auf die Freigabe eines Modells. Tokens enthalten die Host-Identität, sodass ein gleichnamiger Ersatz einen alten Satz nicht umlenken kann. Alle Änderungen und Callbacks laufen auf der NPH-Steuersequenz, und andere Threads melden Abschlüsse über deren Dispatcher.

## Vorgänge und Abbruch

- Der Schlüssel `(consumer session, step ID, call ID)` wird aufgezeichnet, bevor Provider-Code läuft. Wird er mit identischen Daten wiederholt, liefert er den vorhandenen Vorgang; andere Daten liefern `call_conflict`, und ein neuer Schlüssel startet einen neuen Vorgang.
- Vorgangs-IDs tragen eine frische Laufzeitidentität, die jede Anfrage ohne Oberfläche wiederholen muss; fehlende Einträge liefern `outcome_unknown`. Ein unsicherer Schreibzugriff wird nie automatisch wiederholt.
- Eine Fortsetzung braucht einen erfolgreichen Elternvorgang derselben Verbrauchersitzung, und der ursprüngliche Kontext muss weiterhin passen; ein Bericht bei r0 bleibt daher auch nach einer Änderung bei r1 veraltet.
- Abbruch ist eine Anforderung: `cancelling` bleibt nicht terminal, bis der Provider beendet ist und die Antworten auf akzeptierte Befehle eingetroffen sind. Ein abgebrochener Prozess kann dennoch eine erfolgreiche Umbenennungsquittung haben, und es wird nichts zurückgerollt.
- Jeder Prozess-Job hat einen eigenen Befehlscursor, und der Worker bleibt maßgeblich für Revisionskonflikte und dauerhafte Commits.
- `ProcessActions::shutdown(done)` ist asynchron; halten Sie den NPH-Host, den Dispatcher und den Dienstadapter daher bis zum Abschluss am Leben.

## Externes Plugin und Beispiel ohne Oberfläche

Das eigenständige Paket [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) prüft ein Befehlsfenster am Einstiegspunkt, wendet einen geprüften Namen über den dauerhaften Umbenennungsbefehl des Workers an und verifiziert den gespeicherten Namen mit einem frischen Bericht.

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

Der Beispielaufrufer aktiviert Schreibzugriffe auf das Projekt; verwenden Sie daher eine wegwerfbare Kopie der Eingabe: Projektnamen und Verlauf ändern sich, die ursprünglichen Maschinenbytes bleiben unverändert. So binden Sie einen anderen Aufrufer ein:

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

Die erste Zeile der Standardausgabe ist `event:ready` mit `runtime` und `context`. Senden Sie JSON-Zeilen an die Standardeingabe, jeweils mit `id`, diesem `runtime` und `op`:

| `op` | Weitere Anfragefelder | Ergebnis |
| --- | --- | --- |
| `resolve` | `session`, `step`, optional `user` und `profile` | `set`, `tools[]` und `context` |
| `plugins` | Keine | Installierte Deklarationen, gewünschter Zustand und Diagnosen |
| `call` | `set`, `registration`, `call_id`, optional `parameters` und `parent_operation` | Vorgangs-Snapshot in `value` |
| `inspect` | `operation` | Gespeicherter Snapshot oder unbekannt |
| `cancel` | `operation` | Abbruch angefordert |
| `release` | `set` | Satz ungültig; Vorgänge bleiben erhalten |

Benachrichtigungen verwenden `event:operation` und `value`, und Antworten behalten die `id` der Anfrage bei. Strg+C oder EOF auf der Standardeingabe stoppt neue Eingaben und bricht die Provider ab, während akzeptierte Befehle abgearbeitet werden. Ausgabeverzeichnisse müssen neu sein, und Vorgangsverzeichnisse enthalten geprüfte Artefakte und eine atomare `receipt.json`. Provider nutzen weiterhin das gerahmte Protokoll v1; nur der Adapter für Prozessaktionen akzeptiert Ergebnis-`data` oder deklarierte `command`-Nachrichten, und Antworten verwenden `command_reply`.

## Verifikation

Verwenden Sie das [eigenständige NPH-Profil](plugin-host.md):

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` nutzt die echte Engine, ein kopiertes externes Plugin, tatsächliche Umbenennungsquittungen und das erneute Öffnen mit Rücklesen, und CTest registriert es, sobald ein echter Worker verfügbar ist. Windows ist verifiziert; die Pfade für Linux und macOS müssen noch plattformspezifisch qualifiziert werden.

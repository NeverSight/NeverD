**Sprachen**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← Dokumentationsindex](README.md)

# NPH-Prozess-Pluginhost

> Diese Seite fasst den [englischen Leitfaden](../plugin-host.md) zusammen. Sie enthält die Grenzen, die Build- und Testbefehle, die Prozess-Fähigkeitserweiterung, die Befehlszeile und die aktuellen Grenzen; die Regeln für Eigentümer und Leases, die vollständige Semantik von Diensten und Ereignissen und die Übersicht der internen Tests stehen im englischen Leitfaden.

NPH ist die Qt-unabhängige Laufzeit für Eigentümer und Aufgaben externer Prozess-Plugins. Die C++-Schnittstellen in `include/neverd/plugin` sind interne Host-Schnittstellen, keine stabile binäre Plugin-ABI, und die vorhandenen nativen und eingebetteten Python-Engine-Plugins behalten ihre bisherigen Loader.

## Grenzen

| Ziel | Aufgabe | Abhängigkeiten |
| --- | --- | --- |
| `neverd_plugin_host` | Eigentümerbaum, gestufte Aktivierung, exakte Registrierungsidentitäten, Aufruf-Leases, Aufgaben, Prozess-Pipes und Beenden von Kindprozessen | C++20, Threads und Prozess-APIs des Betriebssystems |
| `neverd_plugin_protocol` | Prüfung von Manifest und Parametern, Aktionsverteilung, Rahmung, Artefakte und Quittungen | NPH, nlohmann JSON, Krypto des Betriebssystems (OpenSSL Crypto unter Linux) |

Keine der beiden Bibliotheken lädt die Analyse-Engine, Qt oder LLVM. Binärsemantik und Projektänderungen bleiben beim SDK und beim Worker. Die Protokollprüfung akzeptiert Text-, Tabellen- und Graphansichten sowie Artefakte und Kandidaten für Analyseabschnitte; sie installiert keinen Kandidaten im Eingabe-Abbild.

Aufgaben erfassen bei der Zulassung ihren Projektkontext, ihre Parameter und ihre Konfiguration. Der gemeinsame Resolver wendet Plugin-Standardwerte, Benutzereinstellungen, das Projektprofil und ausdrückliche Überschreibungen des Aufrufs in dieser Reihenfolge an und prüft dann die vollständige wirksame Konfiguration. Ein Prozess-Provider tauscht begrenzte, längenpräfigierte UTF-8-JSON-Frames aus, und Artefaktdeskriptoren binden relative Pfade und SHA-256-Digests an das Ausgabeverzeichnis der Aufgabe.

## Build und Verifikation

Ein kleiner eigenständiger Build testet Eigentümer und Aufgaben, ohne die Engine zu laden:

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

Der eigenständige CLI-Build sucht Qt nicht und baut die Analyse-Engine nicht:

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## Dienste und Ereignisse

`Services` und `Events` sind Qt-unabhängige Host-Registries, und `HostServices` passt Projektkontext und vorhandene Abfrageoperationen für GUI-, CLI- und Tools-Aufrufer an. Ein Dienst hat eine stabile ID, eine exakte positive ganzzahlige Hauptversion und eine Konsistenzrichtlinie: `none`, `project` oder `revision`. Versionen bestehen nebeneinander, und die Auflösung weicht nie auf eine andere Hauptversion aus. Die eingebaute Abfragezuordnung ist `analysis.<query-name>@1`, etwa `analysis.functions` und `analysis.disasm`, und `project.context@1` ist ein ausdrückliches Lesen des aktuellen Zustands, das auch ohne geladene Eingabe funktioniert.

Ereignisse haben eine ID und eine exakte Hauptversion. Die eingebauten Quellen, alle in Version 1, sind `project.context_changed`, `project.revision_changed`, `selection.changed`, `task.changed` und `plugin.installation_changed`. Für Benachrichtigungen gibt es keinen Vertrag zu Persistenz, Wiedergabe oder Zustellbestätigung.

### Prozess-Fähigkeitserweiterung

Das bestehende v1-Manifest akzeptiert optionale Deklarationen `services` und `events`:

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

Sie erweitern ein vollständiges Manifest, und jeder Eintrag verlangt genau `id` und `version`. Deklarationen erlauben Aufrufe und Abonnements, keine Sandbox-Berechtigungen des Betriebssystems. Provider senden `type:host`-Frames mit Aufgaben- oder Anfrage-ID, Operation und Objekt-Nutzlast, und Antworten verwenden `type:host_reply`. Jede Aufgabe darf höchstens 32 aktive Ereignisabonnements halten.

| Operation | Nutzlast | Nutzlast der erfolgreichen Antwort |
| --- | --- | --- |
| `services.list` | `{}` | `services`-Deskriptoren und deklarierte Versionen unter `missing` |
| `services.call` | `registration`-Zeichenfolge, `payload`-Wert | Ergebnis-Nutzlast des Dienstes |
| `events.list` | `{}` | `events`-Deskriptoren und deklarierte Versionen unter `missing` |
| `events.subscribe` | `registration`-Zeichenfolge | `subscription`-Zeichenfolge |
| `events.unsubscribe` | `subscription`-Zeichenfolge | Abonnement-ID und `active:false`; idempotent |

Das Python-`Task` bietet `services()`, `service(id, version=1, **payload)`, `events()`, `subscribe(id, version=1)`, `next_event()` und `unsubscribe(id)`. Das eigenständige [Host-Observer-Beispiel](../../pluginsdk/common/examples/host-observer/README.md) zeigt Erkennung, Kontextlesen, Ereigniszustellung und einen exportierten Bericht.

## Befehlszeile

Bereiten Sie das Beispiel Workbench Explorer vor und listen und starten Sie dann seine Aktionen:

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

Die Standardausgabe enthält einen JSON-Datensatz; Fortschritt, Diagnosen und der Quittungspfad gehen nach stderr. Die Exit-Codes sind 0 bei Erfolg, 1 bei einer fehlgeschlagenen oder abgelaufenen Provider-Aufgabe, 2 bei Konfigurations- oder Startfehlern und 130 bei Abbruch. `--output` muss ein neues Verzeichnis sein; ohne die Option legt die CLI eines unter `neverd-plugin-results` an. Ohne Worker und Eingabe können nur Aktionen laufen, deren erforderlicher Kontext `none` ist. Dasselbe Manifest funktioniert auch in der GUI, mit identischem Befehlsschema, identischen Parametern und identischen Abschlussregeln.

Der Installationskatalog lässt sich ohne Oberfläche verwalten:

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

Das Lesen des Katalogs startet keinen Provider, eine fehlgeschlagene Aktivierung speichert die gewünschte Absicht samt Diagnose, und das Entfernen lässt die Provider-Dateien bestehen. `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` akzeptiert JSON-Lines-Operationen resolve, call, inspect, cancel und release (siehe [Tools](tools-layer.md)); Schreibzugriffe auf das Projekt erfordern `--allow-project-writes` und deklarierte Befehle.

## Aktuelle Grenzen

Diese Reihe setzt das Hosting externer Prozess-Plugins und die modellunabhängige Tools-Bibliothek um. Native Paketverhandlung, die Registrierung von LowIR-, MedIR- und HighIR-Pässen und persistente Projekt-Provider bleiben getrennte Arbeit. Die Workbench verwaltet Prozess-Manifeste ([GUI-Prozess-Plugins](gui-plugins.md)) und erkennt Tools-Kataloge noch nicht.

NeverD Harness und `neverd-harness gateway --stdio` verwenden dieselbe Tools-Bibliothek. Fügen Sie im [Tool-Center](harness-tools.md) von `neverd-harness-gui` ein Prozess-Plugin oder einen MCP-Server über stdio hinzu und gewähren Sie Harness und externen Clients getrennt Zugriff. Keiner der beiden Verbraucher durchsucht Projekte automatisch oder importiert Plugins aus dem Aufgabenbereich der Workbench.

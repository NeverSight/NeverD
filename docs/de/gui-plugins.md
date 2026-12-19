**Sprachen**: [English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← Dokumentationsindex](README.md)

# GUI-Prozess-Plugins

> Diese Seite fasst den [englischen Leitfaden](../gui-plugins.md) zusammen. Sie enthält den Pluginmanager, das Manifest, das Prozessprotokoll, den Lebenszyklus von Aufgaben, die Ergebnisansichten und die Grenzen; native GUI-Module, Einstellungen für Kontextmenüs, den Import erzeugten Codes und die Beispieldurchführung stehen im englischen Leitfaden.

GUI-Prozess-Plugins fügen der Arbeitsumgebung externe Befehle hinzu, ohne ihren Code in NeverD einzubinden. Ein Provider kann in jeder Sprache geschrieben sein, die das folgende Protokoll umsetzt. Die Arbeitsumgebung führt Provider über [NPH](plugin-host.md) aus, den Host, den auch die CLI `neverd-plugin-host` nutzt; C++-Objekte der Engine und Qt-Widgets überschreiten die Providergrenze nie. Das ist von den [nativen und Python-Engine-Plugins](plugins.md) getrennt.

## Pluginmanager und Aufgaben

Wählen Sie **Plugins → Pluginmanager…**, dann **Plugin importieren…** und das Manifest aus. Der Manager listet installierte Plugins mit Version, gespeicherter Aktivierungseinstellung und Aktivierungszustand; eine ausgewählte Zeile zeigt die stabile ID, den Manifestpfad und die Diagnosen. **Deaktivieren** bricht aktive und wartende Arbeit ab und behält die Installation, **Aktivieren** bindet eine neue Komponentengeneration, **Aktivierung erneut versuchen** liest ein repariertes Manifest neu ein und **Deinstallieren** vergisst die Installation. Das Lesen der Liste startet nie einen Providerprozess. Registrierungen bleiben über Starts hinweg erhalten, und `--process-plugin` (oder `--plugin`) lädt beim Start ein Manifest.

**Pluginaufgaben und Ergebnisse** öffnet den Aufgabenbereich erneut. Er beginnt ausgeblendet und öffnet sich, sobald ein Plugin-Befehl läuft. Der Aufgabenverlauf ist nach Pluginname und stabiler Plugin-ID gruppiert, und **Protokoll anzeigen** zeigt das aufbewahrte Protokoll der gewählten Aufgabe.

Ein natives GUI-Plugin kann stattdessen eigene Qt-Widgets in die Arbeitsumgebung einhängen: Importieren Sie seine `plugin.json`, wählen Sie es aus und wählen Sie **Aktivieren**. Das Aktivieren lädt das Modul, aktivieren Sie daher nur Module, denen Sie vertrauen. Der [GUI-SDK-Header](../../pluginsdk/gui/GuiPluginUi.h) deklariert den Vertrag `neverd.gui-ui.v1`; bauen Sie das Modul mit demselben Qt, derselben C++-Toolchain, Architektur und Build-Konfiguration wie die Arbeitsumgebung.

## Manifest v1

Das Wurzelschema ist `neverd.gui-plugin.v1`:

| Feld | Vertrag |
| --- | --- |
| `id`, `name`, `version` | Eindeutige ID in Kleinbuchstaben, Anzeigename, Versionszeichenfolge des Providers |
| `program` | Absolute ausführbare Datei, eine zum Manifest relative Datei oder ein beim Import über PATH aufgelöster Programmname |
| `arguments` | Explizites Zeichenfolgen-Array, nie ein Shell-Befehl; das Arbeitsverzeichnis ist das Manifestverzeichnis |
| `queries` | Deklarierte Teilmenge von `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` |
| `icon` | Optionales Symbol der Plugin-Gruppe: `builtin:extensions` oder eine lokale Datei relativ zum Manifest |
| `actions` | 1–32 Einträge mit `id,title,context`, optional `context_menu,icon,parameters,timeout_ms` |

Der `context` einer Aktion ist `none`, `project`, `address` oder `function`. Aktionen erscheinen im Menü „Plugins“ und in der Befehlspalette, und `context_menu:true` nimmt sie in die Kontextmenüs von Disassembly und Code auf. Aktions-IDs werden zu `plugin.<plugin-id>:<action-id>`. Parameterfelder haben `id,title,type,default`; die Typen sind `string` (bis zu 4096 Zeichen), `boolean`, ein begrenzter `integer` und `choice` (bis zu 32 verschiedene Zeichenfolgen).

Grenzen: 64 KiB Manifest, 16 installierte Plugins, 32 Argumente oder Aktionsdefinitionen, 16 Parameterfelder, 8 unfertige Jobs und 64 Verlaufszeilen im Speicher.

## Erfasster Kontext und Abfragen

`start.context` enthält die Projektidentität und, falls verfügbar, die aktuelle Adresse, die Funktion und den markierten Text. Ein Provider sendet deklarierte schreibgeschützte Abfragen mit einer eindeutigen Anfrage-ID, und der Host leitet sie mit der erfassten exakten Revision an den Worker weiter ([Worker-Protokoll](../../tools/neverd-worker/PROTOCOL.md)). Nicht deklarierte Operationen schlagen fehl, es gibt keine Befehle zum Annotieren, Umbenennen, Patchen oder Öffnen, und höchstens 16 Abfragen können ausstehen. Ein Sitzungs- oder Projektwechsel macht unfertige Jobs veraltet und stoppt ihren Provider.

## Prozessprotokoll v1

Nachrichten bestehen aus einer vorzeichenlosen Big-Endian-Länge von vier Byte, gefolgt von UTF-8-JSON, höchstens 1 MiB pro Frame. Die Standardausgabe trägt nur Protokollnachrichten; verwenden Sie `log` oder stderr für Diagnosen. Jede Nachricht enthält `protocol:1`.

1. Der Provider sendet innerhalb von fünf Sekunden `{type:"hello",protocol:1}` und beginnt keine Arbeit, bevor er `start` erhält.
2. Der Host sendet `start` mit `task_id,action,context,parameters,output_dir`.
3. Der Provider darf `progress`, `log` oder `query` senden; jede Nachricht trägt `task_id`.
4. Der Provider sendet genau ein `result` oder `error` und beendet sich dann. Ein Ergebnis wird erst nach erfolgreichem Beenden, vollständiger Rahmung, gültigem Besitz durch die aktuelle Sitzung und bestandenen Artefaktprüfungen veröffentlicht.

| Nachricht | Felder außer `protocol,type,task_id` |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`; die Zähler sind nichtnegative ganze Zahlen und `done≤total`; die Gesamtzahl darf entfallen, wenn sie unbekannt ist |
| `log` | `text`, bis zu 8192 Zeichen |
| `query` | `id,operation,payload` |
| `query_reply` des Hosts | `id,reply`, wobei reply der Antwortumschlag des Workers ist |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

Ein Job darf höchstens 10000 Nachrichten, 16 MiB Protokollausgabe und zusammen 64 KiB an Logs und stderr umfassen. Das Standard-Timeout einer Aktion beträgt 60000 ms, ein Manifest kann 100–3600000 ms wählen.

## Aufgaben und Ergebnisse

Jobs laufen seriell: `queued → starting → running → succeeded/failed`, dazu kommen die weiteren Endzustände `cancelled`, `timed_out` und `stale`. Das Abbrechen in Version 1 beendet den Provider, unter Windows über ein Job-Objekt und unter Unix über eine eigene Prozessgruppe; es gibt keine kooperative Abbruchnachricht. Das Schließen eines Ergebnis-Docks bricht keine Arbeit ab.

Ein Ergebnis enthält höchstens 16 Ansichten: `text` (Klartext bis zu 262144 Zeichen), `table` (bis zu 16 Spalten und 512 Zeilen; Eingabetaste oder Doppelklick folgt der optionalen Adresse) und `graph` (bis zu 128 Knoten und 512 Kanten). Bis zu 16 `artifacts` sind Datensätze `{title,path,sha256}` mit Pfaden relativ zum Jobverzeichnis. Dateien sind höchstens 64 MiB groß, ihre Bytes werden vor Veröffentlichung und Export geprüft, und ein Export kopiert in eine neue Datei und prüft deren Digest. Ein Provider darf ein `image_addition` anbieten, das der Benutzer mit **Code in Abbild importieren** importiert; es wird über die [Analyseabschnitts-API](analysis-sections.md) angewendet.

## Entwicklung und Verifikation

Provider-Helfer und lauffähiger Quellcode: [GUI-SDK](../../pluginsdk/gui/README.md) und [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md).

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

Offscreen-Tests belegen weder das Verhalten von Tastatur und Screenreader auf einem echten Desktop noch das der Plattformpaketierung; dafür ist eine eigene Qualifizierung nötig.

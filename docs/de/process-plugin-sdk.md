**Sprachen**: [English](../process-plugin-sdk.md) | [简体中文](../zh-CN/process-plugin-sdk.md) | [繁體中文](../zh-TW/process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](../ko/process-plugin-sdk.md) | [Français](../fr/process-plugin-sdk.md) | [Deutsch](process-plugin-sdk.md) | [Español](../es/process-plugin-sdk.md) | [Italiano](../it/process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← Dokumentationsindex](README.md)

# SDK für externe Prozess-Plugins

> Diese Seite fasst den [englischen Leitfaden](../process-plugin-sdk.md) zusammen. Sie behält den Provider-Lebenszyklus, die Protokollgrenzen, die Regeln für Ergebnisse und Artefakte, die mitgelieferten Beispiele und den Prüfbefehl bei.

Externe Provider sind eigenständige Programme. Der Python-Helfer `pluginsdk/gui/neverd_gui_plugin.py` benötigt Python 3.8+ und nur die Standardbibliothek. Der Manifestname `neverd.gui-plugin.v1` bleibt aus Kompatibilitätsgründen erhalten. Das Prozessprotokoll ist unabhängig von Qt und eingebettetem Python; jede Sprache, auch eine separat gebaute C++-Ausführungsdatei, kann dasselbe Framing implementieren.

## Provider-Lebenszyklus

- Der Host startet die ausführbare Datei und die Argumentliste aus dem Manifest ohne Shell. Ein Frame besteht aus einer vier Byte langen Big-Endian-Länge, gefolgt von UTF-8-JSON mit höchstens 64 Verschachtelungsebenen.
- Der Provider sendet zuerst `hello`, danach sendet der Host genau einen erfassten `start`-Aufruf. Fortschritt, Logs, Abfragen und deren Antworten tragen die exakte Task-Identität. Anschließend sendet der Provider ein einziges `result` und beendet sich. `run(handler)` übernimmt diesen Austausch. Reservieren Sie stdout für Protokoll-Frames.
- Beenden und Abbrechen terminieren den gesamten Prozessbaum des Providers: seinen Windows-Job oder seine POSIX-Prozessgruppe. Ein POSIX-Nachkomme, der eine eigene Sitzung oder Gruppe beginnt, liegt außerhalb dieses Baums; hält er eine Sekunde nach dem Ende des Providers noch dessen Pipes, schlägt die Aufgabe fehl.
- `Task` stellt Kontext, validierte Parameter, Ausgabeverzeichnis, Fortschritt, Logs, deklarierte Abfragen, Dienste und Ereignisabonnements bereit. Abfragefehler behalten ihren strukturierten Status und Fehlercode. Erforderliche Abfragen sollten Fehler weitergeben; optionale Abschnitte können eine Abdeckungsgrenze ausdrücklich melden.

## Ergebnisse und Artefakte

Ergebnisse enthalten Text-, Tabellen- oder Graphansichten und Artefaktdeskriptoren. Artefakte werden im Ausgabeverzeichnis der Aufgabe aufgelöst, verwenden relative Pfade und binden den SHA-256-Digest der Datei. Ausbrüche über die Wurzel oder in Geschwisterverzeichnisse, Symlink-Ausbrüche und reservierte Quittungspfade werden abgelehnt, auch mit Python 3.8. Kandidaten für Analyseabschnitte bleiben ausdrückliche Schreiboperationen des Hosts nach dem bestehenden SDK-Vertrag; ein Provider verändert die Eingabe nie selbst.

## Unabhängige Beispiele

- Workbench Explorer (`pluginsdk/gui/examples/workbench-explorer`) erzeugt Funktionsberichte, Instruktionstabellen, CFG-Ansichten und exportierbare Artefakte. Sein separates Entwickler-Manifest zeigt Parameter, Hintergrundfortschritt, Fehlerbehandlung und Kandidaten zum Hinzufügen von Abbildern.
- Host Observer (`pluginsdk/common/examples/host-observer`) entdeckt und ruft Host-Dienste auf und beobachtet Ereignisse des Projektkontexts.
- Tool Roundtrip (`pluginsdk/common/examples/tool-roundtrip`) liefert Aktionsdeklarationen und einen deterministischen Aufrufer für den Tools-Verbraucher, den die separaten Tools- und CLI-Schichten bereitstellen.

Jedes Prepare-Skript kopiert sein vollständiges Provider-Paket und hält die genaue Python-Ausführungsdatei fest, sodass das Beispiel außerhalb des Quellbaums ohne `PYTHONPATH` oder eingebettete SDK-Installation läuft. Workbench-Berichtsabfragen brauchen ein geladenes Projekt. Worker und GUI/CLI-Adapter liefern es; der Provider linkt die Analyse-Engine nicht.

## Prüfung

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK` registriert dieselbe Suite im NPH-Testbuild. Führen Sie sie mit jedem unterstützten Interpreter aus, den Sie qualifizieren. Die Suite prüft fragmentiertes Framing, Task-Identitäten, Fehler, Dienste und Ereignisse, die Eingrenzung von Artefakten und den Bau der Beispielberichte, ohne die Analyse-Engine zu laden.

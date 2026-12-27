**Sprachen**: [English](../jvm-recovery.md) | [简体中文](../zh-CN/jvm-recovery.md) | [繁體中文](../zh-TW/jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](../ko/jvm-recovery.md) | [Français](../fr/jvm-recovery.md) | [Deutsch](jvm-recovery.md) | [Español](../es/jvm-recovery.md) | [Italiano](../it/jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← Dokumentationsindex](README.md)

# Wiederherstellung von Java-Klassen und JARs

Ziehen Sie die Datei in die [Arbeitsumgebung](gui.md), um Quelltext und Originalbefehle nebeneinander zu lesen.

> Diese Seite fasst den [englischen Leitfaden](../jvm-recovery.md) zusammen. Sie behält die Befehle, die Versionsabdeckung, die Mitgliederauswahl, die Ergebniszustände, die SDK-Einstiegspunkte und die Grenzen bei; versionsspezifische Nachweise, Qualifizierungsabläufe und Messwerte bleiben im englischen Leitfaden.

`neverd java` liest Klassendateien, JARs und beigefügten UTF-8-Java-Quelltext. Die Engine folgt der Klassendateiversion der Eingabe und benötigt keine JVM-Installation. CLI, C-SDK, Worker und Desktop-Arbeitsumgebung teilen sich den Bericht `language-recovery-v1` und dieselben Diagnosen pro Methode.

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## Versionsabdeckung

| Klassenprofil | Abdeckung |
| --- | --- |
| 45.0–45.3 (Java 1.0 / 1.1) | Frühe, kurze `Code`-Längen und echte Compilerausgabe einschließlich Bytecode vor den Stack-Maps; arithmetische Beispiele, Kontrollfluss und typisierte catch-Blöcke werden zu Java wiederhergestellt |
| 46–65 (Java 1.2–21) | Je Hauptversion eine Compilerklasse, darunter native Ausgaben für 8, 11, 17 und 21; typisierte IR, methodenweises Anheben nach Java und Verhaltensqualifizierung |
| 66–71 (Java 22–27) | Je Hauptversion eine Compilerklasse mit derselben Teilmenge und Qualifizierung |
| Vorschau | Ab Hauptversion 56 verlangt die Nebenversion 65535 das passende, explizit angegebene Laufzeit-Release und `--enable-preview`; Nebenversion 0 wählt gewöhnlichen Bytecode |
| Kotlin-Metadaten 1.9.0 und 2.4.0 | Zwei aufgezeichnete Metadatenversionen in Klassen der Hauptversion 61; die Methodenansicht nutzt JVM-Semantik und Java-Darstellung |

Eine Klassendateiversion bezeichnet ein Format, kein Sprach-Release: Ein 45.3-Header kann Java 1.0 oder 1.1 bedeuten, und neuere Compiler können ältere Formate ansteuern. Erkennung, Inventar, Dekodierung, typisiertes Anheben und Java-Wiederherstellung haben getrennte Ergebnisse; eine zukünftige Hauptversion erzeugt eine Versionsdiagnose. Die formalen Regeln stehen in der [JVM-Spezifikation](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html).

## Mitgliederauswahl und Nachweise

- Die Standardansicht eines JAR wählt die Basiseinträge. Bei explizit angegebener Laufzeit und aktiviertem Attribut `Multi-Release` im Haupt-Manifest wählt jeder logische Pfad die höchste infrage kommende Variante, sodass eine Java-17-Anfrage einen Eintrag aus `META-INF/versions/11/` wählen kann. Alle physischen Varianten bleiben mit Mitgliedspfad und gespeichertem Bereich sichtbar, und jede lesbare Datei trägt den SHA-256 ihrer entpackten Bytes. Über einen Komponentenselektor lässt sich auch ein nicht ausgewählter Eintrag untersuchen. Die Archivbehandlung folgt der [JAR-Spezifikation](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html).
- Die Identität einer Klasse leitet sich aus Eingabe, umgebendem Artefakt, physischem Mitglied, Variante, angeforderter Laufzeit und internem Namen ab; Methoden verwenden den Rohnamen und den Deskriptor. Instruktionszeilen tragen methodenrelative PCs, physische Offsets, Nachfolger und zugeordnete Java-Zeilen. Die ursprüngliche Zeilennummerntabelle, die Tabelle der lokalen Variablen und die generischen Signaturen bleiben getrennt abrufbar, während die ausgegebenen Parameter- und Variablennamen deterministische Platzhalter sind.
- Wiederholte `--dependency`-Optionen liefern geordnete lokale Klassendateien oder JARs. Der Komponentengraph hält fehlende Definitionen, mehrdeutige Kandidaten und deren Reihenfolge fest; fehlt eine benötigte Definition oder ist sie mehrdeutig, lässt das typisierte Frontend die Zuweisbarkeitsfrage ungelöst. Reflection, Bibliotheksladen und dynamisches Linken bleiben explizite ungelöste Kanten. Bootstrap-Methoden, statische Initialisierer und Klassenlader werden nie ausgeführt.

## Methodenansichten und Ergebnisse

- Die Bytecode-Ansicht zeigt dekodierte Instruktionen, Konstantenpool-Verweise, Handler in Dispatch-Reihenfolge und ursprüngliche Positionen. Die typisierte IR verfolgt lokale Variablen, Allokations- und Konstruktoridentitäten, Zusammenführungen sowie normale und exzeptionelle Nachfolger. Eine fehlerhafte oder nicht unterstützte Methode behält ihre eigene Diagnose und die zuletzt verfügbare Ansicht, andere Methoden bleiben zugänglich.
- Der Java-Renderer behandelt qualifizierte Ausdrücke, Feldeffekte, Konstruktoren, strukturierte Verzweigungen und Schleifen, switch-Bereiche, einzelne typisierte catch-Blöcke sowie unterstützte ganzzahlige SAM-Lambdas und Zeichenkettenverkettung. Allgemeine Monitorbereiche, ältere Subroutinen, komplexe Zusammenführungen, Cleanup mit mehreren Handlern, try-with-resources und nicht unterstützte dynamische Aufrufe bleiben durch Bytecode oder IR abgedeckt.
- Eine `reconstructed_source`-Zeile enthält das erzeugte Java für eine Methode, `extracted_source` den beigefügten Originaltext und `disassembly_only` die dekodierten Nachweise, gegebenenfalls mit typisierter IR. Eine Komponente oder ein Job kann `partial_reconstruction`, `malformed`, `budget_exceeded`, `unsupported` oder `cancelled` melden, soweit verfügbar mit Grund und Eingabe-Offset. Kotlin-Annotationen behalten ihre eigene Metadatenversion und ihre Werte; siehe die [Kotlin-Metadatendokumentation](https://kotlinlang.org/docs/metadata-jvm.html).
- Öffnen Sie in der Desktop-Arbeitsumgebung **Befehlspalette → JVM-Klassen und JAR-Dateien untersuchen…**, wählen Sie ein Release und dann ein physisches Mitglied und einen rohen Methodenschlüssel. Die Tabs zeigen Java, Bytecode, typisierte IR und Artefaktnachweise. Die Auswahl einer Instruktion springt zu ihrer Quellzeile, die Auswahl einer Quellzeile hebt ihre Instruktionen hervor. Kopieren wirkt auf den aktiven Tab, Exporte legen eine neue Datei an, und ein vollständiger Berichtsexport enthält auch ungeöffnete Tabs.

## SDK und Grenzen

- Der C-Einstiegspunkt ist `neverd_jvm_recover_json_v1(path, options_json, stop, context)`; die zurückgegebene Zeichenkette wird mit `neverd_free_string` freigegeben. Die Worker-Operation heißt `jvm_recover` und nimmt einen Pfad und dieselben Optionen. Die Selektoren sind `release`, `preview`, `inventory`, `class`, `method`, `component` und die geordneten `dependencies`. Ein begrenzter prozesslokaler Index bedient aufeinanderfolgende Methodenanfragen, wenn Inhaltsdigests, Eingabenamen und -reihenfolge, Laufzeitansicht und Zulassungsgrenzen übereinstimmen.
- Standardgrenzen sind 32 MiB Eingabe einschließlich Abhängigkeiten, 64 MiB entpackte Archive, 4 MiB pro Klassen- oder Quellmitglied, 4.096 Komponenten, 32 Abhängigkeiten und 4 MiB Bericht. Über SDK-Optionen lassen sich `max_member_bytes`, `max_expanded_bytes`, `max_method_work` und `max_job_items` verkleinern.
- Der Archivleser akzeptiert ZIP32-Framing auf einem einzelnen Datenträger, gespeicherte Einträge und deflate. ZIP64- und Mehrdatenträger-Container liefern explizite Diagnosen, verschachtelte Archive bleiben undurchsichtig. Globale Containerfehler lehnen den Container ab, Fehler einzelner Mitglieder behalten unabhängige Ergebnisse. Der Abbruch wird an Datei- und Parsegrenzen sowie während der Bytecode-Analyse geprüft.
- Die Fixtures in `unittests/jvm/fixtures` halten eigene Quellen, Compilerflags, Hashes und unabhängige Beobachtungen von `javap -v -p -c -s` fest. `qualify.py` erzeugt sie aus lokalen Toolchains neu (`--jdk8`, `--jdk11`, `--jdk17`, `--jdk21`, `--current`, `--ecj`, wiederholbares `--kotlin`), und `qualify_behavior.py` lässt Original- und wiederhergestellte Builds durch dasselbe Harness laufen. Die Produktionsanalyse liest nur Artefaktbytes.

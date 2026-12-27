**Sprachen**: [English](../python-recovery.md) | [简体中文](../zh-CN/python-recovery.md) | [繁體中文](../zh-TW/python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](../ko/python-recovery.md) | [Français](../fr/python-recovery.md) | [Deutsch](python-recovery.md) | [Español](../es/python-recovery.md) | [Italiano](../it/python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← Dokumentationsindex](README.md)

# Python-Artefakte wiederherstellen

Ziehen Sie die Datei in die [Arbeitsumgebung](gui.md), um Quelltext und Originalbefehle nebeneinander zu lesen.

> Diese Seite fasst den [englischen Leitfaden](../python-recovery.md) zusammen. Sie enthält die Befehle, die unterstützten Eingaben, die CPython-Versionstabelle, die Berichtsfelder samt Grenzen und die Qualifizierungsbefehle; Einzelheiten zur Fixture-Abdeckung stehen im englischen Leitfaden.

Mit **Befehlspalette → Python-Quelltext rekonstruieren…** oder `neverd python` untersuchen Sie eine Datei oder ein PyInstaller-Verzeichnis. Beide nutzen denselben Offline-C++-Reader und denselben `language-recovery-v1`-Bericht. Der Reader behandelt Codeobjekte als Daten, daher braucht die Wiederherstellung weder einen Python-Interpreter noch einen Packager.

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

Komponenten-IDs lesen Sie aus dem Inventar ab; Funktions-IDs gehören zum Bericht der gewählten Komponente oder der Startskripte. Die Standardansicht des Pakets zeigt die Startskripte und wählt das letzte Skript in der Ausführungsreihenfolge aus. Wählen Sie ein Modul, um dessen eigene Funktionen anzufordern, oder eine Instruktion, um zu ihrer rekonstruierten Zeile zu springen, sofern vorhanden. **Nachweise** zeigt dieselben Diagnosen und Zuordnungen wie das JSON. Kopieren und Quelltext-Export beziehen sich auf die gewählte Funktion, der Berichtsexport enthält das vollständige Inventar der Anfrage, und jeder Dateiexport verlangt einen neuen Pfad. Strg+C oder **Abbrechen** beendet den Job.

Ein Python-Quelltext-Export gelingt, wenn der angeforderte Rumpf verfügbar ist, und der JSON-Export gelingt bei vollständigen Quelltext-, Disassembly- und Inventarberichten. Ein teilweiser oder fehlgeschlagener Job schreibt ebenfalls sein Diagnose-JSON und liefert einen Status ungleich null. Der native Befehl exportiert die gewählten Bytes, nachdem er deren SHA-256 erneut geprüft hat, öffnet eine reguläre native Analysesitzung und gibt die gefundenen Funktionen aus; **In der nativen Analyse öffnen…** führt dieselbe Identitätsprüfung durch, bevor die Datei in der Desktop-Arbeitsumgebung geöffnet wird.

## Eingaben

| Datei | Belege und Ergebnis |
| --- | --- |
| Ursprüngliche `.py` | `extracted_source`. Exporte bewahren die exakten Bytes einschließlich BOM und Zeilenenden. UTF-8, ASCII und Latin-1 haben eine Textansicht; andere Kodierungen behalten exportierbare Bytes und eine Anzeigediagnose. |
| `.pyc` | Die Magic Number bestimmt die Layouts von Codeobjekten, Opcodes und Zeilentabelle, und Zeitstempel- oder Hash-Header behalten ihre eigenen Felder. Ob die Quelldatei aktuell ist, lässt sich nur mit dem passenden Original beurteilen. |
| Roher Marshal-Code | Eine `.marshal`-Datei erfordert ein ausdrücklich angegebenes, qualifiziertes CPython-Profil. Verpackter Code bezieht seine Version aus dem umgebenden Cookie oder der PYZ-Magic-Number, und widersprüchliche Belege erzeugen eine Diagnose. |
| PyInstaller onefile, onedir, CArchive und PYZ | Mitgliedsnamen, Bereiche und Überlappungen werden geprüft, bevor zlib-Mitglieder entpackt werden. Das Inventar umfasst Startskripte, Module, Pakete, Daten und native Images; externe Abhängigkeiten behalten ihre Paket- und Mitgliedsnamen, nicht aufgelöste Einträge erhalten `missing_member`. |
| Cython, Nuitka und andere native Images | Gültige Mach-O-, ELF- und PE-Objekte werden an das native Backend geleitet, und ein `PyInit_`-Symbol kennzeichnet Erweiterungsbelege. Gestrippte Images behalten möglicherweise nur ihr natives Format. |
| Ren’Py | Das Profil `renpy` akzeptiert unterstützte Python-Quelltexte, Bytecode auf dem Datenträger und PyInstaller-Mitglieder mit Versionsbelegen. Ren’Py-Skriptcontainer (`.rpyc`) werden nicht unterstützt. |

## CPython-Releasetabelle

Jede Zeile nutzt eine Bytecode-Datei, die der angegebene CPython-Interpreter erzeugt hat. Die Fixture enthält ein Modul, zwei verschachtelte Codeobjekte, Arithmetik und eine Bedingung; die Disassembly des Compilers liefert unabhängige Byte-Offsets und Mnemonics, und die Ausführung des rekonstruierten Moduls auf demselben Interpreter prüft beide Zweige und die Funktionsergebnisse. Eine Magic Number identifiziert ein Layout auf dem Datenträger, und mehrere Patch-Releases können sie gemeinsam nutzen.

| CPython | Getesteter Erzeuger | Magic Bytes in Dateireihenfolge |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1 und 1.2 teilen sich dieselbe Signatur auf dem Datenträger und dasselbe Instruktionslayout: Die automatische Erkennung meldet beide Kandidaten, und ein explizites Profil wählt den aufgezeichneten Erzeuger. CPython 0.9.8 lässt Codenamen weg, daher stammen Funktionsnamen aus einer belegten umschließenden Zuweisung.
- Verschachtelte Funktionen lassen sich unabhängig auswählen, und ihre Berichte sagen, ob Parameter-Standardwerte aus einer Bindung der umschließenden Funktion stammen oder nur die Parameternamen des Codeobjekts verfügbar waren. Ein fehlender Operand, eine nicht unterstützte Instruktion oder ein unbelegter Aufräumbereich trägt eine Diagnose für die jeweilige Funktion, und qualifizierte Geschwisterfunktionen bleiben zugänglich.
- CPython 3.11 und neuer behalten die Cache-Bereiche auf dem Datenträger, die Positionsdaten und die Bereiche der Ausnahmetabelle. Funktionen außerhalb der verifizierten Quelltextregeln behalten ihre dekodierten Instruktionsbelege.

## Den Bericht lesen

- `components` speichert den logischen Mitgliedsnamen, das Elternelement, die ID, die Größe, den SHA-256 des Inhalts und das Backend; komprimierte Mitglieder erfassen zusätzlich ihre gespeicherte Größe und ihren Hash. `stored_offset` ist relativ zum unmittelbaren Container, während `stored_file_offset` und `data_file_offset` vorhanden sind, wenn die physische Position in einer zugrunde liegenden Datei bekannt ist. Die onedir-Wurzel hasht die geordneten Namen und Dateiidentitäten.
- `functions` gibt Codeobjekt- und Bytecode-Offsets in der entpackten Komponente an; ist die Dekodierung abgeschlossen, hat jede Instruktion einen Byte-PC, einen Komponenten-Offset, eine kodierte Länge und validierte Kontrollfluss-Nachfolger. `original_line` bezieht sich auf die Zeilentabelle des Compilers, `source_line` auf die angezeigte Funktion. Für 3.11 kennzeichnet `opcode_pc` den Opcode nach etwaigen Operandenpräfixen, `cache_units` zählt die nachfolgenden Zwei-Byte-Zellen, und `exception_regions` gibt geschützte halboffene Byte-Bereiche, Handler-Ziele, Unwind-Tiefe und das Flag der gesicherten Instruktion an.
- Eine Anweisung, deren Operand einen Eintrag des Codeobjekts bezeichnet, trägt `argument`: die Konstante in Python-Schreibweise, den Namen, die lokale, Zell- oder freie Variable, den Vergleich oder den Operator von `BINARY_OP`, `IS_OP` und `CONTAINS_OP`. Ein Eintrag über 48 Byte wird über seine Position benannt, etwa `constants[6]`. Jede Funktion listet die Tabellen, die ihre Operanden indizieren: `constants` (jeweils bis 1.024 Byte angezeigt und an der Schnittstelle markiert, `null` jenseits der 256 KiB Konstantentext des Auftrags mit `constants_complete: false`), `names`, `locals` sowie vor 3.11 `cells` und `free`.
- `reconstructed_source` und `extracted_source` veröffentlichen Quelltext mit unterschiedlicher Herkunft, `disassembly_only` veröffentlicht dekodierte Belege. `available` kennzeichnet ein auswählbares verpacktes Modul, `metadata_only` beschreibt das Inventar oder einen nativen Pfad. Teilweise, fehlerhafte, nicht unterstützte, fehlende, abgebrochene sowie E/A- und Budget-Ergebnisse behalten ausdrückliche Status. Bei bytegenauer Extraktion hat `source_base64` Vorrang vor dem optionalen Anzeigetext.
- Ein Job nimmt 256 MiB Eingaben, 32 MiB pro entpacktem Mitglied und 128 MiB kumulierte Expansion an. Weitere Grenzen sind 4.096 Komponenten, Tiefe 64, 131.072 Marshal-Objekte und -Slots, 1.024 Codeobjekte, 16.384 Instruktionswörter, 1 MiB Arbeitsbudget für den Quelltext und 4 MiB serialisierter Bericht. Eine Budget-Diagnose benennt Arbeit, die nicht abgeschlossen werden konnte.

## Die Qualifizierung reproduzieren

- Die eigenen Quellen und Manifeste unter `unittests/python/fixtures` halten Erzeugerversion, Plattform, Architektur, Build-Flags, Digests, Bytes und unabhängige Instruktionsbeobachtungen fest. Das normale CTest nutzt die gespeicherten Artefakte und braucht keinen Erzeuger; der Verhaltensvergleich gilt nur für diese kontrollierten Programme.
- Mit CPython 3.10.16 vergleicht `python unittests/python/qualify.py --neverd /path/to/neverd` die Beobachtungen aus der Neukompilierung des eigenen Originals und seines rekonstruierten Textes bei gleicher Optimierung. Mit `--check-producer` (und PyInstaller 6.16.0 sowie Clang) werden die Manifesteingaben neu erzeugt, mit `--bundles` werden vollständige onefile- und onedir-Distributionen gebaut. Mit CPython 3.11.11 reproduziert `python unittests/python/qualify311.py` das Datenträger-Layout und das Unwind-Orakel.
- Führen Sie für jeden Eintrag in `fixtures/releases.json` `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd` aus. Das erzeugt den eigenen Bytecode neu, vergleicht Instruktions-Offsets und -Namen und führt nur das rekonstruierte Testprogramm aus.

Die Layouts von Bytecode, Positionen, Ausnahmen und Paketierung sind versionsabhängig. Referenzen: [CPython-3.10-Disassembly](https://docs.python.org/3.10/library/dis.html), [CPython-3.11-Disassembly](https://docs.python.org/3.11/library/dis.html), [3.11-Positionskodierung](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md), [3.11-Ausnahmetabellen](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt), [PEP 552](https://peps.python.org/pep-0552/), [PEP 626](https://peps.python.org/pep-0626/) und [PyInstaller-Archivformate](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives).

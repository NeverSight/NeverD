**Sprachen**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Dokumentationsindex](README.md)

# Objektinspektor

> Dieser Leitfaden erklärt die alltägliche Prüfung und die kontrollierte Bearbeitung. Die vollständige Profilmatrix, Referenzen und Messdaten stehen im [englischen Leitfaden](../object-inspector.md).

Der Objektinspektor liest die gespeicherte Struktur eines lokalen Artefakts vor der Programmanalyse. CLI, C-API in Version 1 und Qt-Workbench verwenden dieselben Abfragen, Feldkennungen, Koordinaten, Diagnosen und Validierungsregeln. (`neverd_object_inspector_json_v1`)

## Unreal-Engine-Versionsnachweise

Öffnen Sie ein Asset oder `Build.version` unter **Objektinspektor → Header**. Wählen Sie für ein Windows-Modul **Versionsinformationen**. Dieselben Zeilen stehen in der CLI und über die C-API des Objektinspektors bereit.

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` kennzeichnet eine genaue SHA-256-Dateientsprechung in der [Fingerabdruckdatenbank](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json). UE1- und UE2-Kontrollen sind als `out_of_scope` markiert. Eine Dateientsprechung identifiziert niemals andere Dateien in ihrem Verzeichnis.
- `summary.unreal_serialization` listet Kandidatenserien für ein Little-Endian-Paketversionspräfix. Ein von mehreren Releases geteilter oder von Quelltabellen bestrittener Wert bleibt mehrdeutig. Ein Tag allein kann die UDK-Identität nicht festlegen. Dieser Leser prüft den Rest des Assets nicht.
- `summary.unreal_build` zeichnet eine Manifest-Deklaration auf, einschließlich kompaktem JSON, das mit einem Objektschlüssel beginnt. Eine Änderungsliste von null erscheint als null. `summary.unreal_module` auf der PE-Versionsseite vergleicht die feste Dateiversion mit dem Release-Zweig in einer einzelnen Versionsressource. Eine Abweichung ist ein Konflikt. Numerische Produktzeichenfolgen allein können Unreal nicht identifizieren.

- PE-Importzeilen können `evidence.unreal_symbol` tragen, Exportzeilen `evidence.unreal_symbols`, wenn ein dekorierter Name mit einem katalogisierten MSVC-Klassen- oder Namenspräfix aus der Unreal-Symboltabelle beginnt. Eine `import_prefix`-Entsprechung beweist nur, dass dieses Modul das Symbol über seine Importtabelle referenziert. Eine `export_prefix`-Entsprechung beweist nur, dass das Modul diesen Namen veröffentlicht. Keines der Ergebnisse lokalisiert eine Implementierung in einem gestrippten Binary, wählt eine ABI oder erzeugt ein Maschinencode-Muster.

Initialisieren Sie das festgelegte Untermodul `signatures`, bevor Sie CMake konfigurieren, damit dessen Tabellen in den Inspektor eingebettet werden. Konfigurieren Sie nach dem Initialisieren eines fehlenden Untermoduls neu. Ohne sie zeigen Paket- und Manifestberichte `unreal_database: false` und behalten gespeicherte Felder, ohne eine Serie abzuleiten. Diese schreibgeschützten Ergebnisse wählen niemals eine ABI und wenden keine Funktionsnamen an.

## Artefakt prüfen

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

Die Übersicht listet die verfügbaren Tabellen. `--section` und `--segment` schränken Strukturen ein. `--range=KIND:START:SIZE` sucht nach Speicher- oder Zielbereichen, `--bytes=START:SIZE` liest einen begrenzten physischen Dateibereich. JSON stellt Koordinaten als Hexadezimalzeichenketten mit voller Genauigkeit dar.

Wählen Sie **Ansicht → Prüfwerkzeuge → Objektinspektor**. Beim Wiederherstellen des Layouts zeigt der Inspektor das in der Workbench geöffnete Hauptprogramm oder Skript an. Ein Dateiwechsel aktualisiert die Ansicht, das Schließen des Projekts leert sie. Solange ein Projekt geöffnet ist, bleibt der Inspektor an dieses Projekt gebunden. Sie können ihm keine andere Datei und keinen anderen Ordner zuweisen. Beim erneuten Einblenden des Tabs bleiben Tabelle und Filter erhalten. Beim Wiederherstellen des Layouts wird keine zuletzt verwendete Datei automatisch geöffnet.

Ohne geöffnetes Projekt können Sie eine einzelne Objektdatei oder einen Ordner auf den Tab ziehen. In der **Befehlspalette** stehen dafür auch **Objektdatei untersuchen…** und **Artefaktordner untersuchen…** zur Verfügung. Der Tab selbst hat keine Schaltflächen zur Datei- oder Ordnerauswahl.

Die Tabellen lassen sich filtern, die ausgewählte Tabelle nach Feldern durchsuchen und durch Anklicken einer Spaltenüberschrift sortieren. Bei gleichen Namen ohne Berücksichtigung der Groß- und Kleinschreibung oder gleichen Zahlenwerten werden die betreffenden Zeilen lexikografisch aufsteigend nach Feldkennung geordnet, auch bei absteigender Hauptsortierung. **Feldbytes (Hex)** zeigt das gespeicherte Feld und **Zielbytes (Hex)** dessen referenzierte Dateidaten. **Disassemblierung** setzt eine eindeutig zugeordnete Instruktionsposition in der geladenen Eingabe voraus.

Bei einem gewöhnlichen Ordner zeigt der Tab nur die aktuelle Ebene. Filtern Sie nach Namen und öffnen Sie einen Eintrag mit einem Doppelklick oder der Eingabetaste. **Zurück zum Ordner** stellt die gefilterte Liste wieder her. Ein App-Bundle (`.app`) wird weiterhin als einzelnes Artefakt geöffnet.

**Bearbeitbares Feld suchen** prüft die aktuelle Seite und die erste Seite jeder sichtbaren Tabelle. Auf späteren Seiten sind weitere Treffer möglich.

Klicken Sie mit der rechten Maustaste auf die gewünschte Zeile und wählen Sie **Wert bearbeiten**. Sie können auch auf die Zeile doppelklicken oder sie markieren und F2 oder die Eingabetaste drücken. Bei Text fester Länge muss die Anzahl druckbarer ASCII-Zeichen gleich bleiben. Bei **Als Hex bearbeiten** bilden zwei Ziffern ein Byte. Die Bytezahl bleibt unverändert. Die Eingabetaste bestätigt den Wert, Esc verwirft die Eingabe. Sie können Änderungen rückgängig machen und wiederholen. Im Kontextmenü steht außerdem **Ursprungswert wiederherstellen** zur Verfügung.

Im PE-Datenverzeichnis besteht jeder 8-Byte-Eintrag aus zwei 4-Byte-Werten: der RVA (bei der Zertifikattabelle dem Dateioffset) und der Größe in Bytes. So stehen die Bytes `00 50 00 00 b0 01 00 00` für die RVA `0x5000` und die Größe `0x1b0` (432 Bytes). Doppelklicken Sie auf die Adresse oder die Größe, um nur diesen Wert zu ändern. Um den ganzen Eintrag zu ändern, wählen Sie bei bearbeitbaren Einträgen im Kontextmenü **Alle 8 Bytes bearbeiten**. Bis Sie die Kopie öffnen, beziehen sich die Zielbereiche auf das Original.

In den Felddetails kennzeichnet `−` die ursprünglichen und `+` die geänderten Bytes. Jeder Wert lässt sich ohne das Zeichen markieren. **Speichern unter…** schreibt eine geprüfte Kopie in eine neue Datei. Das Original wird nicht überschrieben. Auch bei ausgeblendetem Tab fragt die Workbench vor dem Beenden nach ungespeicherten Änderungen.

Filtern Sie die Struktur nach dem angezeigten Tabellennamen, dem englischen Namen oder der ID. In Mach-O führen „Dynamische Bibliotheken“, `Dynamic Libraries` und `dylibs` zur selben Tabelle.

Beim Anwenden eines Feldfilters löscht der Inspektor die bisherigen Zeilen und Felddetails. Wenn Sie während der Suche einen weiteren Filter anwenden, erscheinen nur die Ergebnisse des letzten Filters. Der Detailbereich zeigt den ersten Treffer und bleibt ohne Treffer leer.

| Position | Bedeutung |
| --- | --- |
| Datei | Physische Bytes der Eingabe oder eines benannten, unabhängig gespeicherten Mitglieds |
| Slice, Mitglied | Offset relativ zum ausgewählten Element im Container |
| Dekodiert | Offset im dekodierten Mitglied oder in der Quelldarstellung |
| RVA, VA, VM | PE-relative, virtuelle oder profilspezifische virtuelle Adresse |
| PC | Instruktionskoordinate im gewählten Bytecodebereich |

Ein mit Nullen gefüllter ELF-Bereich hat nur eine virtuelle Position. Bei einem PE-Zertifikat belegen der Verzeichniseintrag und das Zertifikat getrennte Dateibereiche. Ein komprimiertes Mitglied hat einen physischen Speicherbereich, seine Felder können dekodierte Offsets haben. Derselbe relative Offset in zwei Mach-O-Slices bezeichnet unterschiedliche Positionen in der Datei.

## Bearbeitungspläne und Export über die CLI

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Ein Plan der Version 1 bindet den SHA-256-Wert des Originals und das Profil sowie gegebenenfalls Slice, EVM-Vertrag und Hardfork. Bei gleicher Feldbreite enthält die Operation das stabile `field` und die hexadezimalen `old_bytes` und `new_bytes`. Eine Operation `mapped_bytes` gibt außerdem `va` an und muss die Zuordnungs- und Relokationsprüfungen des vorhandenen Byte-Overlays bestehen.

CLI und Worker verwenden weiterhin das Protokoll für Bearbeitungspläne. In der Workbench bearbeiten Sie die Werte direkt, ohne Änderungen vorzumerken. Dort gibt es keine Befehle für Import, Export oder Vorschau eines Plans. Der Export verlangt einen neuen Pfad, öffnet die temporäre Ausgabe erneut und erhält die Eingabe. `changes` zeigt die genauen Unterschiede, auch eine neu berechnete PE-Prüfsumme ungleich null. Ein leerer byteerhaltender Plan kopiert auch Padding und nachgestellte Daten.

Bei bearbeitbaren, nicht signierten PE-Dateien akzeptieren `MajorImageVersion` und `MinorImageVersion` im optionalen Header ganze Zahlen von 0 bis 65535. In geeigneten Versionsressourcen lassen sich die festen Felder `FileVersion` und `ProductVersion` im Format `a.b.c.d` bearbeiten. Für jeden Teil gilt derselbe Wertebereich. Gleichnamige Textfelder bleiben unverändert.

Felder mit `copy_edit` lassen sich bei gleicher Breite ändern. Zahlen werden dezimal oder mit 0x eingegeben und in der Bytefolge der Datei gespeichert. Vor dem Speichern bestätigt man bei PE mit Zertifikatstabelle, dass die Signatur der Kopie ungültig werden kann. Original und Zertifikatsdaten bleiben unverändert. **Mit Original vergleichen** öffnet unterstützte Dateipaare.

Strukturierte native Änderungen gelten für qualifizierte unsignierte PE- und Mach-O-Metadaten, entfernbare COFF-Metadatenabschnitte und nicht allokierte ELF-Notizen. Für SBF v0 werden VM-Abbild, Einstieg, Funktionen und Relokationen nach dem Export verglichen. Begrenzte lokale EVM-Annotationen erhalten Erstellungs- und Laufzeitbytecode sowie den Status des Commitments.

Für eine einzelne GGUF-Datei wird `gguf_reconstruction` mit `keep`, `remove` oder `replace` gewählt. Der Layoutbericht zeigt alte und neue Offsets, Padding und nicht referenzierte Bereiche. Beim Export werden Tensormetadaten und Nutzdaten-Digests geprüft. Die normale Tensorliste liest Metadaten. JavaScript verwendet die vorhandene Offline-Prüfung für Umschreibungen und exportiert in ein neues Verzeichnis.

## Unterstützung und Grenzen

`neverd objdump --capabilities` zeigt nach Eingabefamilie, Container, Profil, Architektur und Dateiart, welche Prüfungen, Extraktionen, Vorschauen und Schreibvorgänge verfügbar sind. Strukturierte Schreibvorgänge richten sich nach dem Profil. Aufgeteilte GGUF-Sätze und SBF v1–v4 sind für strukturierte Änderungen schreibgeschützt.

Raw-Eingaben brauchen eine explizite Abbildung. Bei Archiven muss ein eingebettetes Mitglied eindeutig ausgewählt sein. Thin-Archive zeigen externe Referenzen. Die Auswahl eines DEX aus einem APK oder eines Mach-O aus einer `.app` oder einer unterstützten IPA erlaubt die Prüfung. Web-Pakete benötigen das genaue Erzeugerprofil und für vorgesehene Exporte ein neues Verzeichnis. Unwind- und Debugtabellen, die eigenständige Ausgabe aus dem dyld-Cache, äußere Firmware-Container und Änderungen am nativen Abschnittslayout haben eigene Einträge.

[Freigabematrix](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## Qualifizierung

Die Release-Qualifizierung nutzt den tatsächlichen Qt-Worker und prüft Koordinaten, transaktionale Exporte sowie Loader-Regressionen. Auf macOS ARM64 bestanden 125 Tests. 18 Pläne wurden zwischen Qt und CLI in beide Richtungen ausgeführt und mit unabhängigen Lesern geprüft. Native Durchläufe unter Windows, Linux und Intel macOS stehen aus.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## Antwortzeiten messen

Der feste Korpus enthält PE, ELF und Mach-O mit jeweils 24.000 Symbolen. Qt misst offscreen mit dem echten Worker die erste nutzbare Tabelle, die Filterlatenz im laufenden Betrieb und den Spitzenwert des RSS. Die folgenden Befehle reproduzieren die Messung. Eingabehashes und historische Werte stehen in der englischen Baseline. [Baseline der Antwortzeiten](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```

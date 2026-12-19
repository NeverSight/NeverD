**Sprachen**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Dokumentationsindex](README.md)

# Objektinspektor

> Dieser Leitfaden erklärt die alltägliche Prüfung und die kontrollierte Bearbeitung. Die vollständige Profilmatrix, Referenzen und Messdaten stehen im [englischen Leitfaden](../object-inspector.md).

Der Objektinspektor liest die gespeicherte Struktur eines lokalen Artefakts vor der Programmanalyse. CLI, C-API in Version 1 und Qt-Workbench verwenden dieselben Abfragen, Feldkennungen, Koordinaten, Diagnosen und Bearbeitungspläne. (`neverd_object_inspector_json_v1`)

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

In der Workbench **Datei → Objektdatei untersuchen…** oder **Ansicht → Unteransichten öffnen → Objektinspektor** wählen. Die Tabellen lassen sich filtern, die ausgewählte Tabelle nach Feldern durchsuchen und durch Anklicken einer Spaltenüberschrift sortieren. Bei gleichen Namen ohne Berücksichtigung der Groß- und Kleinschreibung oder gleichen Zahlenwerten werden die betreffenden Zeilen lexikografisch aufsteigend nach Feldkennung geordnet, auch bei absteigender Hauptsortierung. **Feldbytes (Hex)** zeigt das gespeicherte Feld und **Zielbytes (Hex)** dessen referenzierte Dateidaten. **Disassemblierung** setzt eine eindeutig zugeordnete Instruktionsposition in der geladenen Eingabe voraus.

Beim Anwenden eines Feldfilters löscht der Inspektor die bisherigen Zeilen und Felddetails. Wenn Sie während der Suche einen weiteren Filter anwenden, erscheinen nur die Ergebnisse des letzten Filters. Der Detailbereich zeigt den ersten Treffer und bleibt ohne Treffer leer.

| Position | Bedeutung |
| --- | --- |
| Datei | Physische Bytes der Eingabe oder eines benannten, unabhängig gespeicherten Mitglieds |
| Slice, Mitglied | Offset relativ zum ausgewählten Element im Container |
| Dekodiert | Offset im dekodierten Mitglied oder in der Quelldarstellung |
| RVA, VA, VM | PE-relative, virtuelle oder profilspezifische virtuelle Adresse |
| PC | Instruktionskoordinate im gewählten Bytecodebereich |

Ein mit Nullen gefüllter ELF-Bereich hat nur eine virtuelle Position. Bei einem PE-Zertifikat belegen der Verzeichniseintrag und das Zertifikat getrennte Dateibereiche. Ein komprimiertes Mitglied hat einen physischen Speicherbereich, seine Felder können dekodierte Offsets haben. Derselbe relative Offset in zwei Mach-O-Slices bezeichnet unterschiedliche Positionen in der Datei.

## Bearbeitungspläne und Export

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Ein Plan der Version 1 bindet den SHA-256-Wert des Originals und das Profil sowie gegebenenfalls Slice, EVM-Vertrag und Hardfork. Bei gleicher Feldbreite enthält die Operation das stabile `field` und die hexadezimalen `old_bytes` und `new_bytes`. Eine Operation `mapped_bytes` gibt außerdem `va` an und muss die Zuordnungs- und Relokationsprüfungen des vorhandenen Byte-Overlays bestehen.

Geeignete Felder können in Qt vorgemerkt werden. Rückgängig und Wiederholen bearbeiten die vorgemerkten Operationen. Nach dem Import eines Plans ist vor dem Export eine neue Vorschau erforderlich. Der Export verlangt einen neuen Pfad, öffnet die temporäre Ausgabe erneut und erhält die Eingabe. `changes` zeigt die genauen Unterschiede, auch eine neu berechnete PE-Prüfsumme ungleich null. Ein leerer byteerhaltender Plan kopiert auch Padding und nachgestellte Daten.

Strukturierte native Änderungen gelten für qualifizierte unsignierte PE- und Mach-O-Metadaten, entfernbare COFF-Metadatenabschnitte und nicht allokierte ELF-Notizen. Für SBF v0 werden VM-Abbild, Einstieg, Funktionen und Relokationen nach dem Export verglichen. Begrenzte lokale EVM-Annotationen erhalten Erstellungs- und Laufzeitbytecode sowie den Status des Commitments.

Für eine einzelne GGUF-Datei wird `gguf_reconstruction` mit `keep`, `remove` oder `replace` gewählt. Der Layoutbericht zeigt alte und neue Offsets, Padding und nicht referenzierte Bereiche. Beim Export werden Tensormetadaten und Nutzdaten-Digests geprüft. Die normale Tensorliste liest Metadaten. JavaScript verwendet die vorhandene Offline-Prüfung für Umschreibungen und exportiert in ein neues Verzeichnis.

## Unterstützung und Grenzen

`neverd objdump --capabilities` zeigt nach Eingabefamilie, Container, Profil, Architektur und Dateiart, welche Prüfungen, Extraktionen, Vorschauen und Schreibvorgänge verfügbar sind. Strukturierte Schreibvorgänge richten sich nach dem Profil. Signierte native Artefakte, aufgeteilte GGUF-Sätze und SBF v1–v4 sind für strukturierte Änderungen schreibgeschützt.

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

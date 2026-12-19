**Sprachen**: [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← Dokumentationsindex](README.md)

# Code oder Daten zum aktiven Analyseabbild hinzufügen

> Diese Seite fasst den [englischen Leitfaden](../analysis-sections.md) zusammen. Sie enthält das Modell, den Ablauf in der Arbeitsumgebung, die C-ABI samt Beispiel, die Grenzen, die Worker-Operationen, die CLI und die Prüfbefehle; die Beschreibung der Listing-Regression und die feineren Details zu Caches und Persistenz stehen im englischen Leitfaden.

Analyseabschnitte bilden vom Aufrufer gelieferte Bytes in ein geladenes natives Abbild ab. Sie nutzen die Segmente, Abschnitte und Symbole von `BinaryImage` und danach den vorhandenen Decoder, die Funktionsanalyse und die Pipeline LowIR → MedIR → HighIR → HighC, sodass die ursprünglichen Importe, Symbole und Globals im selben Abbild bleiben. Eine Umwandlung in LLVM IR oder ein neuer Decompiler ist nicht beteiligt.

Das ist eine Operation auf der Analysedatenbank: Sie schreibt keine PE/ELF/Mach-O-Header um, patcht keine Originalfunktionen, relokiert den gelieferten Maschinencode nicht und exportiert keine lauffähige geänderte Binärdatei. Der Erzeuger muss seine Bytes für die angeforderte virtuelle Adresse kodieren, einschließlich PC-relativer Verweise; `source_address` hält eine deklarierte Herkunft fest, keinen Nachweis der Äquivalenz zur Quellfunktion.

## Arbeitsumgebung

Öffnen Sie eine native Binärdatei und wählen Sie **Bearbeiten → Analyseabschnitt hinzufügen…**. Wählen Sie eine rohe Binärdatei, geben Sie eine unbenutzte hexadezimale virtuelle Adresse, einen Abschnittsnamen und Berechtigungen (`r`, `rw`, `rx` oder `rwx`) an und deklarieren Sie optional eine Funktion, die die Bytes abdeckt. Bei Erfolg springt die Arbeitsumgebung dorthin, und die üblichen Ansichten für Funktionsliste, Disassemblierung, CFG und F5-Pseudocode funktionieren. Schlägt die Validierung fehl, bleibt der Dialog mit der Engine-Diagnose geöffnet; ältere Engines deaktivieren die Aktion, und schreibgeschützte Projekte können keine Abschnitte hinzufügen oder entfernen.

**Speichern** schreibt die Bytes und Deklarationen in `<input>.neverd/analysis-sections.json`, gebunden an den SHA-256 der ursprünglichen Eingabe, und **Datei → Datenbank packen** nimmt diese Begleitdatei in die `.nddb` auf. Beim Öffnen der Eingabe oder des Projekts werden die gespeicherten Abschnitte wiederhergestellt; ein fremder Hash oder ein fehlerhafter Abschnitt lässt das Öffnen scheitern, ohne die aktive Sitzung zu ersetzen. Die Eingabebytes bleiben unverändert, und **Eingabedatei neu laden** verwirft nicht gespeicherte Ergänzungen.

## Öffentliche C-ABI

Die Deklarationen stehen in `include/neverd/sdk/NeverDCAPISession.h` und werden von `NeverDCAPI.h` eingebunden:

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

Hinzufügen und Entfernen liefern **1 bei Erfolg, 0 bei Fehler**; lesen Sie nach einem Fehler `neverd_last_error()` und geben Sie zurückgegebene Zeichenfolgen mit `neverd_free_string()` frei. Der Byte-Zeiger wird nur während des Aufrufs geliehen, und Aufrufe auf derselben Sitzung müssen wie andere Abbildänderungen serialisiert werden. Ein einzelnes Hinzufügen deklariert atomar einen Abschnitt und beliebig viele Funktionen darin. Beispiel für eine bereits geladene x64-Sitzung:

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

Wählen Sie Adressen, die das tatsächliche Abbild nicht verwendet, und lassen Sie bei einem Datenabschnitt `functions` weg. Größen sind positive Bytezahlen, Adressen, Offsets und Quelladressen dagegen **hexadezimale Zeichenfolgen**, die 64-Bit-Werte über JSON erhalten. Funktionsbereiche müssen in die gelieferten Daten passen und dürfen sich nicht mit anderen Deklarationen überlappen.

Die Abfrage liefert `schema: "neverd.analysis-sections.v1"` und ein `sections`-Array; jeder Abschnitt erhält `size`, und ein `include_data` ungleich null fügt `data_hex` und ein `sample_sha256` auf Wurzelebene hinzu. Entfernen Sie `size` und `data_hex`, bevor Sie eine exportierte Beschreibung an das Hinzufügen übergeben, und reichen Sie die dekodierten Bytes getrennt nach. `neverd_analysis_sections_import_json()` validiert den vollständigen Export samt Quell-SHA-256 und ersetzt dann atomar die aktiven Abschnitte; ein fehlerhafter späterer Abschnitt lässt das laufende Abbild unverändert. Die C-ABI liest oder schreibt nie Begleitdateien, daher erfolgt die Persistenz ausdrücklich an der Grenze von Aufrufer oder Worker.

## Validierung und Grenzen

Die Validierung prüft Namens- und Bereichskollisionen mit abgebildeten Segmenten und Abschnitten, Adressüberlauf und Zielbreite, Berechtigungszeichenfolgen, Symbolkonflikte, Funktionsbereiche und eine dekodierbare erste Anweisung; AArch64-Einträge brauchen eine Vier-Byte-Ausrichtung. Unterstützte Architekturen sind **x86, x64 und AArch64**, andere schlagen ausdrücklich fehl. Eine Funktion, die die Validierung besteht, kann später trotzdem auf nicht unterstützte Semantik stoßen, die die normale Analyse über ihre vorhandenen Fehler meldet.

Jede Sitzung erlaubt höchstens 128 Ergänzungen, 64 MiB materialisierte Bytes und 4096 deklarierte Funktionen, ohne implizites Nullauffüllen und ohne Offset in der Originaldatei. Das Entfernen ist auf Abschnitte beschränkt, die über diese API erzeugt wurden. Die Abschnittsabfrage meldet für diese Bytes `materialized_sz` unabhängig von `file_sz: 0`, sodass Verbraucher der Listenansicht hinzugefügten Code oder hinzugefügte Daten von nicht initialisiertem Speicher unterscheiden können. Eine erfolgreiche Änderung verwirft die Caches von Pipeline, Erkennung, Zeichenfolgen und Suche, und eine fehlgeschlagene Validierung veröffentlicht keine Abbildänderung. Eine PDB-, DWARF- oder MAP-Datei, die mit einem Abschnitt kollidiert, wird abgelehnt und lässt die Sitzung unverändert.

## Worker- und GUI-Integration

Der Worker bietet drei Operationen:

| Operation | Nutzlast | Ergebnis |
| --- | --- | --- |
| `analysis_sections` | `{}` | Versionierte Abschnittsbeschreibungen ohne Bytes |
| `analysis_section_add` | Beschreibung plus genau eines von `path` oder `data_hex` | Aktualisierte Metadaten |
| `analysis_section_remove` | `{"name":".recovered"}` | Aktualisierte Metadaten |

`path` ist ein UTF-8-Pfad zu den rohen Bytes, bis zum Sitzungslimit und außerhalb von IPC, während Inline-Hex weiterhin dem vorhandenen Frame-Limit von 8 MiB unterliegt. Stapelfunktionen verwenden dasselbe `functions`-Array wie die C-ABI. Hinzufügen und Entfernen erfordern eine Schreibsitzung und veröffentlichen eine Revision; Ablehnungen lassen die Revision unverändert. `metadata.analysis_sections_supported` meldet die Unterstützung durch die Engine, sodass ältere Engines ihre Browse-Operationen behalten. Aufrufer auf GUI-Seite verwenden `Session::addAnalysisSection()` und `Session::removeAnalysisSection()`.

Snapshots der Hintergrundanalyse tragen die aktiven Ergänzungen, auch nicht gespeicherten Code, hexadezimal in einem Worker-Frame in den schreibgeschützten Analyse-Worker; Ergänzungen, die für den Frame zu groß sind, lassen die Hintergrundanalyse mit `budget_exceeded` scheitern, bevor irgendein Byte kodiert wird.

## CLI

Die eigenständige CLI nutzt dieselbe Bibliothek und dieselbe Begleitdatei wie die Arbeitsumgebung:

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` ist die oben gezeigte Beschreibung `neverd.analysis-section.v1`. Ohne Änderungsoptionen listet der Befehl die Ergänzungen auf; Hinzufügen braucht sowohl eine Beschreibung als auch eine Rohbytedatei, und Hinzufügen und Entfernen schließen sich gegenseitig aus. Eine erfolgreiche Änderung veröffentlicht atomar die Begleitdatei der Eingabe, eine fehlgeschlagene lässt den gespeicherten Zustand unberührt.

Die CLI erwirbt die Schreibsperre des Projekts **vor** dem Wiederherstellen des gespeicherten Zustands und lehnt die Änderung daher ab, solange eine GUI oder ein Worker dieses Lease hält; Lesebefehle brauchen kein Lease. Eine vorhandene `.nddb` bleibt ihr eigener gespeicherter Snapshot, und dieser Befehl legt sie weder an noch ändert er sie.

## Verifikation

`NeverDWorkerAnalysisSections` testet die echte gemeinsam genutzte Bibliothek direkt und über IPC, `NeverDGuiAnalysisSections` steuert den produktiven Dialog zum Hinzufügen eines Abschnitts gegen den echten Worker, und `NeverDAnalysisSectionsCLI` startet echte Unterprozesse zum Hinzufügen, Auflisten und Entfernen über PE32, PE64 und ELF für x64 und AArch64.

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```

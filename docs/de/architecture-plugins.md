**Sprachen**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← Dokumentationsindex](README.md) · [Python SDK](python-plugins.md)

# Ein Architektur-Plugin schreiben

Ein Prozessor-Plugin legt Dateiformat, Register, Befehlsgrenzen, Disassemblierung und
LowIR-Semantik fest. Eine neue Architektur im Kern von NeverD ist dafür nicht nötig.
Nach einmaliger Registrierung öffnen Sie die Datei in der gewohnten Arbeitsumgebung.
Aus der Disassemblierung gelangen Sie mit der Leertaste zum Kontrollflussgraphen und mit F5 zum Pseudocode.

Auf der Kommandozeile lädt `neverd arch` nur die mit `--plugin` angegebene Python-Datei.
Es durchsucht weder das Plugin-Verzeichnis noch lädt es die Eingabe als natives Programm.
**Prüfen Sie den Code vorab.** Schon `--list` importiert das Modul mit Ihren Benutzerrechten.

<!-- i18n-section: examples -->
## Beide Beispiele ausprobieren

Konfigurieren Sie einen [Release-Build](../../CONTRIBUTING.md#choose-a-build-profile)
mit `NEVERD_BUILD_SHARED=ON` und `NEVERD_ENABLE_PYTHON_PLUGINS=ON`. Sie benötigen die
Entwicklungsdateien von CPython ab 3.10 und für die Oberfläche `NEVERD_BUILD_GUI=ON`.
Für die CLI allein lassen Sie die Ziele `neverd-gui` und `neverd-worker` weg.
Führen Sie die Befehle im Stammverzeichnis des Repositorys mit noch freien Ausgabedateinamen aus.
Bei einem installierten Paket überspringen Sie den Build und setzen `nd` und `sdk` auf
das Programm und das passende Python-SDK aus diesem Paket.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) schreibt 41 nach `acc`, addiert 1 und kehrt zurück.
[Das zweite Beispiel](../../pluginsdk/python/fixtures/architecture_demo.py) ist eine
**synthetische Parser-Eingabe, kein CPU-Update**. In `uc_1fc0` wird `rdx = rax - 42` berechnet.
`uc_zf` hält fest, ob das Ergebnis null ist. Falls ja, gilt `rcx = rax ^ 0x55`, sonst
`rcx = rax + 1`. Die Arithmetik arbeitet modulo 2⁶⁴. Der Rückgabewert ist der Abschlussstatus
der Zustands-ABI, nicht `rcx`.

Die lineare Liste enthält mit ungenutzten Plätzen 320 Einträge. Von 2304 abgebildeten Bytes
sind 72 erreichbar: drei Blöcke mit zehn Befehlen einschließlich zweier Sequenzwörter.

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## Das Beispiel in der Arbeitsumgebung öffnen

1. Wählen Sie im selben NeverD-Build **Plugins → Pluginmanager… → Prozessor registrieren…**.
   Wählen Sie `sdk/python/examples/zenella.py`, prüfen Sie den Pfad und bestätigen Sie das Vertrauen.
   Es handelt sich nicht um ein Prozessmanifest für die GUI. Die erzeugte Datei reicht aus;
   Sie benötigen weder einen CLI-Bericht noch ein separates Anzeigeprogramm.
2. Öffnen Sie `zen2-demo.bin` über **Datei → Öffnen**. Der Dateikopf wählt automatisch
   **Zenella — amd_zen2_ucode** aus. Behalten Sie Offset und Einstieg bei. Öffnen Sie unter
   „Funktionen“ den Eintrag `uc_1fc0`. Bei `0x380` steht `mov.q rcx, rax`.
3. Drücken Sie in der Disassemblierung die **Leertaste**. Der Block mit `0x390` verzweigt
   zu `0x398` und `0x3a4`. Drücken Sie **F5** für die aktuelle Funktion. Auf einem Pfad wird 1
   addiert, auf dem anderen mit `0x55` XOR-verknüpft. Graph und Pseudocode verwenden die
   geprüften Operationen, nicht den Text der Disassemblierung. Setzen Sie den Cursor auf die
   XOR-Anweisung und drücken Sie **Tab**, um zum Befehl bei `0x3a4` zurückzukehren.
4. Registrieren Sie auch `examples/tiny_arch.py`. Wählen Sie beim Öffnen von `tiny8.bin`
   manuell **Tiny8 — tiny8**. `0x0` ist ein gültiger PC. F5 zeigt für `state->acc` den Wert `0x2A`.

Gespeichert wird ein **lokaler Pfad**. Ein aktiviertes Skript kann schon bei der Dateierkennung
im Analyseprozess ohne Sandbox laufen. Deaktivieren oder entfernen Sie den Eintrag im Manager,
ohne die Datei zu löschen. Öffnen Sie die Eingabe nach Änderungen erneut. Die Projektdatei
`load.json` speichert Plugin-Name, ISA-ID, Dateioffset und optionalen logischen Einstieg,
nie einen Python-Pfad. Registrieren Sie auf einem anderen Rechner zuerst eine vertrauenswürdige
Kopie. Der Offset bezeichnet den Containeranfang, der Einstieg einen logischen PC, etwa `0x3a4`
für das zweite Paket. Addieren Sie den Offset nicht zum PC.

Verfügbar sind Befehlsliste, erreichbarer CFG, LowIR und Quelltext. NeverD setzt keine native
ABI voraus und bietet hier weder schnelle native Dekompilierung noch Assembler-Patches an.
Reine Disassembler liefern keinen CFG oder Pseudocode. Bei einem Dekodierfehler bleiben
die bisherigen Befehle samt Fehlergrund sichtbar. Fehlende Semantik wird nicht erraten.
Portieren Sie Dateizuordnung, Dekoder und Semantik statt der Python-Importe von Binary Ninja.
Beide Beispiele verwenden nur das NeverD-SDK und die Python-Standardbibliothek.

<!-- i18n-section: authoring -->
## Einen eigenen Prozessor erstellen

Kopieren Sie [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) als `mine.py` ins
Stammverzeichnis. Ändern Sie den Plugin-Namen `Tiny8` in `TinySub` und die ISA-ID `tiny8` in
`tiny_sub`. Ergänzen Sie für die Subtraktion in `decode` das Tupel nach `if opcode not in` um
`0x21`. Fügen Sie direkt nach `n = data[1]` die beiden Zeilen mit vier Leerzeichen Einzug ein.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

Die Bytes bedeuten `41 - 1`. Registrieren Sie `mine.py` und öffnen Sie `tiny-sub.bin` als
**TinySub — tiny_sub**. CLI und F5 sollten für `state->acc` jeweils `0x28` anzeigen.
Passen Sie nun `load` und `decode` an Ihr Dateiformat und Ihren Befehlssatz an.
Weder ein neuer Build noch Binary Ninja ist erforderlich.

1. Versehen Sie eine Unterklasse von `ArchitecturePlugin` mit
   `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`. `architectures` ist ein Tupel
   von `Architecture`-Deskriptoren mit eindeutigen IDs. Eine Datei kann mehrere ISAs anbieten.
   Für eine reine Befehlsliste können die Register entfallen. Implementieren Sie `probe(data)`
   nur bei zuverlässiger Erkennung anhand des Inhalts. Geben Sie die registrierte ID oder
   `None` zurück. Ohne Erkennung bleibt die manuelle Auswahl möglich.
2. Deklarieren Sie `Register(name, offset, size)` nach aufsteigendem Byteoffset, ohne Überlappung.
   Verwenden Sie eindeutige C-Bezeichner, die keine Schlüsselwörter sind, und Breiten von 1, 2, 4
   oder 8 Bytes. Das letzte Feld bestimmt das Ende der Registerbank. `reg.view(2, 1)` greift
   nur auf die Bytes 1 und 2 zu. Soll die ISA höhere Bytes löschen, geben Sie eine explizite
   Erweiterung aus.
3. `load(data, architecture)` erhält die Bytes ab dem gewählten Offset und optional eine ISA-ID.
   Prüfen Sie den Container, lehnen Sie mehrdeutige Auswahlen ab und liefern Sie
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`.
   `base` ist der logische PC von `code[0]`. Auch Marken beziehen sich auf logische PCs.
   Geben Sie bei einem unveränderten Ausschnitt aus `data` mit `file_offset=...` dessen relative
   Position an. Das SDK prüft die Bytes und erkennt bei der gesamten unveränderten Eingabe
   den Offset null. Lassen Sie die Angabe bei transformiertem Code weg. Metadaten müssen
   JSON-kompatibel sein. `regions=(FileRegion(name, offset, size, kind), ...)` benennt
   geordnete, disjunkte Bereiche relativ zu `data`. `info` addiert für absolute Dateipositionen
   den Containeroffset.
4. `decode(window, pc)` erhält bis zu 4096 Bytes des aktuellen Bereichs und liefert
   `Instruction(size, text, (op(...), ...))`. Die Aufrufreihenfolge ist nicht zwingend linear.
   Ermitteln Sie Nachbarbefehle aus PC und abgebildeten Bytes, nicht aus dem letzten Aufruf.
   Die Befehlsfelder folgen der Bytefolge der ISA, die Registerbank ist immer Little-Endian.
5. `const(value, size)` steht für ein vorzeichenloses Bitmuster, `temp(byte_offset, size)`
   für einen befehlslokalen Zwischenwert. Ein direktes `COND_BR` erwartet ein Ziel von acht
   Bytes und eine Bedingung von einem Byte. `RETURN` beendet den Pfad. Siehe
   [Operationsverträge](../bytecode-profiles.md#semantic-contract). Ist nur die Länge bekannt,
   liefern Sie `Instruction(size, text, unsupported=reason)`. Ist auch die Länge unbekannt,
   lösen Sie `ValueError` aus. Ersetzen Sie unbekannte Befehle nie durch NOP.
6. Standardmäßig reicht eine Funktion vom Einstieg bis zum Ende der Abbildung. Für mehrere
   Funktionen geben Sie mit `functions=(FunctionRange(entry, end, name), ...)` disjunkte
   Intervalle mit exklusivem Ende an. `bindings={pc: name}` benennt direkte externe Aufrufe.
   Nach Auswahl eines Einstiegs gelten die übrigen Funktionen als benannte Aufrufziele.

Das SDK nutzt denselben Dekoder wie [externe Bytecode-Profile](../bytecode-profiles.md).
NeverD prüft Breiten, Datenfluss der Zwischenwerte, Sprungziele, Überlappungen und Aufrufbindungen.
Es erstellt erreichbare LowIR-Blöcke, bevor es Registerzugriffe auf die Zustands-ABI abbildet.
Das Ergebnis beschreibt die Semantik des Plugins und belegt keine Übereinstimmung mit der Hardware.

<!-- i18n-section: interfaces -->
## Ansichten und Schnittstellen

| Option | Bedeutung |
| --- | --- |
| `--list` | IDs, Bytefolge und Fähigkeiten zur Disassemblierung und Übersetzung, ohne Eingabe |
| `--view info` | Dateibereiche, Abbildung, Felder, Marken, Funktionsgrenzen und Metadaten |
| `--view disasm` | Lineare Liste mit Gründen für nicht unterstützte Befehle bekannter Länge |
| `--view check` | Native Prüfung und Anzahl erreichbarer Elemente, keine Ausführung |
| `--view lowir` | Geprüfte erreichbare Befehle und skalare Operationen des Plugins |
| `--view cfg` | Halboffene Basisblöcke und logische Nachfolger-PCs vor der ABI-Umsetzung |
| `--view xrefs` | Direkte Sprünge und Aufrufe nach Quell-PC, ohne impliziten Übergang zum Folgebefehl |
| `--view pseudocode` (Standard) | HighC mit Registerfeldern zum Lesen, nicht zum Kompilieren |
| `--view report --json` | Pseudocode, CFG, direkte Verweise und erreichbare Befehle in einem Durchlauf |
| `--view highc` / `--view llvmc` | C mit Bytebereich des Aufrufers; `--optimize` nur für `llvmc` |

`--arch ID` wählt eine ISA, `--offset N` die Containerposition und `--entry PC` den logischen
Einstieg (dezimal oder mit `0x`). `--entry 0x3a4` wählt nur das zweite Paket. `--json` liefert
strukturierte Felder, `-o PATH` erstellt ausschließlich neue Dateien. Eine nicht unterstützte
erreichbare Operation bricht die Wiederherstellung ohne Teilausgabe ab. Eingaben sind auf 64 MiB
begrenzt. Weder Befehle noch erzeugter C-Code werden ausgeführt. `LOAD` und `STORE` im C-Code
verwenden **Hostadressen** des Aufrufers, keinen abgebildeten Gastspeicher. Siehe
[Zustandssemantik](../bytecode-profiles.md#semantic-contract).

In Python liefert `plugin.analyze(data, view="report", ...)` ein Dictionary. Für `list`, `probe`,
`info` und `disasm` genügt das SDK. Zur Wiederherstellung verwenden Sie den eingebetteten Host
oder übergeben mit `HostAPI` aus `neverd_plugin.ffi` den Parameter
`api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`. In der
[C-API](../../include/neverd/sdk/NeverDCAPIPlugin.h) folgt `neverd_plugins_architecture_json_v1`
auf `neverd_plugins_load_file` und `neverd_plugins_init`. Senden Sie
`{"schemaVersion":1,"view":"report"}`, optional mit `architecture`, `entry`, `offset` und `optimize`.
Ein Nullzeiger meldet einen Hostfehler (`neverd_last_error`), sonst enthält das JSON `ok` und
`text` oder `error`. Geben Sie die Zeichenkette mit `neverd_free_string` frei und beenden Sie die Plugins.

Für die **Dateisitzung** der Oberfläche laden und initialisieren Sie das Plugin in derselben
Sitzung. Übergeben Sie `{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` an
`neverd_session_set_load_options` und rufen Sie dann `neverd_session_load` auf. Verwenden Sie
logische PCs für `neverd_function_disasm_json`, `neverd_cfg_json` und `neverd_decompile`.
Lassen Sie das Plugin bis zum Ende aller Abfragen initialisiert.

<!-- i18n-section: zenella -->
## Beispiel Zenella und Grenzen

[zenella.py](../../pluginsdk/python/examples/zenella.py) ist ein eigenständiges NeverD-Beispiel
auf Grundlage der Format- und Befehlsanalyse aus [Kaya Ercihans Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5)
(GPL-3.0-only). Es importiert oder verbreitet die Binary-Ninja-Implementierung nicht.

- `amd_zen1_ucode` und `amd_zen2_ucode`: Format 0x8004, 0xc80 Bytes. Ab 0x380 enthalten
  64 Pakete je vier 64-Bit-Operationen und ein 32-Bit-Sequenzwort. Die ROM-Namen `uc_1fc0` bis
  `uc_1fff` bezeichnen Paketanfänge. Modelliert sind Transfers, MOVXY-Endpunkte, Ganzzahlarithmetik,
  Übertrag und Entlehnung, Logik, Verschiebungen und Rotationen mit begrenztem Direktwert,
  ausgewählte segmentierte Speicherzugriffe, Flag-Tests, direkte Sprünge im Bereich und
  Sequenzaktionen. Der Zustand belegt 312 Bytes: 32 Register und sechs Segmentbasen zu je acht
  Bytes sowie zwei Gruppen von je vier booleschen Ein-Byte-Flags. SF/OF sind Eingaben, es werden
  keine Schreibzugriffe unterstellt. Unbekannte Flag-Effekte, ungesicherte Zählwerte, bedingte
  MOVXY-Auswahl, nicht modellierte Modifikatoren und ROM-Sprünge außerhalb der Abbildung stoppen
  die Übersetzung.
- `amd_zen5_ucode`: 0x3820 Bytes. Der Selektor bei 0x322 im zweiten Kopf wählt die
  Vergleichs-/Maskenansicht 0x8015 bei 0x420 oder die serialisierten Kandidaten 0x8010 bei 0x418.
  Nur erschlossene Felder und gespeicherte Sequenzwörter werden angezeigt, kein CFG oder Pseudocode.
- `amd_prezen_ucode`: 28-Byte-Triaden von K8/K10 mit Handler-Metadaten, nur als Liste.
  Die logischen Adressen beginnen bei 0x15000, nicht beim Dateioffset 0x40.

Der Parser liest einen Datensatz am gewählten Offset. Er lehnt abgeschnittene Formate, widersprüchliche
ISA-Angaben und verschlüsselte Nutzdaten neuerer Formate ab. Er authentifiziert, verändert, installiert
oder startet keine Updates. Die Tests nutzen synthetische Daten, keine Hardware-Konformitätsprüfung.

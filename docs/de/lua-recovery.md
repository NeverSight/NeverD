**Sprachen**: [English](../lua-recovery.md) | [简体中文](../zh-CN/lua-recovery.md) | [繁體中文](../zh-TW/lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](../ko/lua-recovery.md) | [Français](../fr/lua-recovery.md) | [Deutsch](lua-recovery.md) | [Español](../es/lua-recovery.md) | [Italiano](../it/lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← Dokumentationsindex](README.md)

# Lua-Quelltext-Rekonstruktion

Ziehen Sie die Datei in die [Arbeitsumgebung](gui.md), um Quelltext und Originalbefehle nebeneinander zu lesen.

> Diese Seite fasst den [englischen Leitfaden](../lua-recovery.md) zusammen. Sie enthält die Befehle, die Tabelle der Versionen und Profile, die Ergebniszustände, die Sicherheitsgrenzen und die Prüfbefehle; Layout- und Ausgabedetails zu den einzelnen Releases stehen im englischen Leitfaden.

Führen Sie `neverd lua` aus oder wählen Sie **Befehlspalette → Lua-Quelltext rekonstruieren…**. Beide nutzen denselben Offline-C++-Reader, und die Desktop-Arbeitsumgebung schickt die Anfrage an ihren Analyse-Worker. Wählen Sie **Upstream-Luau** für das Artefakt eines Standard-Compilers oder **Upstream-Luau 0.659**, um Bytecode- und Typversionen genau dieses Releases zu verlangen. Luau-Bytecode trägt keine Erkennungssignatur; ein Dateiname allein kann deshalb seine Opcode-Kodierung nicht festlegen.

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

Die Standardansicht wählt den Einstiegsprototyp aus. Der JSON-Bericht listet nullbasierte Prototyp-IDs, Code, Diagnosen und Navigationsdaten auf. Wählen Sie in der Desktop-Arbeitsumgebung einen Prototyp und eine Bytecode-Zeile, um zur passenden Quellzeile zu springen; **Nachweise** zeigt den Header, die Debug-Metadaten und den SHA-256 der Eingabe. Kopieren und Quelltext-Export beziehen sich auf den gewählten Prototyp, der Berichtsexport umfasst alle Prototypen, und Dateiexporte legen immer eine neue Datei an. Strg+C in der CLI und **Abbrechen** im Dialog fordern einen Stopp an; das Schließen des Dialogs gibt seinen Worker frei.

## Versionsabdeckung

| Eingabe oder gewähltes Profil | Erkennung | Geprüft mit |
| --- | --- | --- |
| UTF-8 `.lua`, `.luau` | Dateiendung und Textprüfung | Extraktion, Kopieren/Export und Übereinstimmung von CLI und GUI |
| PUC Lua 1.0, 1.1, 2.1, 2.2 | Quelltexteingabe; diese Releases erschienen vor dem externen Binär-Compiler | UTF-8-Extraktion |
| PUC Lua 2.4 | Signatur und Dateiversion 0x23 | 2.4, einschließlich eines originalen 32-Bit-Erzeugers |
| PUC Lua 2.5 und 3.0 | Gemeinsame Dateiversion 0x25 | 2.5 und 3.0 |
| PUC Lua 3.1 und 3.2 | Getrennte Dateiversionen 0x31 und 0x32 | 3.1 und 3.2.2 |
| PUC Lua 4.0 | Signatur, Version 0x40 und Zahlenprobe | 4.0.1 |
| PUC Lua 5.0 | Signatur, Version 0x50, Instruktionslayout und Zahlenprobe | 5.0.3 |
| PUC Lua 5.1 | Signatur, Version 0x51, ABI-Header | 5.1.5 |
| PUC Lua 5.2 | Signatur, Version 0x52, ABI-Header und -Ende | 5.2.4 |
| PUC Lua 5.3 | Signatur, Version 0x53 und Zahlenproben | 5.3.6 |
| PUC Lua 5.4 | Signatur, Version 0x54 und Zahlenproben | 5.4.8 |
| PUC Lua 5.5 | Signatur, Version 0x55 und vier Darstellungsproben | 5.5.0 |
| LuaJIT 1.0 und 1.1 | Explizite Laufzeitprofile und gemeinsamer Lua-5.1-Header | 1.0.3 und 1.1.8 |
| LuaJIT 2.0 | ESC-LJ, Dump v1 | Revision `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ, Dump v2 und Kompatibilitätsflags | Beide Dump-Frame-Layouts bei Revision `3bfb8fa4ab970b36d42d108ead04e92341c49998` |
| Upstream-Luau 0.659 | Explizites Profil, Bytecode 6, Typversion 3 | Compiler `f8a1e0129dce62c8c07ed5828781438e74452671`, `-O0`, einschließlich der Typmetadaten von `-t1` |
| Upstream-Luau | Explizites Profil, serialisierte Versionen 1 bis 14, Typversionen 1 bis 3, sofern vorhanden | Eigene Compiler-Ausgabe für jede serialisierte Version und alle drei Typkodierungen |
| Andere Revisionen, Kodierungen oder Einbettungen | Behält die verfügbaren Versions- und Profilbelege; nicht unterstützte Layouts enden an ihrer Grenze | Ungeprüft |

- Wählen Sie `luajit-1.0` für einen bekannten LuaJIT-1.0-Erzeuger: Dessen Lua-5.1-Alpha-Header entspricht der späteren Dateisignatur, das Prototyp-Layout unterscheidet sich jedoch. Das Profil `luajit-1.1` hält eine vom Aufrufer angegebene Laufzeit für das stabile 5.1-Format fest. Die automatische Erkennung meldet die Formatfamilie und probiert die Alpha-Datensatzreihenfolge, wenn das stabile Layout scheitert; beide Versuche teilen sich das Job-Budget.
- Die PUC-Fixtures verwenden 32-Bit-C-`int`, binary64-Zahlen und Little-Endian-Instruktionswörter. Der Reader folgt der Byte-Reihenfolge des Headers und dem serialisierten 4/8-Byte-`size_t`; ganzzahliges `lua_Number`, nicht standardkonforme Chunk-Formatnummern und andere Zahlendarstellungen führen zum Ergebnis „nicht unterstützt“.
- Revision des Erzeugers und GC64-Konfiguration eines LuaJIT-Dumps lassen sich nicht aus dessen Bytes ableiten. Das Luau-Profil deckt stabile serialisierte Formate von Upstream-Tags bis 0.748 ab; experimenteller Klassen-Bytecode 100 und eigene Opcode-Encoder brauchen ein eigenes Layout.

## Das Ergebnis lesen

- `language-recovery-v1` hält den SHA-256 der Eingabe, das gewählte Profil, die Header-Belege, den Wurzelprototyp und das Funktionsinventar fest. Instruktions-Offsets sind Datei-Byte-Offsets, PCs zählen serialisierte Wörter, und Quellzeilennummern beginnen bei eins. Die ursprünglichen Debug-Namen und Zeilennummern bleiben von den erzeugten Register- und Upvalue-Namen getrennt.
- Das Gesamtergebnis und jede Funktion haben einen ausdrücklichen Status. Reiner Text ergibt `extracted_source`, ein vollständig ausgedrückter Rumpf ergibt `reconstructed_source`. Eine ungelöste Instruktion, ein offenes Ergebnisfenster, eine Capture-Lebensdauer oder ein Sprung ergibt `partial_reconstruction` mit einer Diagnose für diesen Prototyp, während fertige Geschwisterfunktionen und die Bytecode-Belege weiter einsehbar bleiben.
- Fehlerhafte Datensätze, unbekannte Profile, E/A-Fehler, erschöpftes Budget und Abbruch haben jeweils eigene Ergebnisse. Die CLI beendet sich bei unvollständiger Rekonstruktion mit einem Wert ungleich null und kann die Belege trotzdem mit `--json` exportieren.
- Die Parser lesen unveränderliche Bytes, ohne Lua-Loader, VM oder Plugin aufzurufen. Eine Anfrage nimmt höchstens 512 KiB Eingabe, 8.192 Instruktionswörter und 32.768 Inventar- und Dekodierelemente an; Textexpansion und Verschachtelung haben eigene Grenzen. Aus gestrippten Daten werden weder ursprüngliche Bezeichner noch die Version des Erzeugers abgeleitet.

## Prüfung

- Die eigenen Quellen und das Compiler-Manifest in `unittests/lua/fixtures` decken Artefakte mit und ohne Debug-Informationen, Kontrollfluss, Varargs, Ganzzahl-Untertypen, Metamethoden-Reihenfolge und Finalisierung ab. Das Verhaltensqualifizierungs-Skript kompiliert die eigenen Eingaben, prüft die aufgezeichneten Byte-Hashes und führt den ursprünglichen sowie den rekonstruierten **Quelltext** mit dem jeweils passenden Interpreter aus. Übergebener Bytecode wird nie ausgeführt.
- Das Release-Manifest hält Compiler, Flags, Eingabe-Hash und unabhängige Instruktionsbeobachtungen fest. Einen Eintrag reproduzieren Sie mit `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH`.
- `unittests/lua/LuaRecoveryTests.cpp` deckt beschädigte Operanden, fehlende Hilfswörter, jedes abgeschnittene Präfix repräsentativer Chunks und den Abbruch ab. `tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp` vergleicht echte CLI- und Desktop-Exporte.

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

Zu den Referenzen für das Serialisierungsformat gehören die [PUC-Lua-Releases](https://www.lua.org/versions.html), die [LuaJIT-Dump-Definitionen](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h) und die [Luau-0.659-Bytecode-Definitionen](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h).

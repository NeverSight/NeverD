**Sprachen**: [English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← Dokumentationsindex](README.md)

# Bibliothekserkennung und Quellansichten

> Diese Seite fasst den [englischen Leitfaden](../library-recognition.md) zusammen; Einzelheiten zu den Fixtures und die Randfälle des Einklappens bleiben dort.

Pakete mit Bibliotheksmerkmalen heften Belege an vorhandene Funktionen und Instruktionen und liefern damit lesbare Identitäten und umkehrbar einklappbaren Quellcode in HighC und LLVMC. Die Erkennung ersetzt nie einen Funktionsrumpf, führt für eine Inline-Operation kein Aufrufziel ein, ändert keine Aufrufargumente und gibt kein Umschreiben der Binärdatei frei.

## Unterstützte Profile

Der festgeschriebene Baum `signatures/features` enthält 59 Regeln; seine Abdeckungstabelle (`signatures/features/COVERAGE.md`), die Manifeste und die archivierten Compilerausgaben halten Quellen, Hashes, Toolsets und Konfigurationen fest.

| Profil | Operationen (Regeln) |
| --- | --- |
| libc++ `cc7be199`, Clang 22.1.6, arm64 Mach-O, C++17, O2 | `basic_string<char/wchar_t>` und `vector<uint32_t/uint64_t>`: size, empty, data, capacity (16) |
| MSVC STL 14.44.35207, x64 PE/COFF, `/MT`, C++17, O2 | dieselben String- und Vector-Accessoren (16) |
| ATL/MFC-Strings auf dem MSVC-Profil, `StrTraitATL<ChTraitsCRT>` | Konstruktion, Kopie, Zuweisung, GetBuffer, ReleaseBuffer (10 Byteregeln für ganze Funktionen); length, empty, data (6 Ausdrucksregeln) |
| ATL COM auf dem MSVC-Profil, `CComPtr<IUnknown>` | Konstruktion, Kopie, Zuweisung, Freigabe, Zerstörung (6) |
| musl 1.2.5, Clang 22.1.6, x64 ELF | memcpy, memmove, memset, memcmp, strlen (5 Byteregeln für ganze Funktionen) |

Jede Regel braucht einen unabhängigen Beleg: ein Membersymbol oder einen verifizierten Receiver-Typ samt Layout und Datenfluss (STL, ATL/MFC-Strings), die Receiver-Identität samt virtuellen Slots, Guards, Stores und AddRef/Release-Reihenfolge (COM) oder vollständig geprüfte Bytemuster (libc). CString- und libc-Regeln beanspruchen nur die Abdeckung ganzer Funktionen.

Allgemeine C++-Namen von Konstruktoren, Destruktoren und Zuweisungen identifizieren für sich keine Bibliothek, und eine Quellrevision benennt die Herkunft einer Regel, nicht die Version, mit der ein Ziel gebaut wurde. Andere Layouts, Allokatoren oder Traits, `vector<bool>`, Debug- oder Härtungskonfigurationen, andere Architekturen, LTO und gestrippte strukturelle Doppelgänger ohne unabhängige Receiver-Identität bleiben unklassifiziert.

## Laden und Prüfen

Verwenden Sie eine einzelne Merkmalsdatei oder die automatische Auswahl aus einem Signaturbaum:

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` liefert `schema_version:1` und ein Array von C-Quellseiten. Erforderlich sind `--func` und die Standardsprache C (optional `--llvm`); eine Kombination mit `--no-opt` oder Devirtualisierung ist nicht möglich. Grenzen: 2 MiB pro Seite, 32 MiB pro Funktion und 64 MiB für das JSON-Ergebnis der CLI; eine Überschreitung ist ein Fehler.

Öffnen Sie in der Arbeitsumgebung die Binärdatei, wählen Sie **Datei → Datei laden → FLIRT-Signaturdatei...** und dann ein `.json`-Merkmalspaket oder eine `.pat`-Datei. In den Fenstern für C und LLVMC zeigt der Schalter **Bibliothekscode einklappen** jede erkannte Bibliotheksoperation als einzeilige Zusammenfassung; ein Klick auf eine Zusammenfassung oder die Plustaste des Ziffernblocks stellt ihren Quellcode wieder her. Kopieren und Exportieren behalten den vollständigen Quellcode. Das Laden eines anderen Pakets macht Analyse- und Einklappzustand ungültig, und ein abgelehntes Paket behält den letzten gültigen Snapshot.

## Vertrag für Identität und Zuordnung

Die Sitzung hält Rohnamen, Linkage-Namen, Anzeigenamen und ausgegebene C-Bezeichner getrennt. Benutzernamen haben Vorrang, danach folgen Debug-Informationen, Symbole, Importe/Exporte und Linker-MAP-Daten; ein eindeutiger Treffer auf eine ganze Funktion wird nur dann zum Anzeigenamen, wenn kein maßgeblicher Name existiert. Die Erkennung erzeugt keine STL-Typbibliothek, daher lassen sich PDB-gestützte Ansichten, die externe Record-Typen wie `vector` oder `basic_string` nennen, weiterhin nicht allein kompilieren.

`neverd_resolve_addr` liefert optional `display_name`, `linkage_name`, die Herkunft von Name und Anzeige, `recognition_state` und `library_annotations`; Funktionslisten, Querverweise, Aufrufgraphen und Quellseiten teilen sich diese Identität. Abfragen vor der Analyse melden `pending`, nicht „keine Übereinstimmung“.

`neverd_ir_view_json` ergänzt C-Seiten um `function_identity` und `library_regions`. Eine Region trägt einen Geltungsbereich (`whole-function`, `inline-expression`, `inline-region` oder `call-site`), die ursprünglichen Vorkommen, Hashes von Regel, Profil und Beleg sowie UTF-8-Bytebereiche; Regionen an Aufrufstellen tragen zusätzlich die ursprüngliche `callee`-Adresse und `callee_identity`. Keine C-ABI-Struktur wächst, und bestehende Clients können diese optionalen Felder ignorieren. Siehe das [Worker-Protokoll](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping).

Erkennung und Einklappbarkeit sind getrennte Ergebnisse. Zum Einklappen muss jedes behaltene Vorkommen vollständig auf den tatsächlich ausgegebenen Quellcode abgebildet sein, und die markierte Ausgabe muss den gewöhnlichen C-Code Byte für Byte reproduzieren, bevor ein Bereich veröffentlicht wird; gelöschte oder mehrdeutige Beobachtungen bleiben unbekannt, und überlappende Regionen bleiben aufgeklappt, es sei denn, eine bewiesene umschließende Operation besitzt ein verschachteltes Einklappen. Die Ausnahmebehandlung wird nicht beansprucht: Unbekannte Aufräumziele, unvollständige Metadaten und nicht unterstützte Ausnahmepfade können keine COM-Richtlinie belegen.

## Verifikation

Bauen und starten Sie `NeverDLibraryRecognitionTests` und `NeverDSessionCAPITests` wie im [Testleitfaden](testing.md) beschrieben. Sie verarbeiten die ursprünglichen Compilerausgaben des Repositorys mit den Bibliotheksmerkmalen und decken alle fünf Profile, Beinahe-Treffer, Konflikte, die Namensrangfolge und die umkehrbare Quellabbildung ab. Die [Verbraucher-Quittung](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md) hält die getestete Engine-Revision, exakte Zahlen, Baseline-Fehler und übersprungene Abdeckung fest; eine bestandene Profilmatrix bedeutet weder einen grünen Test-Gesamtlauf des ganzen Repositorys noch Unterstützung für eine ungetestete Laufzeitkonfiguration.

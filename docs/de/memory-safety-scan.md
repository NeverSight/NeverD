**Sprachen**: [English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← Dokumentationsindex](README.md)

# Native Speichersicherheitsprüfung

> Diese Seite fasst den [englischen Leitfaden](../memory-safety-scan.md) zusammen. Sie enthält die Befehle, die Berichtsfelder, die Exit-Codes, die unterstützten ELF-Ziele und die Grenzen; die detaillierten Audit-Zähler und Beweisregeln stehen im englischen Leitfaden.

Führen Sie die statische Prüfung nur für Binärdateien aus, die Ihnen gehören oder die Sie bewerten dürfen. Standardmäßig prüft sie Objektlebensdauer, Initialisierung, Grenzen und Formatstrings.

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

Beim Kopieren eines macOS-Builds müssen `neverd` und die passende `libneverd.dylib` zusammenbleiben. Die CLI sucht das SDK im eigenen Verzeichnis, sodass das kopierte Paar direkt lauffähig ist.

In der Desktop-Arbeitsumgebung öffnen Sie die Binärdatei und wählen **Optionen → Analyse → Speichersicherheitsprüfung**. Wählen Sie die Analysatoren und klicken Sie auf **Prüfen**. Die Statuszeile jedes Analysators zeigt seine Abdeckung. Wählen Sie einen Befund, um seinen Geltungsbereich, seine Nachweise und die Quelle zu untersuchen. Mit denselben Eingaben und Einstellungen erzeugen CLI und Arbeitsumgebung denselben Bericht.

## Datenzeiger

`neverd scan binary --data-ptr` schreibt einen JSON-Bericht `neverd.data-ptr-scan` v1 auf die Standardausgabe oder nach `-o file`. Der native Loader wählt ISA, ABI, Zeigerbreite und Byte-Reihenfolge. PE/COFF und ELF verwenden `.data`, Mach-O `__data`.

- `code_references` zählt verschiedene Instruktionen mit einer wiederhergestellten Lese-, Schreib- oder Adressreferenz auf `.data`. Eine Instruktion, die dasselbe Objekt liest und schreibt, zählt einmal. `incomplete_functions` zählt besuchte Funktionen mit unvollständiger Dekodierung oder einer ungelifteten Instruktion; ihre wiederhergestellten Referenzen fließen weiterhin ein.
- `data_pointers` zählt dateigestützte Slots in `.data` in voller Breite, deren Relokation in einer lesbaren, nicht ausführbaren Datensektion aufgelöst wird. Verschiedene Slots können auf dasselbe Objekt zeigen, und das Entfernen von Relokationen kann diese Zahl senken, auch wenn die gespeicherten Bytes identisch bleiben.

Codereferenzen setzen eine wiederherstellbare Adresse in einer entdeckten Funktion voraus. Ladevorgänge über veränderliche Zeigertabellen, etwa GOT-basierte Zugriffe in MIPS- und PowerPC-PIC-Code, können die endgültige Adresse unbekannt lassen, und ein gestripptes Image kann Funktionsgrenzen verlieren. Lesen Sie `functions_scanned` zusammen mit den Zählern. Für MIPS, RISC-V und PowerPC prüfen Sie gelinkte ELF-Images.

Erfolg liefert 0. Eine fehlende Datensektion, eine abgebrochene Prüfung oder eine inkompatible Speichersicherheitsoption liefert 1. SDK-Aufrufer können `neverd_session_data_ptr_scan_json` oder in Python `Session.scan_data_pointers()` verwenden.

## Bericht lesen

Das Feld `schema` der obersten Ebene lautet `neverd.memory-safety-scan`, `schema_version` ist `1`. Der Bericht hält Image-Format und Architektur, ein aggregiertes Urteil, zwei Analysator-Zusammenfassungen und eine Liste gruppierter Befunde fest. Siehe das [JSON-Schema](../memory-safety-scan-v1.schema.json).

Jede Beobachtung unter `findings[].observations` nennt ihren `analyzer` und trägt das vollständige `finding` samt Symbolherkunft, Erreichbarkeit und Nachweisen. Gruppen identifizieren eine `property`, eine `location` im geladenen Image und den analysierten `scope`. Unterschiedliche Eigenschaften oder Geltungsbereiche an einer Instruktion bilden getrennte Gruppen.

| Analysator-Zustand | Bedeutung |
| --- | --- |
| `completed` | Der Analysator hat sein Inventar abgeschlossen. Einzelne Eigenschaften können weiterhin `UNKNOWN` sein. |
| `disabled` | Der Aufrufer hat den anderen Analysator gewählt. |
| `canceled` | Ein Abbruch-Checkpoint hat den Analysator angehalten. |
| `unsupported` | Die Eingabe oder das wiederhergestellte Lifting konnte die angeforderte Analyse nicht tragen. Die Zusammenfassung nennt den Grund. |
| `budget_exhausted` | Eine Lifting- oder Analysegrenze hat die Abdeckung verkürzt. |
| `failed` | Die Anfrage oder der Analysator ist fehlgeschlagen. Die Zusammenfassung enthält eine Diagnose. |

`coverage_complete` bedeutet, dass alle **ausgewählten** Analysatoren ihr Inventar innerhalb des Budgets abgeschlossen haben. `ok` bedeutet, dass mindestens ein Analysator seinen Durchlauf beendet oder vor dem Stopp Beobachtungen erzeugt hat. Jeder festgestellte `UNSAFE`-Befund ergibt den Exit-Code **2**, auch wenn ein anderer Analysator angehalten wurde. Ohne einen solchen Befund führen eine nicht abschließende Beobachtung oder ein unvollständiger ausgewählter Analysator zu `UNKNOWN` und Exit-Code **1**. Andernfalls lautet das Urteil `SAFE` im Rahmen der gewählten statischen Prüfungen, und der Exit-Code ist **0**. Argument-, Dateilade- und Ausgabefehler liefern ebenfalls **1**.

Erreicht Audit den Speicherdurchlauf, zählt `analyzers.audit.direct_read_initialization` die besuchten direkten Lesezugriffe, jeden in genau einer Zeile. Ein Wert ungleich null bei `outside_or_unresolved` bedeutet, dass Audit weder die Initialisierung des gesamten Lesezugriffs durch den vorangehenden Store noch einen lokalen Stack-Slot belegen konnte, etwa bei Speicher des Aufrufers oder einer nicht aufgelösten Adresse. Das kann zusammen mit `SAFE` und `coverage_complete: true` auftreten und lässt die Initialisierung dieser Bytes offen. Für laufzeitindizierte Lesezugriffe meldet `analyzers.audit.indexed_read_output`, ob die Bytes vor dem Lesen geschrieben wurden und ob sie die Ausgabe der Funktion erreichen.

## MIPS-, PowerPC- und RISC-V-ELF

Derselbe Befehl `neverd scan` liest Architektur, Byte-Reihenfolge und ABI aus dem ELF. CLI, Desktop-Worker und SDK teilen sich diese Auswahl.

| ELF-Ziel | Gelinkte Stack-Read-Kontrolle |
| --- | --- |
| MIPS32r2 o32 und MIPS64r2 n64, Big- und Little-Endian | `UNSAFE`: erkennt den nicht initialisierten Lesezugriff und seine Funktion. |
| MIPS64r2 n32, Big- und Little-Endian | `UNSAFE`: prüft zusätzlich die 32-Bit-Vorzeichenwort-Bedingung des 64-Bit-Stack-Registers. |
| MIPS III o32, Big- und Little-Endian | Ein Zugriff, der eine MMU-Übersetzung zur Laufzeit braucht, ergibt `UNKNOWN` mit `unresolved-memory-translation`. |
| PowerPC32 und PowerPC64 ELFv1/ELFv2, Big- und Little-Endian | `UNSAFE`: erkennt den nicht initialisierten Lesezugriff und seine Funktion. |
| RISC-V ILP32, LP64, ILP32D und LP64D, Little-Endian | `UNSAFE`: erkennt den nicht initialisierten Lesezugriff und seine Funktion. |

Um die gelinkten Kontrollen neu zu bauen, führen Sie `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld` mit Clang/LLD 22 und GNU PowerPC64 binutils 2.40 aus. GNU ld liefert die ELFv1-Funktionsdeskriptoren.

## Heap-Eigentum und Debug-Begleitdateien

Ein Aufruf von `malloc` kann seinen Zeiger auch in einer `void`-Funktion im ABI-Rückgaberegister hinterlassen. Eine passende Deklaration erlaubt es der Prüfung, dieses Leck von einer Funktion zu unterscheiden, die das Eigentum an ihren Aufrufer übergibt. Bei x64- und ARM64-PE prüft sie die PDB-Identität, den Codebeitrag der Prozedur und den CodeView-Rückgabetyp. Bei einer externen Mach-O-dSYM müssen Image und Begleitdatei in Architektur und Build-UUID übereinstimmen; eine Map allein liefert nur Namen. Bleibt der Rückgabevertrag ungelöst, meldet die Prüfung für dieses Muster `UNKNOWN`.

## Grenzen und Nachweise

Eine Prüfung nutzt ein geladenes Image, ein natives Lifting sowie einen Satz interprozeduraler Fakten und katalogaufgelöster Stellen. Jeder Analysator wendet seine üblichen Budgets für Pfade, Schritte, Schleifen, Aufruftiefe, Fixpunkt und Solver an, und die Prüfung akzeptiert Symbol-, Katalog- und Budgetoptionen. Strg+C in der CLI oder **Prüfung abbrechen** in der Arbeitsumgebung fordert einen kooperativen Stopp an; der laufende Durchlauf kann bis zum nächsten Checkpoint weiterlaufen, und Nachweise abgeschlossener Arbeit bleiben im Bericht. Der Desktop-Worker meldet einen Fehler, wenn eine Antwort seine Transportgrenze von 8 MiB überschreitet; schreiben Sie größere Berichte mit `neverd scan program -o scan.json`.

Die Prüfung braucht weder die Ausführung des Ziels noch eine Lean-Installation. Berichte der Version 1 enthalten nur statische Beobachtungen und stellen keine Beweiszertifikate aus; ungelöste Verpflichtungen behalten daher ihr Urteil `UNKNOWN`. Siehe [gemeinsame Nachweise und der M3-Pilot, #1675](https://github.com/NeverSight/NeverD/issues/1675).

## SDK

In C rufen Sie für die Standardwerte `neverd_session_scan_json(session, NULL)` auf. Um nur einen Analysator zu wählen, initialisieren Sie `neverd_scan_options` mit Nullen, setzen `struct_size` und geben in `analyzers` `NEVERD_SCAN_AUDIT` oder `NEVERD_SCAN_HUNT` an. Für Katalog- oder Budget-Überschreibungen übergeben Sie in `analysis` ein geliehenes `neverd_safety_options`. Der optionale `cancel`-Callback und sein `context` bleiben bis zur Rückkehr geliehen. Geben Sie das JSON mit `neverd_free_string` frei. In Python liefert `Session.scan(analyzer="both")` denselben Bericht als Mapping, einschließlich Teilergebnissen. Siehe [Analysegrenzen und Nachweisfelder](memory-safety.md).

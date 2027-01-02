**Sprachen**: [English](../mips.md) | [简体中文](../zh-CN/mips.md) | [繁體中文](../zh-TW/mips.md) | [日本語](../ja/mips.md) | [한국어](../ko/mips.md) | [Français](../fr/mips.md) | [Deutsch](mips.md) | [Español](../es/mips.md) | [Italiano](../it/mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← Dokumentationsindex](README.md)

# MIPS-Analyse

> Diese Seite fasst den [englischen Leitfaden](../mips.md) zusammen. Sie behält Umfang, Befehle und Unterstützungsgrenzen bei; revisionsweise Ausführungsnachweise, die Anzahl der Durchläufe und Receipts bleiben im englischen Leitfaden.

Der experimentelle MIPS-Analysepfad zielt auf gelinkte ELF-Programme mit klassischen MIPS32/o32- und MIPS64/n32- oder n64-Instruktionen in beiden Byte-Reihenfolgen. Die Profile decken ab:

- klassische Ganzzahl-Instruktionen der Releases 1, 2, 3 und 5, skalare Gleitkomma-Instruktionen mit FR=0/FR=1 sowie Paired-Single-Instruktionen mit FR=1;
- Ganzzahl- und Gleitkomma-Instruktionen (FR=1) der Release 6, klassisch und als microMIPS;
- microMIPS-Profile vor R6: skalares Gleitkomma/Paired-Single und Ganzzahl;
- MIPS16e32 und MIPS16e2 sowie MSA in Release 5/o32 und n64;
- klassisches MIPS IV/V n32/n64, das den implementierten Ganzzahl- und Gleitkomma-Ausschnitt mit versionsspezifischen Instruktionsprüfungen zulässt.

Das gewählte ELF-Profil legt Registerbreite, Byte-Reihenfolge, Stack-Layout und das LLVM-Target-Triple fest. MIPS64 und AArch64 sind unterschiedliche Befehlssätze.

DWARF-2/3-Bitfeld-Layouts verwenden bei der Umrechnung von Offsets innerhalb einer Speichereinheit die Byte-Reihenfolge des Ziels. Bei ungelinkten n32-ELF-Objekten lesen der LLVM-Quell-Build und das r8-SDK die Offsets der Debug-Strings aus expliziten Relokations-Addends. Mit r7 muss das Objekt zuerst gelinkt werden.

## Native LLVM-Ausgabe

`neverd_lift_to_obj` übergibt das geladene ELF-Profil an das Mips-Backend des NeverSight-LLVM. `neverd_roundtrip_obj` liefert ein verschiebbares ELF-Objekt zurück, und seine Funktionsliste meldet definierte Funktionssymbole mit ihren ELF-Größen. Verwenden Sie den Ziel-Linker, um die Sections zu platzieren und Relokationen aufzulösen.

| Eingabe-ABI | Register und Zeiger | Native Ausgabe |
| --- | --- | --- |
| o32 | 32-Bit-Zeiger und vier Argumentwörter, auch bei MIPS III mit 64-Bit-GPRs | ELF32, beide Byte-Reihenfolgen |
| n32 | 64-Bit-GPRs mit 32-Bit-Zeigern | ELF32 mit `EF_MIPS_ABI2`, beide Byte-Reihenfolgen |
| n64 | 64-Bit-GPRs und -Zeiger | ELF64, beide Byte-Reihenfolgen |

Bei skalarem klassischem MIPS32 und MIPS64 kennzeichnet der ELF-Header Release 1. Sowohl bei klassischem MIPS als auch bei microMIPS teilen sich die Releases 3 und 5 die Header-Flags der Release 2 und beziehen ihre ISA-Revision aus `.MIPS.abiflags`. Ein skalarer microMIPS-Eintrag trägt das microMIPS-ASE-Bit; ohne diesen Eintrag lässt der Loader die Teilmenge der Release 2 zu. MIPS32 Release 1/o32 lässt außerdem MIPS16e mit Legacy-NaNs zu, und ELF-Header und jeder ABI-Eintrag müssen bei der MIPS16-Fähigkeit übereinstimmen. Release 1 verwendet bei Disassemblierung und Lifting eigene Instruktionskodierungen: Die später EHB zugewiesene Kodierung wirkt als SSNOP, und ROTR erfordert Release 2 oder eine separat gekennzeichnete SmartMIPS-Erweiterung.

Das Backend wählt die historische ISA bzw. Release, die Gleitkomma-ABI und die positionsunabhängige Adressierung anhand der Eingabe. Funktionsattribute können die klassische, die MIPS16- oder die microMIPS-Kodierung wählen; eine Überschreibung auf Funktionsebene, die die Eingabe-ISA oder die Aufrufkonvention ändert, erzeugt eine Diagnose. Symbole komprimierter Funktionen tragen ihren Instruktionsmodus, damit ein nativer Linker aufrufbare Zeiger bilden kann. Aufrufe der Release 6 verwenden beim Wechsel zwischen klassischen und microMIPS-Funktionen eine getaggte Adresse, und wenn der Modus eines Callee erst beim Linken aufgelöst wird, liefert LLD den Thunk für den Moduswechsel.

Der NeverSight-LLVM-Fork wird als nummerierte SDK-Revisionen ausgeliefert, und die gewählte Revision begrenzt, was die native Ausgabe leisten kann:

| SDK | Zusätzliche native Ausgabe |
| --- | --- |
| r7 | Nur klassische Profile mit qualifizierter ABI |
| r8 | MIPS III/o32, MIPS V, MIPS16 und microMIPS o32 sowie Ausgabe mit fester Adresse |
| r9 | Skalare microMIPS64-Funktionskörper für die Releases 2, 3 und 5 in beiden Byte-Reihenfolgen; n32 behält ELF32-Zeiger, n64 behält ELF64-Zeiger |
| r10 | Skalare microMIPS64-Release-6-Ausgabe als Objekt und mit fester Adresse für diese ABIs und Byte-Reihenfolgen |
| r11–r13 | Registerreihenfolge von `ALIGN` bei microMIPS R6, `jrc16 $ra` kodiert als `0x47e3` und `bc` für lokale unbedingte Branches (ein älteres SDK meldet bei der Codegenerierung für microMIPS R6 eine Diagnose); direkte Aufrufe zwischen klassischem MIPS und MIPS16 mit beibehaltenem ISA-Tag auf Funktionszeigern; MIPS16-PIC-Aufrufe, Hard-Float-Adapter, Small-Data- und statische TLS-Zugriffe |
| r14–r19 | Erweiterte MIPS16-Branches mit von LLD aufgelöstem `R_MIPS16_PC16_S1`; MIPS16-Loads aus dem Konstantenpool; von `-save-temps=obj` geschriebener MIPS16-Text; gespeicherte positionsunabhängige C-Assembly für MIPS16 und microMIPS R6; verzögerte Alias-Instruktionen für Nullvergleiche und Branch-Makros, die bei microMIPS R6 abgelehnt werden |
| r20–r23 | Call-Site-Bereiche für Exceptions und Landing Pads für MIPS16 und microMIPS; DWARF-Suche nach der Rücksprungadresse, die das ISA-Bit erhält; schmale Loads und Wortübertragungen von 64-Bit-Gleitkommaregistern für microMIPS; der ELF-Reader übernimmt die Breite der Gleitkommaregister aus den MIPS-ABI-Flags |
| r24 | Übernimmt die Korrektur der x86-Codegenerierung für Partial-Loads und die Korrektur des Timeouts für Windows-Kindprozesse; die MIPS-Zielquellen sind identisch mit r23 |
| r25 | n32-Bitcode wird unter Linux und Bare Metal als ELF32 gelinkt; GP64-o32-Doppelwort-Rückgaben; ISA- und Gleitkomma-ABI-Flags werden über Archivmitglieder hinweg kombiniert (nativ, Full LTO und ThinLTO); Gleitkomma-Adapter für Aufrufe zwischen klassischen und MIPS16-Funktionen im o32-Linker |
| r26 | Assembler und LLD unterstützen TLS-Relokationen der Modelle General Dynamic und Local Dynamic für MIPS16-o32-Shared-Libraries in beiden Byte-Reihenfolgen. |

Der Fork gibt außerdem Code und Daten mit fester Adresse über `addPassesToEmitBinaryRewrite` aus. Er meldet Funktionsbereiche an ihren physischen Byte-Adressen und taggt Zeiger auf komprimierte Funktionen. Die nativen Prüfungen decken n64-Adressen oberhalb von 4 GiB ab. Direkte Aufrufe prüfen die Ausrichtung und die durch PC+4 gewählte Sprungregion, einschließlich Moduswechseln. Die Ausgabe mit fester Adresse meldet Sprünge, die ein Veneer benötigen, und Referenzen, die einen vom Linker verwalteten GOT-, GP- oder TLS-Zustand erfordern. Für eine ausführbare Datei, die aus verfügbaren verschiebbaren Objekten gebaut wurde, löst `neverd patch --relink` das Programm mit LLD erneut auf. Siehe [erneutes Linken](#relinking-a-mips-elf-executable).

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### Eine MIPS-ELF-Executable oder Shared Library erneut linken

`neverd patch --relink` nimmt eine gelinkte ausführbare Datei oder Shared Library, die ursprünglichen MIPS-Objekte und -Bibliotheken in Link-Reihenfolge, ein neu gebautes Objekt und das ursprüngliche LLD-Skript entgegen. Zuerst reproduziert es die Eingabe-ELF-Datei Byte für Byte. Dann setzt es das neu gebaute Objekt an dieselbe Position und linkt das vollständige Programm. Das ursprüngliche und das neu gebaute Objekt müssen jeweils die benannte globale Funktion mit einer ELF-Symbolgröße ungleich null definieren; behalten Sie daher die Symboltabelle in der gelinkten ELF-Datei. Die Ausgabe erbt die Berechtigungen der geöffneten Eingabe-ELF-Datei.

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **Manifest.** Pfade sind relativ zum Manifest. Geben Sie in sich geschlossene Linker-Skripte an. Hat der ursprüngliche Link `--emit-relocs` von LLD verwendet, setzen Sie `"emitRelocs": true`, damit beide Links die statischen Relokationseinträge behalten. Wurde `--gc-sections` verwendet, setzen Sie `"gcSections": true`; beide Links verwerfen dann nicht referenzierte Eingabe-Sections und beachten `KEEP()` im jeweiligen Layout. Beide Optionen sind standardmäßig `false` und lassen sich kombinieren. Schreiben Sie dateispezifische Selektoren mit demselben relativen Pfad wie das Objektargument, zum Beispiel `"../objects/unit.o"(.text.calc)`; ein Selektor wie `*(.text.calc)` trifft diese Section in jedem Objekt.
- **Modus `section`.** `sectionLayout` muss die Funktion in der benannten ausführbaren Ausgabe-Section in einem Bereich platzieren, der sich nicht mit ihrem ursprünglichen Bereich überschneidet. Die Funktion darf wachsen, und LLD löst die Aufrufer auf.
- **Modus `inplace`.** Das ursprüngliche Layout wird wiederverwendet; `sectionLayout` und `section` sind optional. Die Funktion muss an derselben virtuellen Adresse und demselben Datei-Offset in ihren ursprünglichen Bereich passen. Der Programmeinstieg, die Load-Segmente und alle geladenen Bytes außerhalb dieses Bereichs müssen mit dem Original übereinstimmen.
- **Veröffentlichung.** Beide Modi prüfen die Ziel-ABI und veröffentlichen die ausführbare Datei atomar. Die Einstiegsadresse jeder ELF-Datei muss auf dateigestützte Bytes in einem `PT_LOAD`-Segment mit `PF_X` zeigen, und Bit null wählt den ISA-Modus des Einstiegs.
- **Ursprünglicher Link.** Linken Sie das Original mit demselben LLD-Treiber, derselben Objektreihenfolge und demselben Layout, zum Beispiel `ld.lld -static -T base.ld -o app start.o calc.o`. Für eine statische positionsunabhängige ausführbare Datei (PIE) verwenden Sie `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`; NeverD erkennt eine `ET_DYN`-Executable mit `DF_1_PIE`, ohne Interpreter und ohne Shared-Library-Abhängigkeiten, und das Manifest ist dasselbe wie bei einer Executable mit fester Adresse. In einer PIE behält `inplace` die Adresse der Funktion relativ zur Image-Basis bei.
- **Dynamische Programme und Shared Libraries.** Führen Sie bei einer dynamisch gelinkten ausführbaren Datei die ursprünglichen MIPS-Shared-Libraries in `objects` an ihren Link-Positionen auf; die ursprüngliche ELF-Datei liefert Interpreterpfad, Modus (feste Adresse oder PIE), Laufzeit-Suchpfad sowie die Flags für sofortiges Binden und für Origin. Setzen Sie für eine Shared Library `"shared": true` und liefern Sie ihr ursprüngliches Link-Layout, die geordneten Link-Eingaben und das neu gebaute Funktionsobjekt. LLD reproduziert die Bibliothek mit `-shared` und ihrem aufgezeichneten SONAME, und NeverD vergleicht die öffentlichen dynamischen Symbole, ihre Versionen, Bindungen und Datengrößen sowie die Versionsdefinitionen und ihre Eltern.
- **Archive und LTO.** Führen Sie jede gewöhnliche statische Bibliothek in `objects` an ihrer ursprünglichen Position auf, zum Beispiel `["crt.o", "app.o", "calc.o", "libc.a"]`. Beide LLD-Aufrufe verwenden dasselbe Archiv und wählen seine Mitglieder nach Bedarf aus. Thin-Archive verweisen auf externe Mitglieder; geben Sie daher beim ursprünglichen Link ein reguläres Archiv an. Ein reguläres Archiv kann native MIPS-Objekte, Clang-Full-LTO-Bitcode und ThinLTO-Bitcode gemeinsam enthalten. Verwendet die gewählte Funktion selbst Full LTO oder ThinLTO, führen Sie beim ursprünglichen Build das `ld.lld -r -o calc.o calc.bc` des Forks aus, behalten Sie dieses verschiebbare ELF-Objekt und erzeugen Sie den Ersatz auf dieselbe Weise. Der Linker prüft die Gleitkomma-Aufrufkonvention jedes gewählten Archivmitglieds; sind sich ein Hard-Float-Aufrufer und ein Soft-Float-Callee nicht einig, wie ein `double` übergeben wird, behalten beide Modi die vorherige Ausgabe bei und melden den ABI-Konflikt.
- **LLD aktualisieren.** Übergeben Sie `--original-linker-path=/path/to/old/ld.lld` zusätzlich zu `--linker-path=/path/to/new/ld.lld`. Der erste Treiber muss die gesamte ursprüngliche Datei reproduzieren, einschließlich der in `.comment` aufgezeichneten Linker-Version; der zweite muss eine frische ELF-Datei erzeugen. Beendet er sich erfolgreich, ohne eine zu schreiben, melden beide Modi einen Fehler und behalten jede vorherige Ausgabe bei. Standardmäßig verwenden beide Links `--linker-path`, dessen Standardwert `ld.lld` ist. Relative Linker-Pfade und relative `PATH`-Einträge werden von dem Verzeichnis aus aufgelöst, in dem Sie NeverD aufrufen.
- **Linux-Seitengröße.** Setzen Sie `"linuxPageSize": 65536`, um ein 64-KiB-Seitenlayout zu verlangen; das optionale Feld akzeptiert 4096, 8192, 16384, 32768 und 65536. Beide Modi prüfen die ursprüngliche und die neu gebaute ELF-Datei vor der Veröffentlichung: Die gesamte Program-Header-Tabelle muss in eine Zielseite passen, dateigestützte Mappings müssen kongruente Datei- und virtuelle Offsets haben, und belegte Ladeseiten müssen aufsteigend und überschneidungsfrei sein, einschließlich nullgefüllter Enden. Ein widersprüchliches Layout meldet die Zielseitengröße und die Segmentadresse. Die Seitengröße des Kernels am Einsatzort lesen Sie mit `getconf PAGESIZE` oder `getauxval(AT_PAGESZ)` aus.
- **Platz für `.comment`.** Ein kürzerer LLD-Producer-String kann `.comment` verkleinern und die Section-Tabelle verschieben; enthält das erste Ladesegment den ELF-Header, ändert das `e_shoff`, selbst wenn die Funktion der einzige geänderte Code ist. Für ein `inplace`-Update liefert die Link-Map des ursprünglichen Links Position und Größe, die für `.comment` zu reservieren sind. Dieses o32-Layout reserviert die ursprünglichen 267 Byte der Section nach `.mdebug.abi32`:

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

Der ursprüngliche Linker muss mit diesem Layout weiterhin die gesamte Eingabe-ELF-Datei reproduzieren. Der neue Linker behält seinen eigenen Producer-String, und ein längerer String kann die Section-Tabelle dennoch verschieben und die `inplace`-Prüfung scheitern lassen.

Die Qualifikationsmatrix führt jede Zeile in beiden Byte-Reihenfolgen mit dem ursprünglichen Programm und beiden Modi aus. Ihre Einstiegspunkt-Fixtures verwenden `_start` als globalen Alias der Funktion, die für das erneute Linken gewählt wurde: Der Loader startet bei dieser Funktion für alle drei ABIs im klassischen und im microMIPS-Modus und für o32 im MIPS16-Modus. Die release-basierten o32-Zeilen laufen auf den ISA-Profilen MIPS32 und MIPS64; der Fork markiert eine MIPS64/o32-Executable mit `EF_MIPS_32BITMODE`, ELF32 und der o32-ABI, und `neverd identify` meldet das ELF-Profil.

| Befehlssatz | ABIs | Einstiegspunkte |
| --- | --- | --- |
| MIPS I, II | o32 | Klassisch |
| MIPS III, IV, V | o32, n32, n64 | Klassisch |
| MIPS32/64 R1, R2, R3, R5, R6 | o32, n32, n64 | Klassisch |
| microMIPS R2, R3, R5, R6 | o32, n32, n64 | Klassisch und getaggtes microMIPS |
| MIPS16 R2 | o32 | Klassisch und getaggtes MIPS16 |

Diese Zeilen qualifizieren das statische erneute Linken. Das Instruktions-Lifting für MIPS64/o32 unterstützt derzeit das klassische historische MIPS III.

Um die Werkzeuge aus dem gepinnten Fork-Checkout von NeverD zu bauen, führen Sie Folgendes aus:

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

Verwenden Sie `build-mips-tools/bin/ld.lld` als Linker und übergeben Sie `--clang build-mips-tools/bin/clang`, um die Fälle zur C-Aufrufkonvention einzubeziehen. Mit `python3 scripts/check_mips_elf_relink.py qualify --help` erhalten Sie alle Werkzeugpfade; führen Sie danach `python3 scripts/check_mips_elf_relink.py execute --root products` unter Linux mit QEMU im User-Mode und pyelftools aus.

## Implementierungsgrenzen

- ELF-Identifikation und -Laden teilen sich die Prüfungen von Klasse, ISA, ABI und Kodierung. Section-lose dynamische Tabellen, globale MIPS-GOT-Suffixe und Standard-PLT-Veneers behalten die Symbolidentitäten, und Datenzeiger sowie DWARF-Frame-Einträge verwenden die Byte-Reihenfolge des Ziels. Laufzeit-Relokationstabellen werden aus `PT_DYNAMIC` gelesen, auch wenn eine Section-Tabelle vorhanden ist. Nicht implementierte Relokationen (einschließlich der REL32/32/64-Laufzeitkorrekturen) und importierte Daten-/TLS-GOT-Bindungen schlagen explizit fehl.
- Bei nicht-PIC-Executables mit fester Adresse liefert ein globaler Register-Info-Eintrag in `.reginfo` oder `.MIPS.options` das gewöhnliche `$gp` beim Funktionseintritt; n32 erweitert den ELF32-Wert vorzeichenerweitert in sein 64-Bit-GPR. In gelinktem o32-, n32- und n64-PIC- und -CPIC-Code kann der gewöhnliche Einstieg GP aus dem eingehenden `$t9` und einer Linker-Verschiebung herstellen, und jeder eingehende Pfad, einschließlich Schleifen-Rückkanten, muss denselben Wert herstellen.
- Bei n32 verwendet ein Load oder Store über ein vorzeichenerweitertes ELF32-Symbol die 32-Bit-Adresse dieses Symbols, wenn das Programm erneut gelinkt wird; andere Verwendungen des Registers behalten alle 64 Bit.
- Die klassische Disassemblierung konsumiert vier Byte. Ein verzögerter Transfer und sein Slot bilden eine semantische Ausführungseinheit von acht Byte: Der Branch liest seine Bedingung und sein indirektes Ziel vor dem Slot, schreibt seinen Link vor dem Slot und transferiert nach ihm. Branch-Likely-Instruktionen annullieren den Slot auf dem Falsch-Pfad, und ein Einstieg direkt in einen Slot dekodiert diese Instruktion unabhängig.
- Ganzzahl-Arithmetik, Shifts/Rotationen, Vergleiche, bedingte Moves, HI/LO-Multiplikation und ausgerichtete Ganzzahl-Loads/-Stores haben explizite Lifter-Regeln. MIPS64-Wortergebnisse werden vorzeichenerweitert, wo die ISA es verlangt. Schreibzugriffe auf `$zero` verwerfen das Ergebnis, ohne erforderliche Speichereffekte zu verwerfen.
- `LWL`/`LWR` und die MIPS64-Instruktionen `LDL`/`LDR` behalten die exakte Byte-Spanne jeder Instruktion bei und fassen ein Paar nie zu einem breiteren spekulativen Lesezugriff zusammen. `SWL`/`SWR` teilen sich einen Teilspeicher-Vertrag über klassische, microMIPS- und MIPS16e2-Kodierungen hinweg, und klassisches MIPS64 vor R6 sowie microMIPS64 liften auch `SDL`/`SDR`.
- o32 verwendet `$a0`–`$a3`, einen 16 Byte großen Argumentbereich des Aufrufers und ausgerichtete Registerpaare für 64-Bit-Ganzzahlen. n32 und n64 verwenden die Register 4–11 und Argument-Slots von acht Byte. n32 wählt ELF32 mit ABI2 und eine 64-Bit-ISA: Seine Zeiger und das C-`long` belegen vier Byte, seine allgemeinen Register und der gesicherte Link acht. Eine vollständige typisierte ABI-Rekonstruktion wird nicht beansprucht.
- Die Wort-Instruktionen `DIV`/`DIVU` definieren HI/LO gemeinsam. Ein Divisor null macht beide LowIR-Ergebnisse unbekannt, ohne eine arithmetische Exception zu erfinden oder den Wert einer bestimmten CPU zu übernehmen. Der generierte Quellcode hat eine ausdrücklich engere Domäne: **Jede erhaltene Division, die ausgeführt wird, erfordert einen Divisor ungleich null**. Seine Laufzeit-Domänenprüfung ist keine MIPS-Exception.
- Die Abdeckung bleibt lückenhaft bei den historischen MIPS-I–III-Profilen, bei Gleitkomma-Formen außerhalb der qualifizierten Ausschnitte, bei Trapping-Arithmetik und bei MSA-/DSP-Formen außerhalb der folgenden Ausschnitte. Nicht unterstützte Instruktionen, fehlende Slots und Transfers in einem Delay-Slot erzeugen Fehler statt Ersatz-NOPs. Allgemeine Aggregat-ABI-Klassifikation im Quellcode, beliebige PIC-/gp-Wiederherstellung, Zielauswahl bei Roheingaben und natives Code-Rewriting werden nicht beansprucht. Unicorn ist eine Testreferenz, kein MIPS-Gastausführungs-Backend von NeverD.

## DSP-Zustand und gepackte Arithmetik im klassischen MIPS32

Der DSP-Ausschnitt lässt klassische MIPS32r2/o32-ELF-Dateien in beiden Byte-Reihenfolgen zu, wenn `.MIPS.abiflags` die DSP-ASE deklariert; DSPR2 wird zugelassen, wenn die ABI-Flags das Bit 0x2 enthalten, allein oder zusammen mit dem DSP-Bit. Er umfasst `RDDSP`, `WRDSP`, gepackte Arithmetik mit `ADDU.QB`, `ADDQ.PH` und `SUBQ.PH` samt ihren sättigenden Formen, gepackte Shifts, Präzisionskonvertierungen, Replikation, indizierte Loads, Akkumulator-Operationen, `CMP.PH` und `BPOSGE32` sowie die 46 Instruktionen der Revision zwei. Zustandseffekte auf DSPControl, etwa Sticky-Overflow und Bedingungsbits, bleiben bei einem `$zero`-Ziel erhalten. Die Wiederverwendung des Decoders stützt sich auf die Feature-Nachweise des aktuellen Images: Erkennt Capstone eine Kodierung ohne diese Nachweise, berechtigt das nicht zu ihrem Lifting. DSP64, komprimiertes DSP/MSA und der DSP-Compact-Branch `BPOSGE32C` der Release 6 haben eigene ISA- und ABI-Anforderungen.

## Grenzen von microMIPS-Instruktionen und -Quellcode

Der Loader akzeptiert gelinkte microMIPS-r2- und -r6-ELF-Dateien für o32, n32 und n64 in beiden Byte-Reihenfolgen und gleicht den ELF-Header mit jedem verfügbaren `.MIPS.abiflags`-Nachweis ab. `st_other` liefert die Kodierung jeder definierten Funktion, und ein gerades `st_value` kann eine microMIPS-Funktion benennen. Einstiegs-Tags, Symbolbereiche und eingehende Kontrollfluss-Modi müssen übereinstimmen. Gemischte Images behalten den lokalen Modusnachweis durch Discovery, CFG-Aufbau und SDK-Instruktionsfluss-Anfragen; ein unbekanntes Ziel wird nie stillschweigend als klassischer Code behandelt. Der skalare Decoder bildet explizite microMIPS-Kodierungen auf die bestehenden semantischen Ganzzahl-Formen ab, und microMIPS-Gleitkomma-Kodierungen vor R6 teilen sich den klassischen semantischen COP1-Owner. Physische Instruktionen belegen zwei oder vier Byte, und Link-Werte behalten das Modus-Tag des Aufrufers. Beide Quellcode-Routen behalten die expliziten Funktionsattribute, die die microMIPS- und MIPS16-Kodierung wählen oder ausschließen, und eine Rückkehr auf Quellcode-Ebene muss die erfasste eingehende RA einschließlich ihres Modus-Bits belegen. Die Quellcode-Tests zielen auf begrenzte Ganzzahl- und Gleitkomma-Leaf-Funktionen, Speichereffekte, o32-Stack-Argumente und die Erfassung von Branch und Slot. Die vollständige microMIPS-ISA-Abdeckung bleibt separate Arbeit.

## Ganzzahl- und Kontroll-Teilmenge von MIPS16e32

Gelinkte MIPS32-R1- und -R2-o32-ELF-Dateien können MIPS16 im Header und, falls vorhanden, in `.MIPS.abiflags` deklarieren. Funktionssymbole verwenden `STO_MIPS_MIPS16`, und das damit überlappende microMIPS-Bit ändert die ISA-Familie nicht. Widersprüchliche Flags, Symbole, Einstiegs-Tags oder Modusbereiche sind Fehler, und MIPS16 und microMIPS können in einem zugelassenen Image nicht koexistieren. Der skalare Satz umfasst `LI`, `ADDIU`, `ADJSP`, `CMPI`, die logischen und Vergleichsformen, Shifts, `MULT`/`MULTU`, `MFHI`/`MFLO`, `MOVE`, gewöhnliche und SP-relative Speicherzugriffe sowie `SAVE`/`RESTORE`. `EXTEND` und sein Suffix bilden eine einzige Vier-Byte-Instruktion. `B`, `BEQZ`/`BNEZ`, `BTEQZ`/`BTNEZ`, `JRC` und `JALRC` haben keinen Delay-Slot, und `JR`/`JALR` verlangen einen Slot aus einer Zwei-Byte-Instruktion, die weder erweitert noch eine Kontrollinstruktion ist. HighC und LLVMC behalten die Attribute `mips16,nomicromips` bei.

MIPS16e2 r2/o32 verlangt in einem expliziten ABI-Flags-Eintrag sowohl MIPS16 (0x400) als auch MIPS16e2 (0x4000). Seine zugelassenen Vier-Byte-`EXTEND`-Formen sind GP-basiertes `ADDIU`, `ANDI`/`ORI`/`XORI`/`LUI`, GP-relative Loads und Stores, `LWL`/`LWR`/`SWL`/`SWR`, `EXT`/`INS` und die bedingten Moves. Das gepinnte Unicorn ist älter als e2 und daher **kein** Orakel für das ursprüngliche e2: Kodierungen werden gegen literale GNU-Bytes und unabhängige LowIR-Erwartungen geprüft, und Hardware oder eine unabhängige Ausführung des ursprünglichen e2 steht weiterhin nicht zur Verfügung. Der Systemausschnitt (`LL`/`SC`, `RDHWR`, `DI`/`EI`, `MFC0`/`MTC0`, `PAUSE`, `CACHE`/`PREF`) ist auf LowIR-Ebene gegen ein explizites Maschinenmodell qualifiziert, das mit `NdOpEmulator::setMIPSReservationModel`, `MIPSSystemContext`, `MIPSCP0Platform` und `MIPSCachePlatform` gebunden wird. HighC, LLVM und LLVMC verweigern das native Lowering dieses zustandsbehafteten Ausschnitts ausdrücklich.

## MSA-Vektoren und Steuerregister im klassischen MIPS32

Das o32-MSA-Profil verlangt eine klassische oder microMIPS32-Release-5-ELF-Datei in beiden Byte-Reihenfolgen, deren `.MIPS.abiflags` ausdrücklich MSA, 128-Bit-CPR1-Register und das FP64-ABI-Tag 6 deklarieren. Andere Revisionen und DSP/MSA-Kombinationen werden abgelehnt. Das Ganzzahl-Profil umfasst die in `MIPSMSA.def` beschriebenen Formen für Vektorarithmetik, Vergleich, Shift, Bitmanipulation, Permutation sowie `LD`/`ST` und dazu die Gleitkomma-Formen aus `MIPSMSAFloat.def`. LowIR akzeptiert alle 32 W-Register, doch die Quellcode-Qualifikation ist enger: Jede Vektoreingabe muss auf jedem eingehenden Leaf-Pfad initialisiert sein, und ohne Image werden alle Schreibzugriffe auf `W20`..`W31` abgelehnt. Das n64-Profil erhält `F24` bis `F31`. Die allgemeine Vektor-ABI und die Wiederherstellung gesicherter Register bleiben künftige Arbeit.

## Klassische Release-6-Instruktionen

Gelinkte MIPS32r6/o32- und MIPS64r6/n64-ELF-Dateien wählen einen revisionsspezifischen Ganzzahl-Decoder. Er umfasst Drei-Register-Multiplikation, Multiplikation mit hohem Anteil, Division und Modulo, bedingte Auswahl, Count-Leading-Operationen, Bit-/Byte-Ausrichtung, skalierte Arithmetik und Arithmetik mit oberem Immediate, PC-relative Adresserzeugung und Loads sowie kompakte bedingte, unbedingte und indirekte Transfers. Ein Divisor null liefert ein explizit unvorhersagbares Ergebnis. Kompakte Links sichern PC+4, verwenden die physische Immediate-Skalierung und verbrauchen keinen Delay-Slot. Ein Kontrolltransfer im verbotenen Slot eines bedingten kompakten Branches löst beim Durchfallen einen Fault aus; das Lifting eines bedingten kompakten Branches erfordert daher die Bytes der folgenden Instruktion. Release 6 liftet außerdem `LL`/`SC`, `LLD`/`SCD`, `LLWP`/`SCWP` und `LLDP`/`SCDP`. Entfernte HI/LO- und Branch-Likely-Kodierungen können den Release-2-Lifter über dieses Profil nicht verwenden. Die Quellcode-Generierung lehnt derzeit aktive Reservierungs- und Board-Zustandseffekte ab, und allgemeine privilegierte Ausführung sowie optionale Release-6-ASEs erfordern zusätzliche Abdeckung.

## Quellcode-Qualifikation für gewöhnlichen Speicher

LowIR erhält gewöhnliche Load-/Store-Prüfungen und die Fault-Reihenfolge, einschließlich toter Load-Ergebnisse und Loads in Delay-Slots. Die HighC-/LLVM-/LLVMC-Äquivalenz für gewöhnliche RAM-Zugriffe ist nur qualifiziert, wenn jeder ursprüngliche Zugriff gültig ist, innerhalb zugänglichen Speichers liegt und so ausgerichtet ist, wie es das Ziel verlangt. Das schließt weder MMIO noch die Zustellung architektonischer Speicher-Faults ein. Gewöhnliche C-Dereferenzierungen und die bestehende Dead-Code-Elimination von MedIR und Compiler können einen ungenutzten Load entfernen: Ein `LBU v0,0(a0); LI v0,1; JRC ra` auf nicht abgebildetem Speicher löst im Original und in LowIR einen Fault aus, während der generierte C-Code 1 zurückgeben kann. Dieselbe Einschränkung gilt für klassisches MIPS. Das ist eine offene Einschränkung des Quellcode-Effektvertrags und kein bestandener Fault-Äquivalenzfall; die expliziten Merge-Load-Intrinsics haben ihren eigenen, gesondert getesteten Effektvertrag.

## Tests

Die Fixtures in `unittests/lift/mips` enthalten keine Hersteller-Firmware. Die ELF-Tests konstruieren Bytes unabhängig vom Loader, die Ganzzahl-Semantik hat mathematische Erwartungen und eine gepinnte Unicorn-Differenzreferenz, und die Kontrolltests decken die Operandenerfassung vor dem Slot, sichtbare Links, Annullierung und unabhängig betretene Slots ab.

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

Der zusätzliche Runner `unittests/lift/mips/roundtrip.py` kompiliert generiertes HighC und LLVMC für ihre ursprünglichen Ziele und vergleicht Rückgabewerte und Speichereffekte mit den Assembler-Originalen im gepinnten Unicorn. Verwenden Sie `roundtrip.py --encoding micro` für die microMIPS-Assembler-Leaves in beiden Byte-Reihenfolgen und mit beiden C-Backends. Zur Einrichtung siehe den [Testleitfaden](testing.md). Ein registrierter Test ist keine Behauptung, dass er auf jedem Host bestanden wurde.

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS` vergleicht die physische Performance von Capstone und Decoder für microMIPS; die Profile `mips16` und `mips16el` tun dasselbe für MIPS16.

## Workflow für TP-Link-Firmware

Beginnen Sie mit dem tatsächlich extrahierten ELF-Profil, statt anzunehmen, ein Gerät sei MIPS64. Die für diese Arbeit gewählte offizielle Archer-C7-V5-US-Firmware enthält 387 untergeordnete ELF-Dateien, alle ELF32 Big-Endian-MIPS. Davon deklarieren 385 MIPS32r2/o32; zwei historische MIPS-I-Objekte bleiben außerhalb des ursprünglichen Profils.

Das Entpacken der Firmware geht der NeverD-Instruktionsanalyse voraus. Dieses Image legt direkt ein XZ-komprimiertes SquashFS-Dateisystem offen, daher ist tpbreak nicht nötig. Bei unterstützten verschlüsselten Formaten kann [tpbreak](https://afflicted.sh/blog/posts/tpbreak.html) helfen, den Inhalt zu erhalten; es liefert weder MIPS-Instruktionssemantik noch belegt es, dass veränderte Firmware signiert werden kann.

Siehe [den Archer-C7-Analyse-Receipt](../firmware/archer-c7-v5.md) für die offizielle Quelle, die Hashes, die Extraktionsgrenze und das gewählte Analyseziel. Firmware-Container und -Mapping werden separat unter [#1727](https://github.com/NeverSight/NeverD/issues/1727) verfolgt; die ISA-Arbeit gehört zu [#97](https://github.com/NeverSight/NeverD/issues/97).

## Historische ISAs und skalare FPU

### Historisches MIPS-I–III-Scheduling

Gelinkte klassische MIPS-I/II-o32- sowie MIPS-III-o32/n32/n64-ELF-Profile werden in beiden Byte-Reihenfolgen zugelassen. Der gemeinsame Katalog physischer Wörter lehnt Instruktionen ab, die in späteren ISAs eingeführt wurden, ebenso Release-only-Aliase und widersprüchliche ABI-Nachweise. Die Gleitkomma-Profile von MIPS I/II verlangen gepaarte 32-Bit-FPRs, und MIPS III o32 ELF32 verwendet 64-Bit-GPRs mit Zeigern und Argumentwörtern von vier Byte. Jede zugelassene Instruktion trägt in LowIR und MedIR geordnete Begin-/Retire-Operationen: Ein Branch und sein ausgeführter Delay-Slot werden getrennt retired, und der annullierte Slot eines Branch-Likely lässt den Schedule nicht altern. Die Ausführung erfordert einen vom Aufrufer gebundenen `MIPSSystemContext::Historical`-Snapshot, der über Basic Blocks, Aufrufe und verschiedene Emulator-Instanzen hinweg fortgeführt werden kann. Der Schedule prüft die Load-Delays von MIPS I, die Abhängigkeiten von Coprozessor-Moves und Bedingungen bei I–III, FR=0-Registerpaare und die Zwei-Instruktionen-Einschränkung zwischen Lesen und Schreiben von HI/LO. Ungebundene Ausführung verweigert diese geordneten Operationen.

### Historisches MIPS IV und V

Gelinkte klassische n32/n64-ELF-Dateien können MIPS IV oder MIPS V in beiden Byte-Reihenfolgen wählen. `e_flags` und `.MIPS.abiflags` müssen sich über die historische Architekturstufe einig sein, die von der MIPS32/MIPS64-Release-Nummer getrennt ist. Historische Profile lehnen moderne ASE-Deklarationen, den komprimierten Modus und NaN2008-Nachweise ab. IV lässt den implementierten Ganzzahl- und skalaren COP1/COP1X-Ausschnitt zu; V außerdem Paired-Single sowie `LUXC1`/`SUXC1`. Release-only-Formen wie `ROTR`, `EXT` und `MFHC1` können nicht über einen Capstone-Alias hineingelangen. Die Gleitkomma-Ausführung nutzt den bestehenden Berechnungsvertrag vor R6, einschließlich Legacy-NaNs, Rundung, Sticky-Flags und aktivierter Exceptions. Physische MIPS-IV/V-Hardware ist nicht qualifiziert, und Instruktions-Dekodierung und -Lifting der beiden o32-Profile erfordern eine eigene Qualifikation.

### Klassische skalare FPU der Release 2

Der skalare FP-Owner lässt klassisches COP1/COP1X vor R6 mit explizitem Registermodus-Nachweis zu: o32 FP64 (GNU-FP-ABI 6) oder n32/n64 Hard-Double (ABI 1) etabliert FR=1, und o32 Hard-Double (ABI 1) mit 32-Bit-CPR1-Nachweis etabliert FR=0. Widersprüchliche CPR1-Breiten, `EF_MIPS_FP64` mit FR=0 und FR=0 unter Release 6 werden abgelehnt. FPXX- und reine Ganzzahl-Images etablieren keinen FPR-Modus. FR=0-LowIR behält 32 unabhängige physische FPR-Wörter und setzt ein Double aus dem unteren Wort eines geraden Registers und dem oberen Wort seines ungeraden Partners zusammen. Double-Operationen und Speicherzugriffe lehnen ungerade Registeroperanden ab.

### Skalare FPU der Release 6

Klassisches und microMIPS-Gleitkomma nutzen einen gemeinsamen semantischen COP1-Owner für beide GPR-Breiten und Byte-Reihenfolgen. Die 98 Formen für Arithmetik, Konvertierung und Vergleich umfassen die fusionierten `MADDF`/`MSUBF` und alle 22 implementierten Maskenprädikate in jeder Gleitkomma-Breite. Ein vom Aufrufer gebundener skalarer Release-6-FPU-Executor liefert implementierungsspezifische Ergebnisse; der optionale Unicorn-Adapter wählt `MIPS32R6_GENERIC` oder `I6400`. HighC und LLVMC behalten native COP1-Operationen über volatiles Assembly bei, einschließlich des ambienten FCSR und aktivierter Exceptions, und ihre Quellcode-Qualifikation verlangt initialisierte FPR-Bytes auf jedem eingehenden Pfad und ein explizites FR=1-ELF-Profil. Skalare float/double-Parameter und -Ergebnisse folgen o32 FP64 bzw. n32/n64 Hard-Float. Ein nicht spezifiziertes, Soft-Float- oder FPXX-Profil erlaubt weder Gleitkomma-Argumente, -Ergebnisse noch FPR-Zugriffe.

Bei einem untypisierten direkten n32/n64-Aufruf, dessen Rumpf ein physisches Argument nur an ein bekanntes Ziel weiterreicht, wird das Argument über dieses Ziel und alle folgenden Pfade verfolgt. Neue ungelesene Bits werden erst nach dem Schnitt mit unabhängigen Eintrittsnachweisen veröffentlicht. Eine Einzelfunktionsauswahl nimmt außerdem eine begrenzte zweite Gruppe ausgelassener nativer Rümpfe auf, ohne sie der Auswahl hinzuzufügen. In einer klassischen ELF-Prozedur ohne Rahmen kann ein bedingter Rückruf ein vollständiges Ganzzahlwort über ein verzögertes `jr $t9` weitergeben, wenn die Aufrufstelle eine feste Signatur mit Registerargumenten hat. Der Sprung erfasst `$t9` vor dem Verzögerungsslot, während der Aufgerufene die Argumente nach dem Slot sieht. Der Aufrufer braucht einen unabhängigen Funktionseintritt und auf jedem Pfad unveränderte SP und RA. Eine fehlende Signatur, ein verlorener Zielschnappschuss oder ein verengter Rückgabeträger wird abgelehnt. Ein n32-Ganzzahlwort belegt weiterhin acht Bytes.

Auf MIPS64 müssen die oberen Bits eines Wortoperanden zu seinem Vorzeichen passen. Eine frühere Prüfung desselben Werts, eine explizite Vorzeichenerweiterung aus einem Wort oder eine skalare Konstante mit diesen Bits beweist diese Bedingung. Aufrufe und undurchsichtige Intrinsics beenden die lokalen Nachweise. Ein unversioniertes Register kann bei jedem Lesen ein neues Unbekanntes liefern und keinen Nachweis tragen. HighIR und LLVM-Quelle teilen den Wortnachweis. Das maschinelle Lifting gibt jede Prüfung weiterhin aus. Eine bitweise Operation auf bewiesenen Wörtern wendet dieselbe Operation auf Bit 31 und jedes Bit darüber an. Das gilt für AND, OR, XOR und NOR. Das Ergebnis hat seine eigene Adressausrichtung. Eine Addition in voller Breite kann aus dem Vorzeichenbit überlaufen, daher braucht ihr Ergebnis eine unabhängige Prüfung. Der n32-Epilog darf `ADDIU` verwenden, um SP wiederherzustellen. Seine Wortprüfung beobachtet die Bits von SP und lässt eine private Registerspeicherung bei `0(sp)` unbeobachtet. Ein tatsächliches Lesen der gespeicherten Bytes zählt auch bei schmalerer Breite weiterhin.

Auf o32, n32 und n64 kann eine behaltene Relokation R_MIPS_32 oder R_MIPS_64 ein nur lesbares Wort kennzeichnen, das die Adresse eines Rückrufobjekts hält. Das Wort muss das definierte Objekt genau benennen und genau eine Relokation haben. Eine Initialisierung, die eine lokale Funktion kennzeichnet, liefert dann Argumentnachweise für Aufrufe über das Objekt oder seine Felder. Der Aufruf verwendet weiterhin den zur Laufzeit geladenen Zeiger. Auf n32 wendet die Adressberechnung die Feldverschiebung auf das vorzeichenerweiterte Wort an. Ohne Bindung oder Prototyp kann ein indirekter Aufruf über einen veränderlichen Zeiger ein weitergereichtes eingehendes Ganzzahlargument in High- oder LLVM-Quelle verlieren. Das Behalten der DWARF-Typen von Aufrufer und Funktionszeiger erhält dieses Argument in den geprüften n32-Programmen der Releases 2, 3, 5 und 6.

Ein beschreibbares lokales Wort im primären dynamischen GOT kann zunächst auf eine relokierte Rückrufvariable oder eine Rückruftabelle zeigen. Eine konstante Verschiebung ungleich null braucht ein ELF-Objekt, das das ganze Feld abdeckt. Der Aufruf übergibt mindestens die Ganzzahlargumente der anfänglichen lokalen Routine. Zusätzliche Argumente für eine Ersatzroutine bleiben erhalten. Beide Ladezugriffe bleiben im Programm. Eine vollständige C-Einheit kann lokale GOT-Wörter neben dem dynamischen Resolver definieren, wenn alle Zugriffe innerhalb der getrennt gekennzeichneten Objekte bleiben. Eine Tabelle benachbarter Rückrufwörter behält gemeinsamen Speicher, wenn jedes Wort auf eine bekannte Definition relokiert oder ein Nullwort ohne Relokation, Import oder Laufzeiteigentümer ist. Ein späterer Speicherzugriff kann einen Rückruf in ein zunächst leeres Feld eintragen.

In einem ELF mit fester Adresse kann die Adresse eines Lade- oder Speichervorgangs eine Konstante plus ein begrenzter Index oder eine Wahl zwischen zwei Konstanten sein. Jeder mögliche Zugriff muss in seinen Datenabschnitt passen, ohne eine bekannte Objektgrenze zu überschreiten. Nur der Speicheroperand verwendet den relocierten Speicher. Eine getrennte ganzzahlige Verwendung behält den ursprünglichen Wert. Eine n32-Adresse in einem breiten Register muss die Vorzeichenerweiterung der ELF32-Adresse haben.

Eine lokale GOT-Zelle in einem statisch oder dynamisch gelinkten Image kann auch eine aufgerundete 64-KiB-Seitenadresse außerhalb des abgebildeten Images halten. Nach den zwei reservierten Wörtern endet der lokale Bereich eines dynamischen GOT bei `DT_MIPS_LOCAL_GOTNO`. Wenn das vorzeichenbehaftete 16-Bit-Verschiebungsfenster nur das eigene beschreibbare Ladesegment des GOT überlappt, kann der führende Datenabschnitt den Speicher für die Seite liefern. Die Quellkonvertierung prüft die volle Breite jedes Zugriffs im Block, einschließlich maskierter Arrayindizes. Beide C-Ansichten initialisieren das beschreibbare GOT-Wort relativ zum Abschnitt und halten nachfolgende Ladevorgänge lebendig. Direkte Verweise auf Objekte im Abschnitt teilen dessen Bytes. Ein Teilladevorgang, eine konkurrierende Abbildung oder eine unbewiesene Verwendung der Seite verhindert die Konvertierung weiterhin. Bereichsbezogene GP-Einträge können den bildweiten GP-Nachweis nicht liefern.

Auf 32-Bit-o32, n32 und n64 kann ein Blatt ein Argument in seinem eigenen Rahmen ablegen und nach `v0` neu laden. Alle Speicherzugriffe müssen im aktiven Rahmen bleiben, und jede Rückkehr muss den Stapelzeiger wiederherstellen. Jedes aus einer Ablage gelesene Byte braucht auf jedem Pfad ein erreichendes Speichern. Ein schmaleres Neuladen kann Bytes einer natürlich ausgerichteten Ganzzahlablaage auswählen. Das gesamte enthaltende Speichern muss den Ladevorgang auf allen Pfaden ohne teilweise Überschreibung erreichen. Sein Byteabstand folgt der Zielbytefolge. Dieselben Herkunftsprüfungen gelten für gespeicherte Werte und Verzweigungsbedingungen. Ein privater Slot allein begründet seinen Inhalt nicht.

Wenn dieser Nachweis fehlschlägt, gibt `LowToMedConverter::tryConvert` eine Diagnose zurück. Die Pipeline kann nach dem Sammeln direkter Aufgerufenenfakten erneut versuchen, ohne einen Teilkörper zu veröffentlichen. Direkte `convert`-Aufrufe lösen beim gleichen Fehlschlag weiterhin `LowToMedConversionError` aus. Ein Blatt, das Platz reserviert ohne ihn zu berühren, muss dieselben Stapelgrenzen erfüllen. Das Berechnen seiner Stapelabstände zählt nicht als Speicherlesen und begründet nicht den Ursprung eines zurückgegebenen Werts.

Ein bedingter Sprung oder ein geradliniger Fallthrough in eine andere Prozedur kann mit einem synthetischen Aufruf und einer Rückkehr enden. Dieses Paar hat an der Zielstelle keine Anweisungsbytes. Für rahmenlosen klassischen ELF-Code brauchen beide Prozeduren unabhängige Eintrittssymbole. Der Nachweis prüft den Sprungoperanden und beide Nachfolger, jedes geradlinige Präfix vor dem Ziel und die genauen Aufruf- und Rückkehroperationen. Ein Pfad vom Eintritt des Aufrufers kann auch nach gewöhnlichen Anweisungen durchfallen. Das synthetische Paar allein kann die Übertragung nicht begründen.

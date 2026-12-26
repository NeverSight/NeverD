**Sprachen**: [English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← Dokumentationsindex](README.md)

# Automatische Signaturauswahl

> Diese Seite fasst den [englischen Leitfaden](../signature-selection.md) zusammen. Sie behält die Auswahlschritte, die Belegtabelle, die Berichtsfelder und die Testeinstiege bei; die Begründungen zu einzelnen mitgelieferten Bibliotheken bleiben im englischen Leitfaden.

`neverd sigs INPUT --auto --sig-base signatures` wählt Musterdateien aus, bevor deren Cache-Einträge geöffnet, geparst oder gemappt werden. SDK und GUI verwenden dieselbe `SignatureDB`-Auswahl. Explizite Ladevorgänge mit `--sig-file` und `--sig-dir` behalten den vom Aufrufer gewählten Inhalt. Die Verzeichnisauswahl umfasst gewöhnliche `.pat`- und NeverD-`.npat`-Muster, die dieselben Bibliotheksnamen und nummerierten Teile verwenden. Die `.npat`-Dateien tragen explizite Kontextbeschränkungen, die ältere Leser ignorieren; diese behalten daher die gewöhnlichen Pakete.

Die optionale Automatik der Oberfläche wendet Signaturen beim Öffnen erst nach dem Einschalten an. Dann gilt zuerst `signature/` neben der Programmdatei; ein toter Symlink dort zählt als fehlend. Fehlt der Baum, folgen `NEVERD_SIGNATURE_DIR` und nur bei mit einem Zertifikat signierten macOS-Paketen das Benutzerdatenverzeichnis (`~/Library/Application Support/NeverD/signature` unter macOS, zusätzlich `/Library/Application Support/NeverD/signature` falls vorhanden). Die CLI mit `--auto` nutzt denselben Rückfall nach `signature/` neben `neverd` und den alten `signatures/`-Ordnern; `--sig-base` hat Vorrang. Ein Rückfallverzeichnis braucht `pe`, `elf`, `macho` und `features`. macOS-Pakete liefern den Signaturbaum nicht mehr mit. `neverd sigs --fetch` fragt die GitHub Releases von NeverSight/NeverD ab und lädt das neueste `*-signatures.tar.xz`, einschließlich täglicher Nightly-Vorabversionen. Es prüft `SHA256SUMS`, wenn diese Veröffentlichung sie bereitstellt, und installiert den Baum in `signature/` neben dem Programm bzw. neben der `.app`. Nur mit einem Zertifikat signierte macOS-Pakete schreiben in den Benutzerordner Application Support. Die Oberfläche bietet denselben Download an, wenn kein lokaler Baum gefunden wird. `NEVERD_SIGNATURE_URL` und `NEVERD_SIGNATURE_TAG` legen ein bestimmtes Archiv fest. `NEVERD_SIGNATURE_SUMS_URL`, `NEVERD_SIGNATURE_SHA256` und `NEVERD_SIGNATURE_RELEASES_API_URL` überschreiben für Tests die Prüfsummenliste und die Release-Abfrage. Kann die Release-Liste nicht gelesen werden, fällt NeverD auf `neverd-<version>-signatures.tar.xz` der Veröffentlichung `v<version>` zurück. Offline kann das Archiv selbst dorthin entpackt werden. Erkannte Linux-Kernel verwenden `linux-kernel`. Komprimierte x86-Bootabbilder vorher entpacken.

## Auswahlschritte

1. Abbildformat, Architektur und Zeigerbreite bestimmen das vorhandene Baumverzeichnis `pe`, `elf` oder `macho`.
2. `loader/ImageProfile` klassifiziert das deklarierte Betriebssystem, die Ausführungsdomäne und die C-Laufzeit anhand von Metadaten, die der Loader ohnehin behält. `sigs/SignatureScopes.def` beschreibt die geprüften mitgelieferten Bibliotheken. Eine Datei wird nur übersprungen, wenn eine bekannte Abbilddimension ihrem eingetragenen Geltungsbereich widerspricht.
3. Ein prüfsummengültiger PE-Rich-Header wählt die vorhandenen `vs<year>`-Release-Dateien. Ist dieses Release nicht verfügbar, bleiben die plattformkompatiblen Kandidaten. Die Teile einer Bibliothek teilen sich deren Auswahl.

| Abbild | Verwendeter Beleg |
| --- | --- |
| Windows-Benutzerprogramm | GUI-/Konsolen-Subsystem oder Importe der Benutzerlaufzeit |
| Windows-Kernel/-Treiber | Native-Subsystem plus Systemabbild-Flag oder Importe von Kernel-Providern |
| Windows CE / UEFI | Ihre eigenen PE-Subsysteme |
| Natives Android-Abbild | Android-Kennungsnotiz oder exakter Android-Linker-Pfad |
| Linux / FreeBSD | Explizite OS-ABI, GNU/FreeBSD-ABI-Notiz oder eine erkannte Laufzeit |
| glibc / musl | Erkannter Interpreter; glibc kann auch durch `libc.so.6` benannt sein |
| Linux-Kernelmodul | Verschiebbares ELF-Objekt mit Moduldeskriptor und abgeschlossenem `vermagic`-Eintrag |
| macOS / iOS / Simulator | Mach-O-Build-Plattform oder unterstützter älterer Mindestversionsbefehl |
| Apple-Kernelerweiterung | Mach-O-Dateityp `MH_KEXT_BUNDLE` |

## Grenzen der Klassifizierung

- Das PE-Native-Subsystem allein unterscheidet keinen Treiber von einem nativen Benutzerprozess, und System-V-ELF allein belegt weder Linux noch glibc noch den Benutzermodus. Ein gewöhnliches Objekt, ein unmarkiertes statisches Abbild oder ein gestrippter Kernel kann daher unbekannt bleiben. Widersprüchliche Metadaten lassen alle Kandidaten verfügbar.
- Weder der Dateiname noch eine Adressheuristik liefert einen Plattformbeleg. Die Klassifizierung beschreibt Build-Ziele; sie beweist nicht die aktuelle CPU-Privilegstufe und erlaubt keine Ausführung. `user`/`kernel` decken die beabsichtigte Unterscheidung zwischen Ring 3 und Ring 0 auf x86 ab, ohne die Ring-Terminologie auf ARM zu übertragen.
- WDK- und Windows-SDK-Pakete mischen plattformspezifischen Code mit gemeinsamen Hilfsfunktionen, und das WDK enthält auch Benutzermodus-Bibliotheken; ihre Sammeldateien kennen daher keinen Kernel-/Benutzer-Ausschluss. Gemeinsame Hilfsfunktionen von MSVC, Intel math, Watcom und libgcc werden nicht verworfen, nur weil ein Abbild einen anderen Compiler nutzt oder ein Kernel ist.
- GCC-/Clang-Producer-Strings identifizieren nicht die Version jeder statisch gelinkten Bibliothek und wählen daher nie ein exaktes Laufzeit-Release. Unbekannte Bibliotheksnamen bleiben wählbar; einen Geltungsbereich hinzuzufügen verlangt, den Inhalt genau dieser mitgelieferten Bibliothek zu prüfen, nicht ihr Dateinamenpräfix.
- Linux und Android teilen sich eine Kernelfamilie. Laufzeitbelege trennen bionic-, glibc- und musl-Pakete, während gemeinsame libgcc-Hilfsfunktionen wählbar bleiben. Eine Linux-ABI-Notiz allein sagt nicht, welche dieser Benutzerumgebungen ein Abbild verwendet.

Die Auswahl ist nur ein Teil des [Vertrags für Signaturqualität und Leistung (Englisch)](../signature-quality.md): Neue Pakete brauchen gemessene Nettoabdeckung, Genauigkeit der endgültigen Namen sowie Laufzeit- und Speichervergleiche, nicht bloß mehr Einträge.

## Berichte

`neverd info INPUT --json` meldet `target_profile` mit Belegen, Konflikten und nutzbaren Visual-Studio-Jahren; die Textansicht zeigt System, Domäne und Laufzeit. Nach dem automatischen Laden meldet auch das Header-JSON der Sitzung `signature_selection` mit der Anzahl verfügbarer, ausgewählter und übersprungener Dateien, und der Textbefehl `sigs` zeigt dieselben Zahlen; sein JSON-Vertrag für das Trefferarray bleibt unverändert. Ein fehlgeschlagenes Laden behält die vorherige Datenbank samt Auswahlstatistik, eine erfolgreiche manuelle Änderung löscht sie.

## Tests

`NeverDSignatureTests` deckt unbekannte und widersprüchliche Eingaben, gemischte WDK-Inhalte, geteilte Pakete, nicht verfügbare MSVC-Releases, eigene Namen, Linux-Modulmetadaten und die echten PE-/ELF-/Mach-O-Header-Leser ab. Ein absichtlich fehlerhaftes, ausgeschlossenes Muster beweist, dass die Auswahl vor jeder Muster-E/A stattfindet. Fehlerhafte oder doppelte `PT_INTERP`-Einträge scheitern im ELF-Loader. `NeverDSessionSignatureProfileTests` übt das öffentliche SDK von einem echten PE-Header über die automatische Auswahl und den JSON-Bericht bis zum Zurücksetzen durch manuelles Laden.

Formatreferenzen: [Microsoft-PE-Spezifikation](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format), [Linux-Modulleser](https://github.com/torvalds/linux/blob/master/kernel/module/main.c) und [Apple-Mach-O-Deklarationen](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).

**Sprachen**: [English](../gui.md) | [简体中文](../zh-CN/gui.md) | [繁體中文](../zh-TW/gui.md) | [日本語](../ja/gui.md) | [한국어](../ko/gui.md) | [Français](../fr/gui.md) | [Deutsch](gui.md) | [Español](../es/gui.md) | [Italiano](../it/gui.md) | [Русский](../ru/gui.md) | [العربية](../ar/gui.md)

[← Dokumentationsindex](README.md)

# NeverD Desktop-Arbeitsumgebung

> Diese Seite fasst den [englischen Leitfaden](../gui.md) zusammen; die vollständige Tastenkürzeltabelle, das Verhalten der Dialoge und Sonderfälle bleiben dort.

Die Desktop-Arbeitsumgebung ist eine Qt-Widgets-Anwendung mit getrennten `neverd-worker`-Prozessen für das Durchsuchen und für aufwendige Analysen. Sie startet im Layout eines klassischen interaktiven Disassemblers und behält dessen Fensternamen, Menüs und Standard-Tastenkürzel bei; die Farben folgen Visual Studio Code Dark+ (Standard), Light+ und Hochkontrast. Die meisten Symbole sind Codicons, die Symbole von Visual Studio Code (CC BY 4.0, genannt unter „Über NeverD“), jeweils in einer einheitlichen Farbe für die Art des Befehls, passend zum Farbschema; Operandformate sind Umrisse von JetBrains Mono NL; das Steuer-Chrome, die Quick-Start-Glyphen und das Logo sind von NeverD. Die Worker binden dieselbe Shared Library `libneverd` wie die CLI über ihre öffentliche C-ABI ein, sodass Analyse und Dekompilierung in der Bibliothek bleiben und Qt nur Ergebnisse darstellt und Anfragen koordiniert. Quelltext- und Graphanfragen nutzen einen Einweg-Worker mit reinem Lesezugriff, sodass eine lange Dekompilierung weder Funktionslisten- noch Disassemblierungsanfragen aufhält. Die GUI bindet weder LLVM noch die CLI ein, und zum Durchsuchen ist kein Modelldienst nötig.

## Build

Qt ist optional und wird nur gesucht, wenn `NEVERD_BUILD_GUI=ON` gesetzt ist:

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

Für eine schnelle Desktop-Entwicklung bauen Sie gegen eine passende vorhandene Shared Engine:

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| Verwendung | Befehlszeile (CLI) | GUI |
| --- | --- | --- |
| Eine Binärdatei analysieren | `neverd` | `neverd-gui` |
| Mit Harness-Projekten arbeiten | `neverd-harness` | `neverd-harness-gui` |

Kurzbefehle in `bin/`: `nd` und `nd-gui` für NeverD, `ndh` und `ndh-gui` für Harness (jeweils CLI und GUI). Windows verwendet `.cmd`-Skripte, macOS für die GUI ebenfalls Skripte. Die übrigen Kurzbefehle sind relative symbolische Links. Mit `-DNEVERD_COMMAND_ALIASES=OFF` entfallen sie.

Unter Windows erhält jeder Name die Endung `.exe`. Öffnen Sie unter macOS `bin/neverd-gui.app` oder `bin/neverd-harness-gui.app` im Build-Verzeichnis; die paketierten `NeverD.app` und `NeverD Harness.app` tragen ihren Worker im Bundle und behalten die beiden CLI-Befehle in `bin/`. Für Windows gibt es ein ZIP, für Linux ein tar.xz-Archiv; Debian und Ubuntu erhalten zusätzlich ein optionales `.deb`, Arch Linux ein natives `.pkg.tar.zst`. Führen Sie unter Linux `build-gui/bin/neverd-gui FILE` aus oder nutzen Sie den installierten Desktop-Eintrag.

Der Build benötigt C++20, CMake 3.24+, Qt 6.12+ (Core, Gui, Widgets, Network, Svg, Sql mit SQLite-Treiber, Concurrent und LinguistTools sowie die Header GuiPrivate und WidgetsPrivate) und für Tests und den MCP-Adapter Python 3.10+. Die erste Konfiguration lädt nlohmann/json 3.11.3 und KDDockWidgets 2.4.1 gegen fest vorgegebene SHA-256-Prüfsummen herunter. Die Desktop-CI pinnt Qt 6.12.0; die erforderlichen Sicherheitspatches stehen im [Paketierungsleitfaden](../../tools/neverd-gui/PACKAGING.md#qt-baseline), und ausgeliefert wird genau der Qt-Build, mit dem die privaten Header kompiliert wurden. Setzen Sie unter Windows `NEVERD_ENGINE_LIBRARY` auf die Laufzeit-DLL und `NEVERD_ENGINE_IMPLIB` auf die zugehörige Importbibliothek `.lib`. Der Worker allein lässt sich ohne Qt mit `NEVERD_BUILD_WORKER=ON` oder durch eigenständiges Konfigurieren von `tools/neverd-worker` bauen.

## Dateien öffnen

Öffnen Sie eine Binärdatei oder ein Projekt mit **Datei → Öffnen** oder ziehen Sie eine Datei auf den Schnellstart, die Arbeitsumgebung oder eine schwebende Ansicht. Dabei bleibt die Quelldatei an ihrem Platz. Web-URLs werden nicht geöffnet. **Datei → Neue Instanz** startet eine weitere Arbeitsumgebung mit eigenem Worker. Eine Datei, die eine andere Arbeitsumgebung geöffnet hat, wird nicht doppelt geöffnet, weil ihre Schreibsperre sie auf eine Arbeitsumgebung beschränkt. Öffnen Sie ein weiteres Programm über **Datei → Öffnen**, die zuletzt verwendeten Dateien oder per Drag-and-drop, startet wie in IDA standardmäßig eine eigene Arbeitsumgebung. Die aktuelle Arbeitsumgebung und ungespeicherte Änderungen bleiben erhalten; **Weitere Dateien in einer neuen Instanz öffnen** unter **Optionen → Allgemein** schaltet das ab.

Wählen Sie **Ansicht → Prüfwerkzeuge**. Im **Schnellstart** gelangen Sie mit **Los** oder **Esc** zur Arbeitsumgebung, ohne eine Datei zu öffnen. Die Werkzeuge öffnen sich als andockbare Tabs statt in eigenen Fenstern. Das aktuelle Programm bleibt geöffnet. Schließen blendet den Tab nur aus. Über dasselbe Menü kehren Sie zurück. Sie können lokale Dateien oder Ordner auch direkt auf den Schnellstart oder die Arbeitsumgebung ziehen:

- **Objektinspektor**: Wenn kein Projekt geöffnet ist, ziehen Sie eine einzelne `.o`-, `.obj`-, `.a`- oder `.lib`-Datei oder einen Artefaktordner hierher. Um eine Objektdatei als Programm zu laden, verwenden Sie **Datei → Öffnen**.
- **Offline-Paketprüfung**: Für `package.json`, `package-lock.json`, `npm-shrinkwrap.json` und TAR-, TGZ- oder ZIP-Archive erscheint nur eine Vorschau. Es wird nichts automatisch gespeichert. Eine `.ndreview`-Datei zeigt die gespeicherte Prüfung an. Erst wenn Sie die Wiederherstellung bestätigen, werden die Einträge übernommen.
- **Binärdateien vergleichen**: Ziehen Sie zwei verschiedene Dateien gleichzeitig hierher, etwa zwei `.o`-Dateien. Die erste wird als primäre, die zweite als sekundäre Eingabe eingetragen. Prüfen Sie die Reihenfolge und starten Sie den Vergleich mit **Vergleichen**.
- **Versionsvergleichsgraph**: Legen Sie einen oder mehrere `.nddiff`-Berichte oder einen einzelnen `.ndlineage`-Graphen ab. Um nur einen Vergleich wiederherzustellen, wählen Sie im Tab **Binärvergleich** zuerst die beiden ursprünglichen Eingaben aus. Ziehen Sie eine `.nddiff`-Datei auf diesen Tab und wählen Sie **Vergleich erneut öffnen**.

**Seiten tauschen** vertauscht Pfade, Formate und Basisadressen gemeinsam. In beiden Listen springen **F8** und **Shift+F8** zyklisch zur nächsten bzw. vorigen Änderung im Funktionspaar. **Nur Unterschiede** vergleicht vollständige Werte und blendet gleiche Felder beidseitig aus.

**Zu Versionsgraph hinzufügen** öffnet den gespeicherten Vergleich, ohne Entwürfe zu übermitteln.

In der Offline-Paketprüfung der Workbench erscheinen die Auswahlelemente für Belege nach dem Erfassen der Vorschau. Der Dateiname gibt das Container- oder Manifestformat vor. Prüfen Sie die Vorauswahl, bevor Sie ein Archiv untersuchen oder ein Manifest auswerten. Die Vorschau eines anderen Pakets allein ändert den aktuellen Bericht nicht.

Wählen Sie nach dem Binärvergleich ein Funktionspaar. Die beiden Befehlslisten scrollen gemeinsam. Bei gespeicherten Berichten zeigt **Snapshots vergleichen** beide Seiten des ausgewählten Berichts. Wählen Sie bei einer Paketprüfung einen Befund aus, um **Details** oder JSON zu lesen. **Eingaben** blendet die Einstellungen wieder ein.

Die Prüfdetails öffnen sich im selben Vergleichsreiter. Mit **Zurück** oder Esc kehren Sie jeweils eine Seite zurück. Ihr Entwurf bleibt erhalten und wird nicht eingereicht.

Ziehen Sie eine Datei für [Lua](lua-recovery.md), [Java](jvm-recovery.md) oder [Python](python-recovery.md) in den Schnellstart oder die Arbeitsumgebung. Bei JAR- und Python-Paketen wählen Sie den Eintrag über dem Listing. Wählen Sie links eine Funktion. **Bytecode** zeigt die ursprünglichen VM-Befehle, **Pseudocode** den rekonstruierten Quelltext. Liegt eine Zeilenzuordnung vor, folgt die jeweils andere Ansicht der Auswahl. Quelldateien werden unverändert angezeigt, ohne Bytecode zu erzeugen. Beim Schließen des Dokuments wird die bisherige Anordnung wiederhergestellt.

WebAssembly-Module und .NET-CLI-Assemblys lassen sich direkt ins Hauptfenster ziehen. Wählen Sie links die Funktion oder Methode aus. Die Mitte zeigt die ursprünglichen Anweisungen, rechts steht rekonstruiertes C (kein C#) oder die Diagnose. Native DLLs werden weiterhin als native Abbilder geöffnet.

Bei lokalen UTF-8-Webdateien (`.js`, `.mjs`, `.cjs`, `.html`, `.htm`, `.css`, `.jsx`, `.tsx`) steht das Original in der Mitte und der gewählte Abschnitt rechts. Der Offline-Leser kann JavaScript-Funktionen der obersten Ebene und eingebettete HTML-Skripte abgrenzen. Ohne verlässliches Ergebnis bleibt der ganze Text lesbar. Es werden weder Seiten ausgeführt noch Skripte abgerufen. Entfernen Sie im Chat die Markierung, um die Auswahl wegzulassen. Ein Klick auf die Belegnummer zeigt die Vorschau. Erst das Öffnen in der Werkbank springt zur Zeile. Der Entwurf bleibt erhalten.

Bei einem Syntaxfehler in einem klassischen `.js`-Skript versucht der Leser die ES-Modulsyntax. Rechts erscheint zuerst der erste verfügbare Abschnitt mit den ursprünglichen Zeilennummern. Ein Klick auf den Dateinamen zeigt die ganze Datei.

Mit `G` springen Sie in beiden Ansichten zu einer Zahl am linken Rand. Für Quelltext gilt die angezeigte Zeilennummer, bei Webausschnitten also die Zeile der Originaldatei. Bei VM-Befehlen muss der dezimale PC einen Befehl der aktuellen Funktion bezeichnen. Mit `Ctrl+P` filtern Sie Funktionen, mit den Pfeiltasten blättern Sie durch die Treffer und mit der Eingabetaste öffnen Sie die Auswahl. Mit `Ctrl+F` filtern Sie in der Funktionsliste Namen oder durchsuchen im Codefenster den dort angezeigten Text. Zurück und Vorwärts stellen beide Cursorpositionen auch beim Wechsel zwischen Einträgen derselben JAR-Datei oder desselben Python-Pakets wieder her. Lässt sich der Zieleintrag nicht mehr prüfen, bleiben Ansicht und Verlauf unverändert.

Bei einem Codeverweis gelangt nur der betreffende Tab oder das schwebende Fenster in den Vordergrund. Stehen nur Quelltext oder nur Befehle zur Verfügung, verwendet der Chat der Werkbank die Position in dieser Ansicht.

Im **Schnellstart** steht das Format im Dateisymbol. Außer bei Projekten erkennt NeverD das Format am Dateikopf. Ist es unbekannt, erscheint `BIN`. Im Menü **Datei** und im Dateiauswahldialog richtet sich das Symbol nur nach der Dateiendung.

Klicken Sie mit der rechten Maustaste auf einen der zuletzt geöffneten Einträge und wählen Sie **Verlauf leeren**. Nach der Bestätigung werden nur die Pfade und die Zeitpunkte des letzten Öffnens aus der Liste entfernt, nicht die Dateien selbst.

Ist die Liste leer, wählt die Eingabetaste **Neu**. Der Eingabehinweis markiert die Standardaktion; das Überfahren einer anderen Aktion verschiebt ihn nicht.

**Mitgelieferte Signaturen beim Öffnen automatisch anwenden** ist unter **Optionen → Allgemein** standardmäßig ausgeschaltet. Nach dem Einschalten gilt der aufgelöste Signaturbaum: zuerst `signature/` neben der Programmdatei, dann `NEVERD_SIGNATURE_DIR` und nur bei mit einem Zertifikat signierten macOS-Paketen das Benutzerdatenverzeichnis. Ladefehler verhindern das Öffnen nicht. Manuelles Laden bleibt möglich.

**Datei → Datei laden → Mitgelieferte Signaturen anwenden** wendet denselben Baum sofort auf die geöffnete Datei an, ohne ein Verzeichnis auszuwählen. Das Kontextmenü des Funktionsfensters bietet den Befehl ebenfalls an, auf einer Zeile oder unterhalb der Zeilen. Fehlt die Bibliothek, zeigt der Dialog vor dem Download das Ziel: `signature/` neben dem Programm bzw. der `.app`, nur bei mit einem Zertifikat signierten macOS-Paketen den Benutzerordner Application Support. Er zeigt die Phase, die empfangene Datenmenge und bei bekannter Gesamtgröße den Fortschritt in Prozent. Der Download lässt sich abbrechen oder nach einem Fehler wiederholen. Das Entpacken kann im Hintergrund weiterlaufen.

Eine PE-Aufnahme ohne abschließende TLS- oder Zertifikatsdaten wird geladen, wobei die nicht verfügbaren Metadaten gemeldet werden; unbrauchbare Einstiegs- oder Importmetadaten erscheinen in **Ausgabe**, und ein unbekannter Einstiegspunkt öffnet sich zum Durchsuchen an einer zugeordneten Coderegion, ohne den OEP des Programms zu rekonstruieren. Lokale Pfade verwenden auf jeder Plattform UTF-8, daher funktionieren chinesische Namen, Leerzeichen und andere Unicode-Zeichen, ohne die Windows-Codepage zu ändern. Menüs und Listen verwenden die mitgelieferten Noto-Familien in der Standardgröße der Plattform, Codeansichten das mitgelieferte JetBrains Mono NL; Ctrl plus Mausrad (unter macOS Command) ändert die Codeschrift, und **Schriftgröße zurücksetzen** stellt den Plattformstandard wieder her.

Unter Windows verwendet die Oberfläche mindestens 13 logische Pixel, Noto Sans SemiBold für lateinische Schrift und JetBrains Mono NL Bold für Code. Mit `neverd-gui --default-code-font` testen Sie die mitgelieferte Codeschrift für eine Sitzung. Die gespeicherte Auswahl bleibt erhalten.

Ein Doppelklick auf einen Funktionsnamen in einer Codeansicht folgt ihm im selben Fenster. Zurück und Vor bleiben im aktiven Codefenster und kehren dorthin zurück, wo es zuvor stand: Jeder Sprung fügt dem Verlauf einen Verlaufspunkt hinzu, Klicks und Tasten nach einem Sprung fügen keinen hinzu, und der Pfeil neben der Symbolleistenschaltfläche listet die erreichbaren Verlaufspunkte auf. Ein Doppelklick auf ein goto-Label springt zu dem Block, den es benennt, und Zurück führt zum goto zurück.

Doppelklicken Sie im Pseudocode auf den Namen einer integrierten NeverD-Hilfsfunktion wie `neverd_x86_write_mxcsr`. Die Ansicht klappt die Deklarationen auf und springt im selben Bereich zur Definition. Mit **Esc** kehren Sie genau zur Aufrufstelle zurück. Die Scrollposition wird wiederhergestellt, und zuvor eingeklappte Deklarationen werden wieder eingeklappt. Wählen Sie in der Symbolleiste **Zur nächsten Position springen** oder drücken Sie **Ctrl+Enter**, um die Definition erneut aufzurufen.

Gestrichelte Pfeile im Graphen kennzeichnen Ausnahmeübergänge zu Korrekturroutinen des Kernels, keine normalen Sprünge oder Übergänge zur nächsten Anweisung.

## Layout

Ein Start ohne Datei zeigt nur den Schnellstart, und **Beim Start anzeigen** entscheidet, ob der nächste Start ihn wieder zeigt; **Datei → Schnellstart** zeigt ihn jederzeit. Jede zuletzt verwendete Datei zeigt ihr Format (ELF, PE, Mach-O, NeverD-Datenbank oder reine Binärdatei), ihren Namen, ihren Ordner und den Zeitpunkt der letzten Öffnung. Position, Größe und Maximierungszustand des Fensters werden beim Start einmal wiederhergestellt, der F11-Vollbildmodus gilt für den aktuellen Lauf, und **Fenster → Desktop laden** stellt zusätzlich die gespeicherte Fenstergeometrie wieder her. Der Standard-Desktop enthält:

- eine Titelleiste, die die Arbeitsumgebung selbst zeichnet: das Anwendungssymbol, die Menüs, ein Befehlszentrum, das die geöffnete Datei nennt und die Befehlspalette (**Ctrl+Shift+P**) öffnet, und die Fensterschaltflächen;
- das Navigationsband am oberen Rand: der gesamte Adressraum, eingefärbt nach Bibliotheksfunktionen, regulären Funktionen, Anweisungen, Daten, unerforschten Bytes und externen Symbolen. Der gelbe Zeiger markiert die aktuelle Position. Beim Überfahren zeigen kurze Marken über und unter dem Band die Vorschau, und der passende Legendeneintrag leuchtet auf, ohne dorthin zu springen. Zum Navigieren klicken oder ziehen. Bleibt neben der Legende Platz, bleibt die Vorschaudresse auch beim Ziehen sichtbar. Der Segmentname weicht vor der Adresse;
- **Funktionen** links, seitenweise vom Worker geladen, sodass eine Million Funktionen nur ihre sichtbaren Zeilen kosten;
- **NeverD-Ansicht-A** in der Mitte, mit **Hex-Ansicht-1**, **Importe** und **Exporte** als Registerkarten;
- **Ausgabe** unten, mit einer Befehlszeile für Ausdrücke und Befehle der Arbeitsumgebung;
- die Statusleiste mit dem Analyseindikator (`AU: idle`, `AU: loading`, `AU: finding functions`, `AU: indexing references` und `AU: analysis finished`), der Suchrichtung und dem freien Speicherplatz. Die Dateizusammenfassung am anderen Ende bleibt während vorübergehender Meldungen sichtbar. Wird das Fenster schmaler, verschwindet zuerst das Dateisymbol, danach wird die Zusammenfassung in der Mitte gekürzt. Überfahren Sie sie für den vollen Text und den Pfad.

Markieren Sie in **Ausgabe** Protokolltext und klicken Sie neben der Befehlszeile auf **Kopieren**, um nur diesen Text zu kopieren. Ein Häkchen bestätigt die Kopie. Kopieren und Ausgabe leeren ändern den gerade eingegebenen Befehl nicht. Pfeil nach oben blättert im Verlauf; ist der Bereich zu schmal, zeigt das Überfahren des Feldes die aktuelle Position. Esc stellt den Entwurf wieder her.

Das Öffnen einer Datei blockiert die Arbeitsumgebung nie mit einem Wartedialog: Eine Karte über **NeverD-Ansicht-A** nennt die Datei, den aktuellen Schritt der Engine, die verstrichenen Sekunden und einen schmalen Balken, und **Ausgabe** hält fest, wie lange die erste Analyse gedauert hat. Jedes Fenster ist ein Dock: Ziehen Sie Registerkarten, um sie zu teilen, zu stapeln oder schweben zu lassen, und ziehen Sie die innere Titelleiste eines schwebenden Fensters auf ein Andockziel, um es zurückzusetzen. **Fenster → Desktop speichern** merkt sich eine Anordnung, und **Desktop zurücksetzen** kehrt zum Standard zurück.

Jede Gruppe hat einen ausgewählten Tab; die Gruppe mit dem kräftigeren Titel hat den Tastaturfokus. Im Hochkontrast markiert zusätzlich eine Linie oben den aktuellen Tab jeder Gruppe. Der aktuelle Tab und der Tab unter dem Zeiger zeigen die Schließen-Schaltfläche. Ihr Kreuz bleibt beim Zeigen und Drücken zentriert. Eine neutrale Hervorhebung unterscheidet sie von der roten Schließen-Schaltfläche eines Fensters.

Neue Unteransichten wie Zeichenketten und lokale Typen öffnen sich als Tabs in der zuletzt verwendeten Disassemblierungsgruppe. Ist die Disassemblierung geschlossen, wird nach Möglichkeit eine andere Dokumentgruppe genutzt. Die Dialoge für Sprünge, Querverweise und Suche erscheinen über dem Bereich, aus dem Sie sie aufrufen, sofern die Fensterverwaltung das zulässt.

Wenn Zeichenketten nach dem Wiederherstellen des Desktops unter der Disassemblierung stehen, klicken Sie in der Symbolleiste auf Zeichenketten oder drücken Sie Shift+F12. Der erste Aufruf holt den Tab in die Gruppe der Disassemblierung, auch wenn er beim Speichern geschlossen war. Das Fenstermenü wechselt nur die Ansicht.

Drücken Sie in der Disassemblierung F5 oder Tab. Das erste Pseudocode- oder IR-Dokument öffnet sich rechts, auch wenn es im gespeicherten Layout unter der Disassemblierung lag. Weitere Dokumente teilen sich diese Spalte als Registerkarten.

Die Pluginaufgaben öffnen sich als Tab in derselben Gruppe. Die Suchergebnisse erscheinen unter dem Dokument, damit die Disassemblierung beim Durchgehen der Treffer sichtbar bleibt.

## Ansichten

Der [Objektinspektor](object-inspector.md) zeigt das in der Workbench geöffnete Hauptprogramm oder Skript an. Beim Wiederherstellen des Layouts erscheint die aktuelle Datei. Ein Dateiwechsel aktualisiert die Ansicht, das Schließen des Projekts leert sie. Datei-, Mitglieds- und virtuelle Adressbereiche sind schon vor der Analyse sichtbar.

Ohne geöffnetes Projekt können Sie eine einzelne Objektdatei oder einen Ordner auf den Tab ziehen. In der **Befehlspalette** stehen dafür auch **Objektdatei untersuchen…** und **Artefaktordner untersuchen…** zur Verfügung. Der Tab selbst hat keine Schaltflächen zur Datei- oder Ordnerauswahl.

Klicken Sie mit der rechten Maustaste auf die gewünschte Zeile und wählen Sie **Wert bearbeiten**. Alternativ doppelklicken Sie auf die Zeile oder markieren sie und drücken F2 oder die Eingabetaste. Mit der Eingabetaste bestätigen Sie die Eingabe, mit Esc brechen Sie sie ab. **Speichern unter…** schreibt eine geprüfte Kopie in eine neue Datei, ohne das Original zu verändern.

**Disassemblierung** ist das gesamte Image als ein nach Adressen geordnetes Listing im klassischen Format: Segmentköpfe, Funktionsköpfe mit ihren Attributen und Stackvariablen, `proc`/`endp`, `loc_`-Labels, Datenelemente, Ausrichtung und Querverweiskommentare sowie die klassische Schreibweise der Anweisungen (`retn`, `[rbp+var_30]`). Die Pfeilrinne zeichnet Verzweigungen, ein Klick auf einen Bezeichner hebt jedes Vorkommen hervor, und **Suchen → Hervorhebung sperren** hält bis zu acht Wörter hervorgehoben, jedes in einer eigenen Farbe. Drücken Sie **Shift+V** auf einer Anweisung, um den Anweisungsinspektor zu öffnen: Er erklärt, was die Anweisung tut, und zeigt bei einer nativen Anweisung ihre Bytes, ihre geordneten LowIR-Operationen und die daraus hervorgehenden MedIR-Operationen (siehe den [Leitfaden zur Anweisungsnavigation](../gui-instruction-navigation.md#inspect-one-instruction)). Die **Graphansicht** (Space) ordnet die aktuelle Funktion in Ebenen an, mit grünen und roten bedingten Kanten und einer Graphübersicht.

Beim Öffnen einer Datei läuft zunächst nur die Disassemblierung. **F5** öffnet ein eigenständiges Pseudocode-Fenster für die aktuelle Funktion, und **Tab** wechselt zum zuletzt verwendeten Codefenster; in einem Quelltextfenster baut F5 die Analyse dieser Funktion neu auf. Die Cursor folgen einander wie in Hex-Rays: Eine Bewegung in einer der Ansichten wählt die zugeordneten Zeilen in der anderen aus, ohne den Verlauf zu erweitern, und **Mit Disassemblierung synchronisieren** im Menü des Codefensters schaltet das ab. Beim Wechsel von Registerkarten läuft eine begonnene Dekompilierung im Hintergrund zu Ende, und **Ausstehende Anfragen abbrechen** stoppt die Arbeit ausdrücklich.

In der normalen F5-Ansicht zeigen HighC und LLVM C die lokalen Variablen direkt an. Die erzeugte Speicherstruktur und nicht referenzierte Füllbytes bleiben verborgen. Bei gemeinsam genutztem Speicher können lokale Zeiger auf Elemente desselben Arrays verweisen. Ist die Zuordnung unklar, bleibt die Struktur erhalten. Kann die Ausrichtung des nächsten Felds die Struktur vergrößern oder ist ihre endgültige Größe unbekannt, stehen die nötigen Füllbytes am Ende der vorherigen Feldzeile. **Stacklayout** zeigt das ursprüngliche Layout in allen Fenstern der Sitzung, ohne die Analyse zu wiederholen. Beim Kopieren des gesamten Textes und beim Export bleibt das ursprüngliche Layout erhalten.

Benachbarte Werte können als `p[0]` und `p[1]` erscheinen. Ein vorangestellter Skalar wird nur dann separat angezeigt, wenn weder die aufrufende noch die aufgerufene Funktion über das Array darauf zugreifen kann. Die Arraylänge umfasst den gesamten verbleibenden Speicher, nicht nur die bei einem Aufruf geschriebenen Bytes. Wenn die natürliche Ausrichtung des Arrays für beide Funktionen ausreicht, lässt F5 `_Alignas` weg.

Pseudocode erscheint in der Sprache, in der die Funktion geschrieben wurde, C++, Rust oder Go, wenn ihr Symbol darauf hinweist, sonst C, und **C** im Fenstermenü zeigt jede Funktion als C. `neverd decompile --language=rust`, `go` oder `source` gibt dieselben Ansichten in der CLI aus. Der Schalter **Schnell** zeigt den Text der schnellen Dekompilierroute zum raschen Lesen; er ist ungenauer, und Ctrl+F5 schreibt weiterhin die vollständige Dekompilierung. Zahlen erscheinen hexadezimal, außer dezimal ist ihre natürliche Lesart; ein Rechtsklick auf eine Zahl bietet ihre Zahlensysteme an, und **H** wechselt zwischen hexadezimal und dezimal. Klammerblöcke lassen sich mit dem Pfeil neben der Zeilennummer oder mit Ctrl+Shift+[ und Ctrl+Shift+] einklappen, und beim Kopieren ist der verborgene Code immer enthalten.

Aktivieren Sie im **F5**-Fenster neben **Schnell** die Option **Nur Assembler**. Die Funktionssignatur bleibt sichtbar, der Rumpf zeigt eine rekonstruierte Anweisung pro Zeile. Wählen Sie eine Anweisung aus, um zu ihrer Adresse in der Disassemblierung zu springen. Warnungen weisen auf Lücken hin. Die Einstellung gilt nur für dieses Fenster und ändert den exportierten Quelltext nicht. Schalten Sie sie aus, um zur vorherigen Ansicht zurückzukehren.

Die Ansicht enthält auch den ursprünglichen Prolog und Epilog. In C und C++ steht vor Intel-Blöcken `__declspec(naked)`, vor GNU-Blöcken `__attribute__((naked))`. Rust verwendet `#[unsafe(naked)]` und `core::arch::naked_asm!`. In Go steht `naked` nur im Kommentarblock. Lässt sich auch nur eine Anweisung nicht in Go-Assemblersyntax darstellen, verwendet der ganze Block die angegebene native Syntax. So bleibt die Operandenreihenfolge einheitlich. Die Kennzeichnung `naked` gilt nur für die Anzeige. Sie belegt weder ein Attribut der ursprünglichen Funktion noch die Übersetzbarkeit des Textes.

Aufgelöste Namen von Aufrufzielen, Importen und Daten stehen als Kommentare neben den ursprünglichen Operanden. Anweisungen und Marken bleiben auch in Zeichenketten und im Go-Kommentar farbig. Kopiert wird nur der Text.

In **Nur Assembler** benennt ein direkter Sprung zu einer geprüften Anweisung dieser Liste eine lokale Marke, etwa loc_11EC5. Ein Doppelklick auf den Verweis oder Enter darauf führt zur Definition. Zurück kehrt zum Sprung zurück. Das Kopieren der Funktion schließt die Definitionen ein. Eine Auswahl kopiert nur den gewählten Text. GNU-Vorlagen verwenden lokale Namen, die mit .L beginnen. Rust verwendet gerichtete numerische Marken und behält den Adressnamen in einem Kommentar. Indirekte Sprünge, Aufrufe, Konstanten und ungeprüfte Ziele behalten ihre Operanden.

Im normalen Pseudocode bleibt bei Port- und MSR-Zugriffen der kurze C-Aufruf bearbeitbar. Lässt sich eine einzige passende Anweisung zuordnen, zeigt die Intel-Ansicht sie als Kommentar, etwa `value = __inbyte(port); /* in al, dx */`.

Das native HighC überspringt die optionale symbolische Ausdrucksvereinfachung standardmäßig; das Menü **Optimierung** des Quelltextfensters aktiviert sie, und **Symbolische Vereinfachung für alle Funktionen** macht sie zum Standard. C über LLVM verwendet standardmäßig Kontrollflussrekonstruktion und O2 und bietet außerdem O0, O1, O3 und eine benutzerdefinierte Passauswahl. Die CLI-Entsprechungen sind `--llvm-opt=O2`, `--llvm-control-flow=true` und `--symbolic-simplify`. Die Ansicht **LLVM IR** zeigt das angehobene IR mit zu SSA hochgestuften temporären Slots als eigenständiges Modul, das für sich les- und assemblierbar ist, und `neverd export --format ir --func` schreibt dasselbe Modul.

Zeichenketten werden standardmäßig in ASCII, UTF-8, UTF-16LE und UTF-32LE gefunden und C-Zeichenketten in den gängigen Codepages (windows-1252, GBK, Big5, Shift-JIS und EUC-KR) in einem Durchgang; **Optionen → Zeichenkettenliterale** wählt die Kodierungen, eine bevorzugte Codepage und die Mindestlänge. **Suchen → Zeichenkettenreferenzen** (Ctrl+Shift+F12 oder `strref [text]` in der Befehlszeile) listet jede Anweisung auf, die auf eine Zeichenkette verweist. **Hex-Ansicht-1** folgt dem Disassemblierungs-Cursor, und **Textkodierung** in ihrem Kontextmenü liest die Textspalte in einer anderen Kodierung.

**Importe**, **Exporte**, **Namen**, **Zeichenketten**, **Segmente** und **Lesezeichen** sind Auswahllisten mit Schnellfilter und sortierbaren Spalten; ein laufender Filter lässt sich abbrechen und fortsetzen. Der Sortierpfeil und seine Überschrift kennzeichnen die aktive Spalte. Nur klickbare Überschriften reagieren auf Überfahren und Drücken. **Zu beliebiger Stelle springen** (G) nimmt eine Adresse, einen Namen oder einen Ausdruck wie `main+0x10` entgegen und zeigt vorab, wohin Enter führt. Querverweise (X, Ctrl+X, Ctrl+J) listen Aufruf- (`p`), Sprung- (`j`), Lese- (`r`), Schreib- (`w`) und Offset-Verweise (`o`) aus dem Referenzindex des Workers auf. **Ansicht → Unteransichten öffnen → Typbibliotheken** (Shift+F11) listet die Systembibliotheken auf, deren Typen zu denen des Programms hinzukommen, und das Projekt behält die Auswahl in `libraries.json`. **Ansicht → Unteransichten öffnen → Aufrufpfade** findet Aufrufpfade zwischen Funktionen: Shift+F9 beginnt einen Pfad bei der Funktion unter dem Cursor, und Ctrl+Shift+F9 fügt den nächsten Zwischenpunkt hinzu. Die Befehlszeile des Ausgabefensters wertet Ausdrücke hexadezimal aus und führt `g`, `x`, `n`, `c`, `d`, `f`, `graph`, `hex`, `strref`, `analyze` und `save` aus; `help` listet sie auf.

## Links

Geben Sie im Filter **Lokale Typen** einen Namen ein; die Liste hebt den passenden Text hervor. Mit Nach oben, Nach unten, Page Up oder Page Down sehen Sie einen anderen Typ in der Vorschau, ohne den Filter zu verlassen. Tippen Sie weiter, um die Ergebnisse zu verfeinern, oder drücken Sie Tab, um in die Liste zu wechseln. Ein Filter ohne Treffer lässt die Spaltenbreiten unverändert, auch wenn Sie nur nach Herkunft filtern.

**Bearbeiten → Link kopieren** kopiert einen `neverd://`-Link auf die Stelle, die die fokussierte Ansicht zeigt (eine Adresse, eine Funktion oder Pseudocode-Zeile, eine Listenzeile oder einen lokalen Typ). Er hat die Form des IDA-Links, `neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`, mit der Adresse relativ zur Imagebasis und den führenden Ziffern des SHA-256 der Eingabe, damit NeverD Links auf einen anderen Build ablehnen kann. **Springen → Zu Link springen** folgt einem `neverd://`-Link oder einem IDA-Link `ida://`. `neverd-gui --list-instances` listet die laufenden Arbeitsumgebungen auf, `neverd-gui neverd://…` (oder `--link URL`) sendet einen Link an die Arbeitsumgebung, die sein Programm geöffnet hat, und `neverd-gui --register-link-handler` sorgt dafür, dass solche Links von überall so geöffnet werden. Die Server liegen im Laufzeitverzeichnis des Benutzers und lehnen Verbindungen anderer Benutzer ab.

## Tastatur

Die Standardbefehle folgen dem klassischen IDA-Schema plus F5, Tab und Ctrl+F5 des Dekompilers; **Optionen → Tastenkürzel** listet jeden Befehl mit seiner Taste auf. Einzeltasten-Kürzel gelten nur, solange eine Analyseansicht den Tastaturfokus hat.

| Taste | Aktion |
| --- | --- |
| G | Zu einer Adresse, einem Namen oder einem Ausdruck springen |
| Esc / Ctrl+Enter | Vorherige / nächste Position |
| Enter / Alt+Enter | Dem Operanden folgen / ihm in einer neuen Ansicht folgen |
| Space | Zwischen Graph- und Textansicht umschalten |
| F5 / Tab | Pseudocode öffnen / zwischen Disassemblierung und dem zuletzt verwendeten Codefenster wechseln |
| X / Ctrl+X / Ctrl+J | Verweise auf den Operanden / auf das Element / vom Element |
| N | Den Namen unter dem Cursor oder die Adresse umbenennen |
| P | An der Adresse eine Funktion erstellen |
| D / A / U | Das Element zu Daten / einer Zeichenkette / Bytes machen |
| T / Y | Den Operanden als Strukturoffset anzeigen / einen Typ festlegen |
| ; oder / | Den Kommentar an der aktuellen Adresse eingeben oder bearbeiten |
| Alt+M / Ctrl+M | Eine Position markieren / zu einer markierten Position springen |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | Text / Bytes suchen und wiederholen |
| Ctrl+Shift+Up / Ctrl+Shift+Down | Vorherige / nächste Funktion |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | Funktionen, Namen, Segmente, Zeichenketten |
| Ctrl+F | Schnellfilter in einer Liste; Text in einem Codefenster suchen |
| Ctrl+W | Das Projekt speichern |
| Ctrl+Shift+P | Befehlspalette |

Die Titelleiste zeigt zunächst „Befehlspalette“, nach dem Öffnen einer Datei deren Namen. Bei genügend Platz erscheint daneben das Tastenkürzel. Klicken Sie das Befehlszentrum an, oder wechseln Sie mit Tab dorthin und drücken Sie die Eingabetaste oder die Leertaste, um die Palette darunter zu öffnen. **Ctrl+Shift+P** öffnet die Palette über dem aktiven Bereich. In der Befehlspalette und der Tastenkürzelliste blättern Sie mit ↑, ↓, **Bild auf** und **Bild ab** durch die Treffer, ohne das Suchfeld zu verlassen.

In der Befehlspalette und der Tastenkürzelliste sind zwei nebeneinanderstehende Tastenbeschriftungen Alternativen. Zum Beispiel öffnet `;` oder `/` denselben Kommentareditor. In einem Dialog betätigt Return die Standardschaltfläche, meist **OK**, wie in IDA und unter Windows. **Bearbeiten → Kopieren** (Ctrl+C) kopiert die Auswahl des fokussierten Fensters und in einem Disassemblierungs- oder Codefenster ohne Auswahl das Wort unter dem Cursor. **Bearbeiten → Daten exportieren** (Shift+E) exportiert die ausgewählten Elemente oder Hex-Bytes als Hexadezimaltext, C-Zeichenkette oder C-Arrays. `scripts/compare_gui_with_ida.py --ida <installation>` prüft die Kürzeltabelle gegen eine IDA-Installation.

Unter **Suchen → In der Ansicht suchen** zeigt das Ausschalten von **Umlauf** den Hinweis auf Anfang oder Ende zusammen mit der Trefferposition. Ein Wechsel der Oberflächensprache aktualisiert den Hinweis an Ort und Stelle und lässt die Auswahl unverändert.

## Neue Datei laden

Eine Binärdatei ohne Projekt zeigt zuerst **Neue Datei laden**, wie IDA. Die Liste nennt jede Art, wie die Engine die Datei lesen kann, etwa `ELF64 for x86-64 (Shared object) [elf]` und `Portable executable for AMD64 (PE) [pe]`, mit `Binary file` zuletzt. Eine Zeile, die NeverD nicht laden kann, ist ausgegraut, mit dem Grund im Tooltip, und die erste ladbare Zeile ist ausgewählt. **Binary file** liest jede Datei als Code eines einzelnen Prozessors, wie Firmware und Speicherabbilder es brauchen: NeverD liest den Prozessor aus den Bytes mit statistischen Modellen von 28 Befehlssätzen, sagt, was die Bytes gezeigt haben, und überlässt Ihnen die Wahl, wenn sie nichts klären. **Imagebasis**, **Datei-Offset**, **Ladegröße** und **Einsprungpunkt** sind hexadezimal, und **Plattform**, standardmäßig **Aus dem Code erkennen**, wählt die Aufrufkonventionen und C-Typgrößen. Die Wahl wird in `load.json` gespeichert; die CLI übernimmt sie als `--loader binary --processor aarch64 --load-base 0x80000` (plus `--load-offset`, `--load-size`, `--load-entry` und `--platform`), und `neverd identify <input>` listet dieselben Zeilen auf. **Datei → Datei laden → Eingabedatei neu laden** liest die Eingabe über einen frischen Worker erneut und behält die gespeicherten Annotationen.

Ist ein Wert ungültig, markiert die Werkbank das erste zu korrigierende Feld und erklärt den Grund direkt unter den Feldern. Nach einem Formatwechsel und der Rückkehr bleiben die eingegebenen Werte erhalten.

Wählen Sie unter **Plugins → Pluginmanager… → Prozessor registrieren…** ein vertrauenswürdiges
[Architektur-Plugin](architecture-plugins.md) in Python. Das Skript kann bereits bei der Dateierkennung
im Analyseprozess mit Ihren Rechten laufen. Ohne Erkennung wählen Sie den Prozessor manuell.
Der Einstieg ist ein logischer PC, kein Dateioffset. In der Disassemblierung zeigt die **Leertaste**
den Graphen und **F5** den Pseudocode. Beides entfällt bei reinen Disassemblern.
Das Projekt merkt sich die Auswahl, installiert aber kein Skript.

Debuginformationen werden vor dem Laden der Datei angeboten, nur für eine neu geöffnete Eingabe, und das Projekt behält jede Antwort:

- Ein PE, der in seinem CodeView-Eintrag ein PDB nennt, fragt **PDB-Datei laden**. Liegt die passende Kopie woanders, stehen die beiden Pfade zum Vergleich untereinander. Zeigen Sie darauf, um einen gekürzten Pfad vollständig zu lesen. Die zugänglichen Beschreibungen der Antwortschaltflächen enthalten die vollständigen Pfade. **PDB laden** öffnet die passende lokale Kopie. Fehlt sie, ruft **PDB herunterladen** die Datei vom ersten Symbolserver im Suchpfad ab, der sie anbietet (`_NT_ALT_SYMBOL_PATH` und `_NT_SYMBOL_PATH`, standardmäßig der öffentliche Server von Microsoft) und sendet dabei nur Name und Build-Identität des PDB; die CLI verwendet `--symbol-path` und `--download-symbols`.
- Ein ELF- oder Mach-O-Image mit DWARF fragt **DWARF-Informationen gefunden**. Der Dialog nennt die Datei, die sie enthält, gefunden in der Reihenfolge von GDB (`.dSYM`, das Build-ID-Verzeichnis, `.gnu_debuglink` und getrennte `.debug`-Dateien); die CLI lehnt sie mit `--no-dwarf` ab.
- Eine Linker-MAP wird nur für ein Image geladen, das weder ein PDB noch DWARF beschreibt, nachdem **MAP-Datei gefunden** gefragt wurde; `--map`, `--no-map` und `--map-unchecked` steuern das. Bei einem anderen Build zeigt der Dialog beide Zeitstempel, die Lage des Abschnitts oder die Zahl der Funktionen außerhalb des Codes. **Ohne MAP** öffnet standardmäßig die Eingabedatei ohne diese Namen. **Trotzdem laden** übernimmt sie ungeprüft.
- Ein Image mit statischer Symboltabelle fragt zuerst **Symboltabelle gefunden**, da jeder irreführende Namen hineinschreiben kann; `--no-symtab` überspringt die Tabelle.

**Datei → Datei laden** lädt später eine **PDB-Datei**, **DWARF-Datei** oder **MAP-Datei** in das geöffnete Image, und **C-Headerdatei** (Ctrl+F9) öffnet den Editor für lokale Typen mit den Deklarationen eines Headers. Ein PE ohne CodeView-Identität kann ein gewähltes PDB nach Prüfungen von Maschinentyp und Sektionslayout für die Analyse bestätigen lassen, und `--pdb <file> --pdb-unverified` tut dasselbe auf der Befehlszeile.

## Projekt speichern und teilen

Das Projekt einer Binärdatei ist ein Ordner neben ihr, benannt nach ihr: `ls` hat sein Projekt in `ls.neverd/`. Umbenennungen, Funktionsänderungen, Datenelemente, Operandenformate, Codeänderungen, lokale Typen, Lesezeichen, Debugdateien und Typbibliotheken werden beim Anlegen geschrieben, während Kommentare bis **Datei → Speichern** (Ctrl+W) vorgemerkt bleiben. Der Ordner enthält pro Änderungsart eine JSON-Tabelle (`project.json`, `annotations.json`, `renames.json`, `functions.json`, `items.json`, `operands.json`, `code.json`, `types.json`, `load.json`, `bookmarks.json`, `debug.json` und `libraries.json`), eigene `.gitignore` und `.gitattributes` sowie ein Verzeichnis `local/` mit dem Rückgängig-Verlauf, dem Journal, dem Desktop und der Schreibsperre jedes Benutzers, das außerhalb der Versionskontrolle bleibt. Tabellen werden mit sortierten Schlüsseln und nach Adresse geordneten Zeilen geschrieben, sodass ein Diff nur die Änderungen zeigt. `project.json` hält Name, Größe und SHA-256 der Binärdatei fest, und ein mit einem anderen Build geöffnetes Projekt meldet das im Ausgabefenster.

Ein Team teilt den Ordner über git, ohne Projektserver. Führen Sie `neverd setup-git` einmal in jedem Klon aus: Es konfiguriert den Merge-Treiber `neverd merge-project`, der jede Tabelle zeilen- und feldweise zusammenführt, sodass Änderungen an verschiedenen Adressen nie kollidieren und nur eine Zeile, die beide Seiten unterschiedlich geändert haben, als Konflikt markiert wird. Die Arbeitsumgebung überwacht den Ordner und lädt Änderungen, die git oder ein anderes Werkzeug während des Betriebs vornimmt. Skripte und KI-Agenten können die JSON-Dateien direkt bearbeiten oder die CLI (`neverd annotate`, `rename`, `function-edits`, `items`, `operands`, `bookmarks`) nutzen, solange keine Arbeitsumgebung das Projekt hält, oder die MCP-Verbindung der Arbeitsumgebung, solange eine es hält.

## Datenbanken

**Datei → Datenbank packen** schreibt das Projekt und seine Binärdatei in eine einzige SQLite-Datei, `ls.nddb` für `ls`, und speichert zuvor vorgemerkte Kommentare; jedes Packen ist eine Transaktion, sodass eine Datenbank nie halb geschrieben zurückbleibt. Öffnen Sie eine `.nddb`-Datei direkt, um ein Projekt überall fortzusetzen, auch ohne die ursprüngliche Binärdatei: Die Eingabe wird in ein Arbeitsverzeichnis entpackt und gegen ihren SHA-256 geprüft, und **Datei → Speichern** schreibt Änderungen zurück in die Datenbank und fragt zuvor, falls sich das Projekt darin inzwischen geändert hat. Eine Binärdatei in einem Ordner, in den Sie nicht schreiben können, etwa `/usr/bin`, öffnet sich trotzdem, wobei Datenbank, Kommentardateien und Schreibsperre im Datenverzeichnis des Benutzers liegen. Jede Datenbank trägt die SQLite-Anwendungs-ID `NDDB`, sodass auch eine umbenannte noch geöffnet wird, und die SQLite-Datei einer anderen Anwendung wird nie gelesen oder geschrieben.

## Änderungen, Verlauf und Analyse

Kommentare werden vorgemerkt und ausdrücklich gespeichert, während Umbenennungen, Funktionsänderungen und Datenelemente sofort übernommen werden. Beim Öffnen einer anderen Datei, beim Neustart des Workers oder beim Beenden mit ungespeicherten Änderungen werden Speichern, Verwerfen und Abbrechen angeboten. Befehle für Annotationen, Umbenennungen, Funktionsänderungen und Datenelemente haben einen begrenzten, an den Eingabe-Hash gebundenen Rückgängig- und Wiederholen-Verlauf, ein Write-Ahead-Journal stellt ein unterbrochenes Speichern wieder her, und ein Worker besitzt eine schreibbare Eingabe über eine beratende Sperre des Betriebssystems.

- **Bearbeiten → Funktionen → Funktion erstellen** (P) beginnt an der Cursorposition eine Funktion, und **Funktion löschen** behandelt sie nicht mehr als Funktion; **Funktion bearbeiten** (Alt+P) öffnet den IDA-Dialog mit Name, Farbe und **Kehrt nicht zurück**. Die Änderungen stehen in `functions.json`, die auch `neverd function-edits <input>` liest und schreibt.
- **Bearbeiten → Umbenennen** (N) benennt jede Adresse so, wie Listing und Pseudocode sie zeigen. Ein Name enthält keine Leerzeichen und ist nie ein automatischer Name wie `sub_1234`. Namen stehen in `renames.json`, und `neverd rename <input> --addr <address> --to <name>` schreibt sie.
- **Bearbeiten → Code** (C) definiert native Anweisungen ab dem ausgewählten Byte bis zum Ende eines Basisblocks, **Daten** (D) wechselt zyklisch zwischen Byte, Word, Dword und Qword, **Zeichenkette** (A) macht die dortige Zeichenkette zu einem Element, und **Definition aufheben** (U) zeigt die Bytes wieder als Bytes. Elemente stehen in `items.json` (`neverd items <input> --data <address> --size 4`).
- **Bearbeiten → Operandentyp** zeigt die Zahl eines Operanden hexadezimal (Q), dezimal (H), binär (B), als Zeichen (R), als Offset (O), mit geändertem Vorzeichen (`_`) oder bitweise negiert (`~`) an. **Strukturoffset** (T) ordnet die lokalen Typen nach den Zugriffen, die die Funktion über denselben Zeiger vornimmt, und wendet das Mitglied auf jede Anweisung an, die es verwendet.
- **Bearbeiten → Typ festlegen** (Y) gibt einer Funktion, einem Parameter, einer lokalen oder globalen Variablen eine C-Deklaration aus den lokalen Typen des Programms, die beim Tippen geprüft wird. Die Pseudocode-Menüs bieten außerdem **Variable aufteilen**, **Einer Variablen zuordnen** und **Variablenzuordnung aufheben**. Jede Änderung ist ein Rückgängig-Schritt, und Typzusicherungen stehen in `code.json`.

Das Öffnen einer Datei startet nie die Gesamtprogrammanalyse: Listing, Funktionsliste, Referenzen und Graph stammen vom Loader und von der Arbeit pro Funktion, und der Leerlauf-Worker ergänzt die vom Detektor gefundenen Funktionen und baut dann den Referenzindex parallel auf. **Optionen → Analyse → Gesamtprogrammanalyse** führt bei Bedarf die vollständige Pipeline aus und fügt dem Listing wiederhergestellte Switch-Sprungtabellen hinzu. Ist die Analyse im Leerlauf aktiviert, rendert der erste Analyse-Worker außerdem Pseudocode vor Ihrem ersten Besuch, beginnend mit der kleinsten Funktion, und legt kompakten Text in `local/render-ahead` und Listing-Fakten in `local/listing-facts` ab, die Sie jederzeit löschen können.

## Typen an Aufrufstellen

HighC verfolgt Record-Zeiger über lokale Kopien, private Stack-Sicherungen und Verzweigungszusammenführungen, sodass Mitgliedszugriffe ihre Feldnamen behalten, wenn sich die Pfade über den Typ einig sind. Bei gewöhnlichen primären Itanium-vtables in ELF und Mach-O identifizieren ein typisierter Empfänger und validierte relozierte Slots die deklarierte virtuelle Methode: Der Aufruf zeigt einen `virtual`-Kommentar und erhält `vcall`- und `vslot`-Referenzen. Diese beschreiben die Deklaration des statischen Typs und beweisen nicht das Überschreibungsziel zur Laufzeit. Setzen Sie in **Pseudocode** oder **LLVM C** den Cursor auf eine Aufrufzeile und wählen Sie **Aufruftyp festlegen**: Geben Sie eine vollständige C-Deklaration wie `int log(const char *format, ...);` ein und listen Sie die tatsächlichen nachfolgenden Typen auf, einen pro Zeile. Der Prototyp gilt für diesen Aufruf in beiden C-Ansichten. Die Funktion akzeptiert skalare und Zeiger-C-ABIs auf x64 und AArch64 für PE, ELF und Mach-O, und ein nicht bewiesener Registerwert, ein ausgehender Stack-Schreibzugriff oder ein variadischer Gleitkommaträger lässt die Änderung ablehnen, ohne ein Argument zu erfinden.

## Sprachen, Abfragen und MCP

Die Oberfläche startet auf Englisch und enthält alle 11 Projektsprachen; **Optionen → Sprache** schaltet sofort um, ohne die Analyse neu zu laden, und Arabisch spiegelt den Fensterrahmen, während Code und Adressen von links nach rechts bleiben. **Optionen → Allgemein** wählt das Design (Dark+, Light+, Dunkel mit hohem Kontrast, Hell mit hohem Kontrast oder System, das dem hellen oder dunklen Modus des Desktops und dessen Hochkontrast-Einstellung folgt).

Ein Sprachwechsel aktualisiert die geöffnete F5-Symbolleiste, den Status, eingeklappte Zusammenfassungen, den Schnellstart und den Sprungdialog an Ort und Stelle und behält Ansicht, Auswahl und eingegebenen Text. Wird der F5-Bereich schmaler, verschwinden zuerst die Schaltflächenbeschriftungen; Symbole und Kurzinfos bleiben. Passen auch die Symbole nicht, rutschen die Schaltflächen unter die Ansichtsauswahl. Ein breiterer Bereich bringt die Beschriftungen zurück.

**Ansicht → Unteransichten öffnen → Analyseabfragen** führt die eingebauten Abfragen zu Image-Metadaten, Funktionen und Zeichenketten aus. Die Ergebnisse verwenden die Codeschrift der Arbeitsumgebung. Eine Größenänderung behält die Textauswahl. **Abfragen importieren** fügt schreibgeschützte Abfragedefinitionen aus einer versionierten JSON-Datei hinzu; sie können keine Skripte ausführen (das Manifestschema steht im [Worker-Protokoll](../../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests)). Die CLI bietet dieselben Kategorien, jeweils mit `--json`:

Der Fokus liegt zunächst auf der Abfrageliste. Mit den Pfeiltasten wählen Sie eine Abfrage aus. Die Liste wird bei genügend Platz breiter, damit die Befehle sichtbar sind. Ziehen Sie die Trennlinie, um die Breite selbst zu wählen.

| Abfrageoperation | CLI-Beispiel |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

Um eine Abfrage wiederzuverwenden, speichern Sie ihren Befehl und ihre Optionen in einer Textargumentdatei wie `functions.args`:

```text
funcs
--json
```

Führen Sie sie mit `neverd @functions.args binary` auf einer beliebigen Eingabe aus. **Ansicht → Unteransichten öffnen → MCP-Verbindungen** startet Verbindungen nur auf Anforderung: lokale stdio-Programme mit expliziter Argumentliste und Streamable HTTP mit TLS-Prüfung, optionalen Bearer-Zugangsdaten und einer eigenen CA-Datei. MCP ist hier ein Interoperabilitätsclient, kein Modellanbieter. Der eigene native MCP-Server von NeverD, `neverd-mcp`, spricht das zeilenweise JSON-RPC von MCP 2025-11-25 und führt die Engine in einem eigenen Prozess aus:

```sh
neverd-mcp --file /absolute/path/to/binary
```

Um das geöffnete GUI-Projekt zu teilen, aktivieren Sie in den MCP-Verbindungen die Sitzungsfreigabe und verbinden Sie sich mit ihrer Zugangsdatendatei:

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

Die Verbindung fragt denselben Worker und dieselbe Revision ab, startet nie einen weiteren Projekt-Writer und endet, wenn die Freigabe oder die GUI schließt oder sich das Projekt ändert. Siehe die [MCP-Details](../../tools/neverd-mcp/README.md).

## Paketierung und Qualifizierung

`cmake --install build-gui --prefix dist` ruft das Deploy-Skript von Qt für die Widgets-, Svg- und Sql-Plugins auf, und die passende Engine samt Abhängigkeiten muss in einem verteilbaren Paket enthalten sein. Unter macOS lässt sich ein ad hoc signiertes Entwicklungs-Bundle erstellen:

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

Dies ist eine Entwicklungsanwendung, kein notarisiertes Release. Testen Sie vor einer öffentlichen Veröffentlichung native Dialoge, IME, Barrierefreiheit, Bildschirme mit gemischter DPI und Plattformpaketierung auf jeder Zielplattform, da Offscreen-Tests sie nicht belegen. `--startup-benchmark` schreibt Startmeilensteine vom Einstieg in main bis zum ersten gezeichneten Listing (siehe das [Benchmark-Harness](../../tools/neverd-gui/benchmarks/README.md)). Siehe den [Paketierungsleitfaden](../../tools/neverd-gui/PACKAGING.md) für Abhängigkeits- und Lizenzeingaben und den [Qualifizierungsnachweis](gui-qualification.md) für gemessene Belege und verbleibende Release-Kriterien.

## Interaktive Byte-Patches

Drücken Sie **J** in einer Analyseansicht oder in Hex, um Patch zu öffnen; eine zweite Taste wählt die Aktion: J (NOP), A (assemblieren), B (Bytes), F (einen ausgewählten Anweisungsbereich füllen), G (immer verzweigen), N (nie verzweigen), I (invertieren), S (Aufruf überspringen), K (mit Rückgabewert überspringen), C (Immediate), W (Funktion umschreiben), R (wiederherstellen), P (gepatchte Bytes) und E (exportieren). Dieselben Aktionen erscheinen unter **Bearbeiten → Patch** und im Kontextmenü. In Disassemblierung und Hex wendet **JJ** sofort NOP an, **JG**, **JN**, **JI** und **JS** wenden ihre Einzelanweisungsänderung nach Prüfung durch die Engine an, und Ctrl+Z und Ctrl+Shift+Z machen sie rückgängig und stellen sie wieder her. Assembler-Änderungen zeigen eine Live-Vorschau der Kodierung in Intel- oder AT&T-Syntax und füllen kürzere Kodierungen mit NOPs auf; in Hex bearbeitet **F2** das aktuelle Byte.

Gepatchte Listing-Zeilen tragen eine Markierung und eine Tönung, gepatchte Hex-Bytes sind unterstrichen; **Ctrl+Alt+P** öffnet die Tabelle **Gepatchte Bytes**, und **Ausgabe** hält jede übernommene Änderung fest. Die Eingabedatei bleibt unverändert, und das Overlay liegt in `patches.json`. **Funktion in C umschreiben** kompiliert einen Ersatz mit clang, NeverC oder GCC zu einer neuen Binärdatei und einem Beleg. **Gepatchte Binärdatei erzeugen** spielt das Overlay aus der unveränderlichen Eingabe in eine neue Datei ein, lehnt vorhandene Ziele ab, berechnet PE-Prüfsummen neu und entfernt Codesignaturen nur auf ausdrückliche Anforderung. Die CLI zeigt Byte-Patches vorab an, wendet sie an, macht sie rückgängig und exportiert sie:

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python stellt `preview_byte_patch`, `apply_byte_patch`, `revert_byte_patch`, `byte_patches`, `save_byte_patches`, `load_byte_patches`, `assemble` und `export_byte_patches` bereit.

## Externe Prozess-Plugins

**Plugins → Pluginmanager** importiert ein Prozessmanifest, ändert die gespeicherte Aktivierung, wiederholt die Aktivierung, zeigt Diagnosen an und deinstalliert Registrierungen. Befehle und Aufgabenverlauf sind nach Plugin-Name und stabiler ID gruppiert, und Provider laufen außerhalb der GUI, sodass ihre Aufgabenlaufzeit das Schließen des Aufgabenbereichs überlebt. Siehe [GUI-Prozess-Plugins](gui-plugins.md), [NPH](plugin-host.md) und die [unabhängigen SDK-Beispiele](process-plugin-sdk.md).

Siehe [Stackrahmen-Korrekturen](../gui-stack-frame.md) und [Arrays, Ausrichtung und Enum-Operanden](../gui-data-presentation.md).

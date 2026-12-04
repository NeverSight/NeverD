**Sprachen**: [English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← Dokumentationsindex](README.md)

# Offline-Webanalyse

> Diese Seite fasst den [englischen Leitfaden](../web-analysis.md) zusammen; die vollständige Befehlsliste, die Aufrufabfolgen, die Regeln der einzelnen Profile und die Grenztabellen bleiben dort.

Der Befehl `neverd web` und die unabhängige C-API prüfen zugelassene Dateien, ohne sie auszuführen. Sie bieten ein unveränderliches Artefaktinventar, Abfragen zu JavaScript-Syntax und lexikalischen Bindungen, begrenzte Primitivwerte, konservative Effekt-Metadaten, Umschreibungs-Quittungen, Modul-Evidenz, Bundle-Partitionen, geprüfte Quelltextansichten und die Dekodierung von Source-Maps. Die Profile [Bun](web-bun-profile.md), [ASAR](web-asar-profile.md) und [HTML](web-html-profile.md) speisen Quelltext, Assets, Maps und Caches in dieselbe Analyse-API ein. Die breitere Arbeit zu JavaScript, Paketen, Desktop und Protokollen ist noch im Gange; siehe das [Implementierungsregister](../web-analysis-implementation.md) und die [Unterstützungsmatrix](../web-support-matrix.md).

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

Der englische Leitfaden listet alle Befehlsformen auf, auch die für Pakete, Archive, Desktop, Bun, ASAR, HTML und nativen Code. Erfolgreiche Befehle geben zeilenweise getrenntes JSON aus, und ein Quelltextbefehl mit abgelehnter Syntax gibt die Diagnosezusammenfassung aus und liefert einen Exit-Status ungleich null. Die gewöhnliche Ausgabe enthält Identitäten, Hashes, Größen, Syntaxarten und Positionen; Pfade, Bezeichner, Literalwerte, Map-URLs und eingebetteter Quelltext fehlen unter `metadata-only-v1`. Der ausdrückliche Befehl `view` gibt eine strukturelle Anzeigeprojektion aus, in der Labels an die Stelle von Namen, Werten und Kommentaren treten, niemals ausführbares umgewandeltes JavaScript. Der separate Befehl `bun-export` legt Roh-Quelltext und Namen ausdrücklich in einem neuen lokalen Verzeichnis offen (siehe [lokaler Bun-Export](web-bun-profile.md)).

`rewrite` und `bun-rewrite` analysieren einen ausdrücklich gewählten primitiven oder lexikalischen Umbenennungsdurchlauf und geben nur Metadaten aus. `rewrite-export` und `bun-rewrite-export` verlangen genau diese Vorschau-Quittung und ein neues lokales Verzeichnis, und kein Roh-Kandidat wird über den Worker oder MCP offengelegt. Lokale Ersetzungsprüfungen belegen weder die Äquivalenz des Gesamtprogramms noch bei Quelltext-Reflexion. Siehe das [Profil für primitive Umschreibungen](web-source-rewrite-profile.md), das [Profil für lexikalische Umbenennung](../web-scope-rename-profile.md) und das [Profil für boolesche Verzweigungen](../web-boolean-branches-profile.md).

Der gesamte Analyse- und Adaptercode ist C++, und das JavaScript-Parsing bettet eine festgelegte Teilmenge des Hermes-Parsers/AST ein. Es gibt keine JavaScript-VM, keine Auswertung des Ziels, keine Paketinstallation, kein Laden von Plugins, keinen Analyzer als Unterprozess und keine automatische Auflösung von Netzwerk oder Dateien. Eingabebytes sind Daten, auch `eval`, `require`, Importe, Source-Map-Verweise und ausführbare Konfigurationsdateien.

Weitere Profile mit jeweils eigenen Grenzen behandeln [Streams](../web-stream-profile.md), [Schnittstellen](../web-interface-profile.md), [Pakete](../web-package-profile.md), [Advisories](../web-package-advisory-profile.md), [Bewertung und Review](../web-package-assessment-profile.md), [Attestierungs-Metadaten](../web-package-attestation-profile.md), [Archive und Integrität](../web-package-archive-profile.md), [ZIP32](../web-zip-profile.md), [Desktop-Manifeste](../web-desktop-manifest-profile.md), [Installationsspur](../web-package-install-profile.md), [Verhaltensvergleich](../web-package-behavior-diff-profile.md), [Syntaxmerkmale des Clients](../web-client-feature-profile.md), [Konfigurationsdateien](../web-configuration-file-profile.md) und den [Web-MCP-Adapter](../web-mcp-profile.md). Keines davon installiert Pakete oder startet eine Anwendung, Erweiterung, Laufzeit oder native Hilfsprogramme, und keines fällt ein Urteil über Harmlosigkeit, Herausgeber oder Sicherheit.

## SDK-Lebenszyklus

Binden Sie [`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h) ausdrücklich ein. Das opake `neverd_web_session_t` ist unabhängig von der nativen Binärsitzung, und zurückgegebene Zeichenketten werden mit `neverd_free_string()` freigegeben. Für diesen Bereich wird keine Python-Anbindung beansprucht. Der C++-Worker bietet dieselben Operationen mit dem Präfix `web_` und hält Web- und nativen Projektzustand getrennt (siehe das [Worker-Protokoll](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)).

1. Erstellen Sie eine Sitzung und prüfen Sie `neverd_web_capabilities_json()`.
2. Zeigen Sie eine ausdrücklich gewählte Datei oder ein Verzeichnis in der Vorschau an; nicht leere Optionen erfordern `schema_version: 1`.
3. Bestätigen Sie das Vorschau-Token; der Reader erfasst die Eingabe erneut und vergleicht vor der Veröffentlichung die Snapshot-Identität.
4. Fragen Sie Artefaktseiten mit der exakten Revision als Dezimalzeichenfolge ab und übergeben Sie eine Artefakt-ID mit ausdrücklichem Quelltexttyp an `source_analyze` oder eine Map-Artefakt-ID an `source_map_analyze`.
5. Führen Sie `source_bindings_analyze`, `source_semantics_analyze`, `source_modules_analyze` oder `source_bundles_analyze` für einen analysierten Quelltext aus und lesen Sie deren Datensätze seitenweise zu je 1–512 Einträgen.
6. Zur Quelltextansicht zeigen Sie eine Richtlinie in der Vorschau an, prüfen ihre Bereichsmetadaten, bestätigen ihr Token und lesen begrenzte Textblöcke.
7. Geben Sie jede zurückgegebene Antwort frei und zerstören Sie die Sitzung, sobald ausstehende Aufrufe beendet sind.

Sitzungsaufrufe sind synchron und serialisiert, und es gibt keine aktive Abbruchoperation. Ein Allokations-Hook des Parsers begrenzt dessen Arena und prüft eine kooperative Frist, doch es gibt keine RSS-Grenze für den gesamten Prozess. Alle Caches sind auf die veröffentlichte Revision begrenzt und werden bei erfolgreichem Import geleert.

## Geprüfte Quelltextansichten

`javascript-source-view-v1` behält standardmäßig nur feste Syntax und ASCII-Leerraum bei und ersetzt Bezeichner, Literale, Kommentare und Hashbangs. Die Labels `binding_N` sind Anzeige-Aliasse, keine semantikerhaltenden Umbenennungen, und Struktur, Anzahlen, Positionen und Hashes bleiben sichtbar, weshalb dies keine Anonymitätsgarantie ist. Die Operationen `source_view_preview`, `source_view_records`, `source_view_commit` und `source_view_chunk` gibt es auch als Worker-Operationen: Eine Vorschau liefert nur Metadaten und ein Token, jeder Bestätigungsversuch verbraucht den ausstehenden Kandidaten, und nur ein korrektes Token veröffentlicht ihn.

Um Originalbereiche lokal offenzulegen, übergeben Sie eine Schema-1-Richtlinie mit `locally_reviewed: true` und `reviewed_ranges` (bis zu 64 nicht überlappende Bereiche aus vollständigen lexikalischen oder Layout-Regionen). Die Vorschau legt nichts offen, und anschließend ist eine Bestätigung nötig. Das SDK behandelt die lokale Prüfung als **Behauptung des Aufrufers**, nicht als Beleg für die Zustimmung eines Menschen oder die Erlaubnis, diesen Text an ein Modell oder einen Netzwerkdienst zu senden. Zurückgegebener Text ist mit `untrusted_target_source` markiert und muss inerte Daten bleiben, und die CLI verwendet nur die strukturelle Standardrichtlinie.

## Quelltextnavigation und Speicheranker

`source_navigation_analyze` baut den begrenzten Index `javascript-source-navigation-v1` auf, und `source_navigation_records` blättert durch `functions`, `calls`, `references`, `features`, `desktop_bridges`, `config_merges` und `config_files`. Jede Zeile behält ihre AST-Identität und ihren ursprünglichen UTF-8-Byte-Bereich. Einschluss beschreibt Quelltextsyntax, nicht Aktivierung zur Laufzeit, und Datensätze führen ausdrücklich `runtime_target: not_proven` und `runtime_call_graph: not_analyzed`.

`source_anchor` liefert nur Metadaten: nullbasierte Zeilen und UTF-16-Spalten, den ursprünglichen Speicher und eine optionale Projektion in eine bestätigte Ansicht. Endpunkte müssen auf UTF-8-Skalar- und CRLF-Grenzen fallen, und es wird weder eine Source-Map-Zuordnung noch die Echtheit des Erstellers daraus abgeleitet.

| Speicherzuordnung | Bedeutung |
|---|---|
| `byte_identity` | Exakte Bytes im ursprünglich zugelassenen Quelltext, in einem verfügbaren ASAR-Mitglied oder in einem als UTF-8 validierten Bun-Client-Mitglied |
| `unicode_boundary_conversion` | Exakter Originalbereich mit demselben Latin-1/UTF-16LE-Decoder wie bei der Bun-Quelltextextraktion |
| `containing_compressed_frame` | Vollständiger Zstd-Frame einer Bun-Source-Map; es gibt keinen komprimierten Offset pro Zeichen |
| `encoded_member_not_located` | Ein dekodiertes JSON-Mitglied `sourcesContent`; rohe kodierte Offsets sind null |

Die Befehle `bun-navigate`, `bun-view` und `bun-anchor` wählen einen expliziten nullbasierten Modulindex und Quelltexttyp in derselben In-Process-Pipeline, ohne temporäre Datei oder externen Extraktor.

## Electron-Evidenz

Electron-Manifest- und Quelltextabfragen (`electron-manifest`, `electron-source`, `asar-electron`, `bun-electron`) sind unabhängige Nutzer, die nur Metadaten verarbeiten. Namen im Quelltext authentifizieren keine APIs, und Laufzeit-Routing, Prozessrollen und die Abdeckung der gesamten Anwendung bleiben unbewiesen. Befehle, Grenzen und Ablehnungsfälle stehen im [Electron-Profil](web-electron-profile.md).

## Explizite native Übergabe

`native_open` wählt ein ursprüngliches Datei-Vorkommen, eine extrahierte Bun-Asset-Region oder ein verfügbares ASAR-Mitglied aus. Eine Bun-Laufzeit muss als ihr gesamter ursprünglicher Container gewählt werden, denn native Präfixe, JSC-Caches, kodierter Quelltext und Map-Regionen sind keine unabhängigen nativen Images. Die gewählten Bytes werden aus dem unveränderlichen Spool in einen begrenzten nativen Eingabepuffer kopiert (auf 256 MiB begrenzt), und das vollständige SHA-256 wird gegen das erfasste Vorkommen geprüft; kein Hostpfad wird erneut geöffnet. Universal-Mach-O wird abgelehnt, bis sich ein Slice ausdrücklich wählen lässt.

Die C-ABI gibt eine neue, besessene `neverd_session_t` zurück, die mit `neverd_session_destroy` zerstört wird. `native_metadata` meldet Herkunft und Anzahlen ohne Namen oder rohe Zeichenketten, und `native_analyze` führt ausdrücklich die vorhandene statische native Pipeline aus, deren `pipeline_status` von der Abdeckung der gesamten Anwendung getrennt ist. Snapshot-gestützte native Sitzungen haben keinen Dateipfad, daher scheitern pfadabhängige Annotationspersistenz und Binär-Patching ausdrücklich. Die Befehle `native`, `bun-native` und `asar-native` laden und berichten nur, und ihre `-analyze`-Varianten fordern die statische Analyse an. Abfragen des nativen SDK können ursprüngliche Symbole und Zeichenketten offenlegen, daher müssen Aufrufer ihre eigene Offenlegungsrichtlinie anwenden.

## Speicherung der Originalbytes

POSIX-Importe werden pro Snapshot in einen privaten temporären Spool gestreamt, exklusiv mit Modus `0600` angelegt und vor dem Kopieren der Zielbytes entlinkt. Kein temporärer Pfad und kein Deskriptor wird offengelegt, und Originalbyte-Ausschnitte halten ihren Speicher am Leben, sodass spätere Bearbeitung, Ersetzung oder Löschung die Evidenz nicht verändern kann. Standard- und Höchstgrenzen sind 512 MiB pro Snapshot und 256 MiB pro ursprünglichem Mitglied, und eine Sitzung hält höchstens 1 GiB an Originalbytes. Der Snapshot ist flüchtig, weder ein Export noch ein dauerhaftes Evidenzarchiv. Windows implementiert den Reader `windows-ntfs-handle-v1` für lokales festes NTFS, verfolgt in der [Windows-Produktlinie](../web-windows-product.md).

## Lexikalische Bindungen und Effekte

Das Bindungsprofil löst Deklarationsidentitäten über Script-, Modul-, CommonJS-, Funktions-, Block-, Schleifen-, catch-, switch- und Klassen-Scopes auf. `lexical_binding` verknüpft ein Bezeichnervorkommen mit einer Deklarationsfamilie und beweist weder Laufzeitwert noch Initialisierung oder Erreichbarkeit, und `external` bedeutet nur, dass der Name im gelieferten Quelltext fehlt. Die Suche mit `with` und mögliche Deklarationen eines direkten eval ergeben dynamische Klassifikationen. Unbekannte Knotensemantik oder ein Budgetfehler veröffentlicht keinen Teilgraphen, und der Bindungsstatus `ok` ist keine Erlaubnis, den Quelltext umzuschreiben.

`javascript-primitive-values-v1` wertet eine begrenzte Whitelist aus Literalen und primitiven Operationen aus; Bezeichner, Eigenschaften, Aufrufe und Objekte werden nicht ausgewertet, und die Werte bleiben privat. `would_throw` beschreibt die Auswertung dieses Knotens, nicht den Beweis, dass die Ausführung ihn erreicht. `javascript-conservative-effects-v1` meldet mögliche Effekte der sofortigen Auswertung getrennt von verzögerten Funktionskörpern, ist kein Aufrufgraph und nennt stets `authorizes_source_rewrites: false`. Bei diesen Analysen liefert die CLI 0 für abgeschlossene oder teilweise Ergebnisse und 1, wenn die Analyse nicht verfügbar, nicht unterstützt oder erschöpft ist.

## Module, Bundles und Source-Maps

`javascript-module-evidence-v1` erfasst statische ESM-Importe, Exporte, Re-Exporte, dynamische Import-Ausdrücke und syntaktische Kandidaten `require(...)` / `require.resolve(...)` mit ihren ursprünglichen Byte-Bereichen, und keine Anfrage belegt Ausführung oder Erreichbarkeit. `admitted-relative-file-v1` vergleicht nur literale statische ESM-Spezifizierer `./` oder `../` mit exakten, groß-/kleinschreibungsabhängigen Namen, die bereits in einem Verzeichnis-Snapshot erfasst wurden. Ein Treffer ist ein `exact_admitted_file_candidate` mit `runtime_target_verified: false`, was weder Loader-Konfiguration noch erfolgreiches Linken belegt. Für HTML-Inline-Quelltext wendet `html-inline-module-file-candidates-v2` den Dokument- und Basiskontext an (siehe den [HTML-Vertrag](web-html-profile.md)).

`webpack5-basic-loader-v1` erkennt eine anonyme, synchrone IIFE auf oberster Ebene mit einem Tabellen-, Cache- und Loader-Präfix, abgeglichen als Syntaxbaum. Abfangen, `.call`-Dispatch, geteilte Chunks und allgemeine Minifier-Umschreibungen liegen außerhalb des Profils. Fabrikdatensätze sind Partitionen der unveränderten geparsten Einheit mit ursprünglichen Byte-Bereichen und SHA-256-Digests und erfinden weder Dateinamen noch ausführbare Module. Kein Bundle-Ergebnis erlaubt ein Umschreiben des Quelltexts oder authentifiziert einen Ersteller.

Der Source-Map-Decoder folgt der zugelassenen Teilmenge von [ECMA-426](https://tc39.es/ecma426/): einfache Maps der Version 3 und begrenzte Inline-Indexabschnitte. Externe Abschnitts-URLs werden abgelehnt, und `sourceRoot`, `file`, `sources` und Namen autorisieren nie E/A. Das Dekodieren einer Map belegt nur ihr zugelassenes Format: `source_map_lookup` nimmt eine ausdrückliche ID des erzeugten Quelltexts und eine Byte-Position an, und die Zuordnung bleibt eine `caller_assertion` mit `provenance_verified: false`.

## Build und Qualifizierung

`NEVERD_ENABLE_WEB_ANALYSIS` steuert das Backend und seine Unteroption `NEVERD_ENABLE_WEB_JAVASCRIPT` den eingebetteten Parser; bei Deaktivierung behält die C-API nicht verfügbare Stubs. `NEVERD_ENABLE_WEB_ASAR` erfordert zusätzlich eine vorbereitete ICU4C-77.1-Installation mit Unicode-16.0-Daten und hat keinen Fallback auf externe Werkzeuge.

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

Die SDK-Tests starten die C++-CLI mit einem unbrauchbaren `PATH`, führen Zielcode aus, der nie laufen darf, und prüfen, dass sensible Canary-Werte nicht in die gewöhnliche Ausgabe gelangen. Sie qualifizieren nicht jeden Host, Container, jedes Syntaxmerkmal oder jede Ressourcengrenze; Grenzen siehe die [Unterstützungsmatrix](../web-support-matrix.md).

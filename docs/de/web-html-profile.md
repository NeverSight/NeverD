**Sprachen**: [English](../web-html-profile.md) | [简体中文](../zh-CN/web-html-profile.md) | [繁體中文](../zh-TW/web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](../ko/web-html-profile.md) | [Français](../fr/web-html-profile.md) | [Deutsch](web-html-profile.md) | [Español](../es/web-html-profile.md) | [Italiano](../it/web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← Dokumentationsindex](README.md)

# Skriptkandidaten im erfassten HTML

> Diese Seite fasst den [englischen Leitfaden](../web-html-profile.md) zusammen; die vollständige Budgettabelle und das Testinventar bleiben dort.

`html-utf8-script-candidates-v1` ist ein begrenzter C++-Quelltext-Scanner für ausdrücklich ausgewähltes erfasstes HTML. Er inventarisiert Skript- und Base-Deklarationen, vergleicht lokale Referenzen mit erfassten Vorkommen und reicht zulässige Inline-Bytebereiche an die vorhandenen JavaScript-Quelltext-APIs weiter. Er baut nie ein DOM auf, ruft keine URL ab, startet weder Browser noch Werkzeug und führt keinen Zielcode aus; erfolgreiche Inventar- und Verknüpfungszusammenfassungen bleiben `partial`.

## Vertrag für Quelle und Kontext

Der Aufrufer wählt ein UTF-8-Profil, denn gültige Bytes allein legen die Kodierungswahl eines Browsers nicht fest. NUL, ungültiges UTF-8, widersprüchliche Charset-Deklarationen und veraltete Deklarationen mit `http-equiv=content-type` lassen das Dokument ablehnen; Kodierungserkennung, Transkodierung und Vorverarbeitung der Eingabe werden nicht beansprucht. Inline-Rümpfe sind die exakten Originalbytes samt CRLF und Entity-Schreibweisen, und doppelte Attribute behalten den ersten Wert und setzen ein Flag. Der Attributdecoder nutzt alle 2231 festgeschriebenen benannten WHATWG-Referenzen; die [Fixtures und der Recorder](../../unittests/web/fixtures/html/README.md) dokumentieren den Snapshot-Hash und die [Lizenz](../../LICENSES/whatwg/LICENSE).

Das Skript-Scanning unterscheidet Daten-, Escape- und Double-Escape-Zustände, und ein schließendes HTML-Skript-Tag beendet den Rumpf unabhängig von der Anführungszeichensetzung in JavaScript. Kommentare, Raw-Text- und RCDATA-Container, `noscript` unter der Annahme aktivierter Skripte und `plaintext` erfinden keine verschachtelten Skripte. Template- und Fremdinhalt-Datensätze sind für die Rückgewinnung von Inline-Quelltext und die Einstiegsverknüpfung nicht zulässig, und nicht unterstützte Token-Strukturen leeren das Inventar. Klassische MIME-Typen, Module, Importmaps, Spekulationsregeln und Datenblöcke sind verschieden: MIME-Parameter passen nie auf eine JavaScript-MIME-Essenz, Leerraum wird nur für die klassische MIME-Prüfung entfernt (`type=" module "` ist ein Datenblock), und `type` hat Vorrang vor `language`.

## Erfasste Kandidaten für lokale Referenzen

Jedes Skript behält das erste vorangehende zulässige `base href` aus dem Quelltext-Scan, aufgelöst gegen den erfassten Dokumentort. Das ist ein Kandidat in Quelltextreihenfolge, nicht die endgültig eingefrorene Basis des Browsers und nicht dessen Vorbereitungsreihenfolge: DOM-Änderungen, CSP, Integritätsprüfung und Ausführungszeitpunkt werden nicht ausgewertet.

Die lokale URL-Teilmenge unterstützt relative Komponenten, Punktsegmente, UTF-8-Prozentdekodierung und Verzeichnisbasen; Query- und Fragmentwerte bleiben privat. Kodierte Trennzeichen, ungültige Kodierung, absolute, Geräte- oder Netzwerk-URLs, Backslashes, unsichere Namen, Steuerzeichen, leere Pfadkomponenten und das Verlassen der Erfassungswurzel nach oben werden abgelehnt, und nicht unterstützte Basen fallen nie auf ein lokales Verzeichnis zurück. Nur exakte, verfügbare Einträge im selben Namensraum können ein Ziel liefern; ASAR-Einträge nutzen ihren Extraktions-Namensraum, einschließlich ausdrücklich zugeordneter entpackter Dateien, und gleiche Bytes ersetzen nie ein ASAR-Vorkommen. Es erfolgt keine Suche nach Host, Endung, Index, Paket oder Basisname. Eine eigenständige HTML-Datei oder ein Bun-Asset hat keine erfasste Verzeichnisbasis, doch ihre zulässigen Inline-Bytes bleiben nutzbar.

Inline-Identitäten binden Dokumentvorkommen und Profil, Tag-Position, Rumpf-Hash und Quelltyp, und Quellanker addieren den Rumpf-Offset zum Speicher-Offset. Inline-IDs berechtigen weder zur nativen Übergabe noch zur rekursiven HTML-Prüfung.

## Kandidaten für Inline-Moduldateien

`html-inline-module-file-candidates-v2` nutzt die Regeln für lokale URLs und exakte Einträge wieder. Literale statische Importe, Re-Exporte und dynamische Importe in einer zulässigen Inline-Quelle verwenden deren Dokumentort und die vorangehende Basis, und die Quelle muss mit dem im Skriptdatensatz deklarierten Typ geparst worden sein. Ohne zulässige Importmap erhalten bloße Namen, absolute URLs, nichtliterale Importe und nicht unterstützte lokale URLs kein Ziel, und fehlende oder entfernte Basen können nicht auf die Erfassungswurzel zurückfallen.

Der Kontext bindet HTML-Dokument, Skriptvorkommen, Quelle und Namensraum, sodass gleiche Inline-Bytes unter verschiedenen Dokumenten oder Basen unterschiedliche IDs behalten und verschiedene Dateien auswählen können. Wird ein externes Skript über HTML ausgewählt, erhält die Modulanalyse dieser Datei keinen Dokumentkontext und behält `admitted-relative-file-v1`. Das sind Dateivergleiche mit `link_status: partial` und `runtime_base_verified: false`. Ohne Importmaps bleibt `module_url_identity` bei `not_modeled`, und zwei URL-Schreibweisen derselben Datei beweisen keine gleiche Modulidentität zur Laufzeit: Der [HTML-Modulresolver](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier) nutzt eine Skriptbasis und den Importmap-Zustand, die dieses Profil nicht rekonstruiert.

## Erfasste Importmap-Kandidaten

`import-map-url-evidence-v1` parst erfasstes JSON in C++ und normalisiert URLs mit dem eingebetteten, per Hash festgeschriebenen [Ada-4.0.0-Quelltext](../../LICENSES/ada/README.md). Es läuft kein vorgelagerter Generator, keine CLI, kein Browser und keine JavaScript-Laufzeit, und der Parser ist vom JS-Syntax-Backend unabhängig.

Der Besitzer prüft die Objektformen der obersten Ebene `imports`, `scopes` und `integrity`. Exakte Definitionen gehen passenden Präfixen voraus, und der spezifischste Geltungsbereich geht weniger spezifischen Bereichen und den Importen der obersten Ebene voraus. Ungültige Adressen werden zu blockierenden Einträgen, und ein blockierender Treffer oder Präfix-Backtracking beendet die Auflösung ohne Rückfall. Integritätsdeklarationen werden inventarisiert, ohne Abruf oder Digest zu prüfen, und doppelte dekodierte JSON-Schlüssel, einzelne Surrogate und Schlüssel, die nach der URL-Normalisierung kollidieren, lassen die Map ablehnen, statt eine verlorene Reihenfolge zu erraten.

Für HTML muss jede Map im gewöhnlichen Kontext vor jedem gewöhnlichen klassischen oder Modul-Skript stehen, und Maps werden in Quelltextreihenfolge zusammengesetzt, wobei die erste Definition gewinnt. Eine spätere oder eingestreute Deklaration ergibt `html_import_map_timing_unverified`, und eine ungültige, externe oder nicht geschlossene Map kann nicht stillschweigend verschwinden. Das ist nur ein Kandidat in Quelltextreihenfolge: DOM-Aufbau, CSP, modulepreload, Event-Handler und dynamisches Einfügen werden nicht rekonstruiert.

Schlüssel und Adressen der Map nutzen die der Map-Deklaration vorangehende Basis, eine Anfrage dagegen die ihres eigenen Skripts. Ein absoluter, Netzwerk- oder wurzelrelativer Schlüssel oder Geltungsbereich könnte eine relative Anfrage unter dem unbekannten realen Ursprung verdecken und lehnt die Zuordnung daher mit `html_import_map_origin_unverified` ab; solche zugeordneten Adressen werden nie zu erfassten Dateien. Nur eine URL, die separat die portable Projektion auf eine erfasste Datei besteht, erhält eine `module_url_candidate_id`, die je eigener privater URL in Anfragereihenfolge vergeben und an ihren Quellkontext gebunden wird, und solche Kontexte melden `module_url_identity: capture_context_url_candidate`. Diese IDs sind keine Modulidentitäten des Browsers, und es werden keine Strings veröffentlicht. Dokumentkontexte für externe Quellen, der Merge-Verlauf des Browsers und der vollständige Importabschluss bleiben Folgearbeit.

## Schnittstellen

`neverd_web_html_analyze_json(session, revision, artifact_id)` und `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)` nutzen die vorhandene C-ABI mit Längenangabe und die Konventionen für besessene Strings. Die Datensatzarten sind `scripts`, `bases` und `import_maps`. Seiten enthalten Identitäten, Bereiche, feste Kategorien, Präsenz-Flags und Kandidaten-Artefakt-IDs; rohe Attribute, Pfade, URLs, Rumpftext, Schlüssel, Geltungsbereiche, Adressen und Integritätswerte erscheinen unter `metadata-only-v1` nie.

Die Worker-Operationen sind `web_html_analyze` und `web_html_records`, und unbekannte Felder werden abgelehnt. Das Inventar funktioniert ohne den JS-Parser, während das Parsen einer Inline-ID dann `capability_unavailable` liefert. Nach dem Parsen einer Inline-ID wählen `source_modules_analyze` und `source_module_records` das HTML-Profil automatisch, und ihr `link_context` trägt nur IDs und feste Status, nie Pfade oder Importmap-Text.

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

Die Indizes sind Beispiele: Wählen Sie die Ordnungszahl des erfassten Artefakts oder Eintrags und dann eine bei null beginnende Ordnungszahl des Skriptdatensatzes. Die Formen `-source` parsen in derselben Sitzung einen zulässigen Inline- oder exakten externen Kandidaten, `-` lässt entpackte Ressourcen unzugeordnet, und die Formen `-modules` geben zusätzlich die Modulzusammenfassung sowie die Seiten für Anfragen, Importe, Exporte und Attribute aus. Abgeschlossene partielle Vergleiche liefern den Exit-Status 0, nicht verfügbare oder erschöpfte Analysen den Status 1.

## Budgets und Qualifizierung

Die wichtigsten Obergrenzen sind 4 MiB HTML-Bytes, 4 zwischengespeicherte Dokumente je Revision, 10000 kombinierte Skript- und Base-Datensätze, 1 MiB je Inline-Rumpf und Datensatzseiten von 1–512. Scan-Fehler verwerfen alle Deklarationen, ein Fehler des Verknüpfungsbudgets verwirft alle Verknüpfungen, behält aber das getrennt begrenzte Quelltextinventar, und Inline-Modulverknüpfung, Modulvergleiche und Importmap-Normalisierung haben je eigene abgerechnete Budgets. Ein nicht verfügbares Inventar oder ein früher Budgetfehler behauptet nie, dass Importmaps fehlen. Es sind kooperative logische Obergrenzen, keine CPU- oder RSS-Garantien für den ganzen Prozess, und das Ersetzen des Imports widerruft HTML-Datensätze und abgeleitete Inline-IDs.

C++-Tests prüfen die vollständige Tabelle der benannten Referenzen gegen das festgeschriebene JSON, Tokenizer-Zustände, fehlerhafte Eingaben, echte Budgeterschöpfung, lokale URLs, Basisauswahl und Importmap-Auflösung; die SDK-, CLI- und Worker-Fälle decken unveränderliche Erfassung, Canary-Werte für private Ausgaben, gepackte und entpackte ASAR-Offsets, Vorkommensisolierung und Cache-Fehler ab. Ergebnisse je Build-Profil stehen im [Implementierungsprotokoll](../web-analysis-implementation.md).

Das begründet weder einen vollständigen Abschluss der Electron-Einstiege und -Importe noch DOM-Äquivalenz, Laufzeiterreichbarkeit oder den Abschluss von #716.

**Sprachen**: [English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← Dokumentationsindex](README.md)

# ASAR-Extraktionsprofil

> Diese Seite fasst den [englischen Leitfaden](../web-asar-profile.md) zusammen; die genaue Pfadrichtlinie bleibt dort.

`asar-pickle-json-v1` ist ein Offline-Reader in C++, der im selben Prozess läuft und nur ausdrücklich gewählte Original-Artefakte liest. Seine Formatreferenz ist [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8). Die Kompatibilität mit diesem Layout belegt weder das Release des Erzeugers noch die Electron-Identität oder die Echtheit des Herausgebers.

## Zulassung und Integrität

Der Reader prüft vor dem Parsen beide Pickle-Header, Grenzen, Ausrichtung, Nullpolsterung und den JSON-Bereich. Offsets gepackter Dateien sind kanonische vorzeichenlose Dezimalzahlen relativ zu `8 + headerSize`, Dateibereiche werden überlaufsicher geprüft, nichtleere gepackte Bereiche dürfen sich nicht überlappen, und unbekannte Strukturmetadaten sowie doppelte JSON-Schlüssel werden abgelehnt. Alles wird validiert, bevor eine Nutzlast eines Eintrags gelesen wird, und ein Fehler veröffentlicht keine Extraktion.

Verzeichnisse, Dateien und Links haben getrennte Datensätze. Link-Ziele bleiben privat und werden nie verfolgt; Eingabeberechtigungen sind nur Metadaten. Eintragspfade verwenden `icu-77.1-nfc-casefold-portable-v1` (striktes UTF-8, portable Komponenten, NFC/volle Groß-/Kleinschreibungsfaltung/NFC als Vergleichsschlüssel, Windows-Gerätenamenregeln); Vergleichsschlüssel benennen nie Belege um, und ursprüngliche Namen bleiben Manifestdaten, die nie zu Ausgabepfaden werden.

SHA-256-Integritätsangaben sind optional. Für den unterstützten Algorithmus müssen der Digest der ganzen Datei und jeder deklarierte Block übereinstimmen, und fehlerhafte Angaben lassen die Extraktion scheitern. `verified_bytes` bedeutet Gleichheit mit einer Angabe des Archivs, keine Authentifizierung.

| Zustand des Eintrags | Verfügbarkeit | Integritätszustand |
|---|---|---|
| Lesbare Bytes, keine Angabe | `available` | `missing` |
| Unterstützte Angabe stimmt überein | `available` | `verified_bytes` |
| Unterstützte Angabe weicht ab | `integrity_mismatch` | `mismatch` |
| Unbekannter Algorithmus angegeben, Bytes sonst verfügbar | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| Kein entpacktes Wurzelverzeichnis gewählt | `unpacked_not_selected` | Angabe bleibt ungeprüft |
| Fehlend/falscher Typ/falsche Größe | `missing_member` / `member_type_mismatch` / `size_mismatch` | Angabe bleibt ungeprüft |
| Logischer Link | `link_not_followed` | Keine nutzbare Nutzlast |
| Verzeichnis | `metadata_only` | Keine nutzbare Nutzlast |

Nicht verfügbare Einträge liefern Quell-, Map- oder nativen Operationen keine Bytes. Ein erfolgreiches Metadatenergebnis zeigt ihre Einschränkungen mit `extraction_status:partial`; `complete` umfasst nur deklarierte Einträge und kann Dateien ohne Integritätsangabe enthalten.

## Zuordnung des Entpackten und Nutzer

Das Archiv und das optionale entpackte Verzeichnis sind opake Vorkommens-IDs in einem unveränderlichen Snapshot. Das Backend sucht nie nach `app.asar.unpacked` und öffnet keinen Hostpfad erneut: Exakte relative Namen wählen erfasste Einträge aus, und eine andere Verzeichnisauswahl ergibt eine andere Extraktionsidentität.

Gepackte Einträge sind unveränderliche Ausschnitte des ursprünglichen Erfassungspuffers, entpackte Einträge verweisen auf die gewählte erfasste Datei; keiner von beiden wird als ausführbare Datei geschrieben. Quell-, Map- und native Aufrufe nehmen verfügbare `member_id`-Werte entgegen, und Quellanker melden für gepackte Einträge Bytebereiche des Archivs und für entpackte Einträge Bereiche der erfassten Datei. Rohe ASAR-Map-Einträge bleiben `unbound`, bis sie ausdrücklich zugeordnet werden. Es wird weder ein Beispiel noch ein natives Addon ausgeführt.

## Schnittstellen und Grenzen

Die C-ABI ergänzt `neverd_web_asar_extract_json` und `neverd_web_asar_records_json`; die Worker-Operationen heißen `web_asar_extract` und `web_asar_records`. Die gewöhnliche Ausgabe enthält keine Eintragsnamen, Link-Ziele und Quelltexte.

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

Die Indizes in diesen Beispielen sind nur Illustrationen: Verwenden Sie die nullbasierten Positionen aus den `inspect`-Seiten und `member_index` aus den ASAR-Seiten; `-` bedeutet keine entpackte Zuordnung. Zwischen unabhängigen CLI-Läufen müssen die Eingaben gleich bleiben, und `asar-native-analyze` fordert zusätzlich die vorhandene statische native Pipeline an.

| Ressource | Obergrenze |
|---|---:|
| Header / JSON-Tiefe / JSON-Knoten / eine Zeichenkette | 8 MiB / 64 / 200000 / 4 KiB |
| Deklarierte Einträge / Verzeichnisverschachtelung | 10000 / 24 |
| Ein Pfad / kumulierte private Pfade (Deklarationen plus gewählter entpackter Index) | 4 KiB / 8 MiB |
| Eine Datei / kumulierte deklarierte Dateibytes | 256 MiB / 512 MiB |
| Größe eines Integritätsblocks / Blockzahl je Datei | 8 MiB / 10000 |
| Zwischengespeicherte Extraktionen / Einträge je Datensatzseite | 4 / 512 |

Diese Grenzen kommen zu den Budgets für Erfassung, Quelle, Map und Native hinzu und erhöhen diese nie.

`NEVERD_ENABLE_WEB_ASAR=ON` erfordert natives ICU4C 77.1 (`ICU_ROOT` kann auf eine vorbereitete Installation zeigen) und zur Laufzeit Unicode 16.0; ohne diese meldet ASAR sich als nicht verfügbar, ohne Rückfall auf ein Hilfsprogramm. Das [Windows-Produkt](../web-windows-product.md) liefert seine qualifizierte ICU-Laufzeit samt Lizenzhinweisen mit.

Qualifikation sowie Host- und Release-Grenzen werden in der [Support-Matrix](../web-support-matrix.md) nachgehalten; die [Matrix der Desktop-Adapter](../web-desktop-adapter-matrix.md) verweist auf die Nutzer Electron, NW.js/VSIX, Tauri/Wails und CEF/WebView. Die ASAR-Extraktion liefert unveränderliche Einträge für Inspektion und nachgelagerte Analyse; sie exportiert nie einen ganzen Anwendungsbaum auf die Festplatte.

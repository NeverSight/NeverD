**Sprachen**: [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← Dokumentationsindex](README.md)

# Electron-Manifest und Quelltextevidenz

> Diese Seite fasst den [englischen Leitfaden](../web-electron-profile.md) zusammen; die Regeln für Pfadausdrücke und die vollständige Budgettabelle bleiben dort.

Das sind prozessinterne C++-Verbraucher von Evidenz für ausdrücklich ausgewählte erfasste Artefakte und geparste Quelltexteinheiten. Sie ergänzen den [ASAR-Reader](web-asar-profile.md); sie authentifizieren keine Electron-Distribution, schließen nicht auf deren Laufzeitversion, führen keinen Anwendungscode aus und stellen keinen vollständigen Anwendungsgraphen her.

## Kandidaten für Manifesteinstiege

`electron-40-package-entry-candidates-v1` liest begrenztes JSON aus einer Originaldatei oder einem verfügbaren ASAR-Eintrag. Ist `main` nicht vorhanden, null, false, 0 oder ein leerer String, wird der dokumentierte Rückfall `index.js` gewählt; ein nichtleerer String gilt als Deklaration, und Werte anderer Typen bleiben nicht unterstützt. `.mjs`, `.cjs` und das Feld `type` liefern einen Quelltyp-Kandidaten, niemals einen verifizierten Laufzeitmodus.

Der Hash des Manifests muss zu seinem erfassten Vorkommen passen. Ein Einstiegspfad wird nur mit exakten, verfügbaren Einträgen unterhalb des Manifestverzeichnisses im selben erfassten Namensraum verglichen; ASAR-Einträge nutzen den virtuellen Namensraum der Extraktion, einschließlich zugeordneter entpackter Dateien. Es gibt keine Suche nach Endung, Index oder Paket, keinen Rückfall auf den Host und keinen Abruf aus der Ferne, und Pfade mit Elternkomponenten sowie absolute, Geräte- oder unsichere Pfade berechtigen nie zu einem weiteren Lesezugriff. Name, Version und Produktname werden nur als vorhanden vermerkt, eine deklarierte Electron-Abhängigkeit ist ein Metadatum und kein Beleg für eine installierte Laufzeit, und die Auswahl meldet `framework_evidence: caller_selected_profile`.

## Im Quelltext sichtbare Grenzen

`electron-static-boundaries-v1` baut auf den gemeinsamen Besitzern für Syntax, Bindungen, Module und endliche Primitivwerte auf, und `javascript-module-origin-candidates-v2` liefert die syntaktische Herkunft von ESM-Importen und literalen require-Kandidaten über ungeschriebene Initialisierer, Destrukturierung und statischen Memberzugriff. Aliasse belegen nie Initialisierung, Erreichbarkeit, Objektinhalt, Getter-Verhalten oder einen Funktionswert zur Laufzeit. Verschattetes require, neu zugewiesene Bindungen, mögliches direktes eval, Alias-Zyklen, berechnete Member und prozedurübergreifende Weitergabe erfinden keine Herkunft, und Namen im Quelltext allein identifizieren keine Electron-API.

Der Verbraucher erkennt die ausdrückliche Modulsyntax `electron`, `electron/main` oder `electron/renderer`, auch mit umbenannten Importen und Destrukturierung von require, in vier festen Kategorien:

- Konstruktion von `BrowserWindow`, eindeutig deklarierte preload-Optionen und Aufrufe von `loadFile` / `loadURL` auf konstruierten Fenstern;
- Kandidaten für `webContents.send` / `postMessage` auf konstruierten Fenstern;
- Kandidaten für `ipcMain` (handle/listen/Entfernen) und `ipcRenderer` (invoke/send/listen/Entfernen);
- Kandidaten für `contextBridge.exposeInMainWorld` und `exposeInIsolatedWorld`.

Jede Grenze behält den ursprünglichen Knoten samt Bereich, den Index der Modulanforderung, die Analyse-ID sowie Konstruktions-, Wert- und API-Knoten; so lässt sie sich mit Modulseiten, Navigation, Quelltext-Speicheranker und geprüften Quelltextansichten verbinden. Kanäle, URLs, Pfade und freigelegte API-Schlüssel gehören nicht zur normalen Ausgabe, dynamische Werte bleiben ausdrücklich dynamisch. Jede Zusammenfassung meldet `analysis_status: partial` und `runtime_targets_verified: false`: Eine Anzahl von null bedeutet keinen Treffer unter diesem Profil, nicht die Abwesenheit von IPC, und es ergeht kein Urteil zu Berechtigungen, Sicherheitsvorgaben, Ausnutzbarkeit oder Nachrichtenfluss zur Laufzeit.

## Schnittstellen und Budgets

Die C-API ergänzt `neverd_web_electron_manifest_analyze_json`, `neverd_web_electron_source_analyze_json` und `neverd_web_electron_source_records_json`; die Worker-Operationen heißen genauso, nur ohne `neverd_` und `_json`. Unbekannte Felder werden abgelehnt, Ergebnisse nutzen exakte Web-Revisionen und die gemeinsame Richtlinie `metadata-only-v1`, und die Manifestanalyse bleibt ohne den JavaScript-Parser verfügbar, während Quelltext-Operationen `capability_unavailable` liefern.

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

Die Indizes sind Beispiele: Wählen Sie das tatsächliche erfasste Artefakt, den Eintrag oder die Bun-Modulposition; `-` lässt entpackte ASAR-Ressourcen unzugeordnet. Es entsteht keine temporäre JavaScript-Datei, es läuft keine externe ausführbare Datei, und das Ziel wird nicht gestartet. Die Budgets, etwa 1 MiB Manifestbytes, 2000000 Analyseschritte, 10000 Grenzdatensätze und Seiten mit 1–512 Einträgen, sind Grenzen je Analyse und keine Garantie für Speicher oder Zeit des gesamten Prozesses.

## Ausdrückliche Quellenauswahl und Kanalkorrelation

`electron-scoped-channel-candidates-v1` nimmt ein analysiertes Manifest und 1–16 ausdrücklich ausgewählte Paare aus Quelle und Evidenz an, jeweils ein exakter erfasster Eintrag unterhalb des Manifestverzeichnisses im selben Vorkommens-Namensraum. Eine entpackte Datei und ihr ASAR-Vorkommen bleiben verschiedene Identitäten, auch bei gleichen Bytes, und der Analysator entdeckt oder importiert nie Quellen. Private konstante Kanäle werden per exakter UTF-16-Gleichheit verglichen, und ihre Identitäten stammen aus dem gesamten ausgewählten Geltungsbereich und der Ordnungszahl des ersten Vorkommens.

Das Ergebnis gruppiert IPC-Kandidaten und zählt kompatible Paare (renderer invoke und main handle, renderer send und main listen, webContents send und renderer listen), ohne jedes Paar zu bilden. Dynamische, fehlende oder nicht textuelle Argumente behalten ungelöste Endpunkte, und ContextBridge-Schlüssel sind keine IPC-Kanalnamen. Die Optionen sind `{"schema_version":1,"source_ids":[...]}` plus die Artefakt-ID des Manifests und gehen an `neverd_web_electron_ipc_analyze_json` und `neverd_web_electron_ipc_records_json` oder an die Worker-Operationen `web_electron_ipc_analyze` / `web_electron_ipc_records`.

Alle Ergebnisse bleiben partiell: `scope_evidence` ist `caller_selected_manifest_and_sources`, `selection_complete` ist false und `runtime_routing_verified` / `process_roles_verified` sind false. Gleiche Strings beweisen nicht, dass die Aufrufe laufen, ihre APIs unverändert sind, beide Enden in kompatiblen Prozessen liegen oder Nachrichten einen aktiven Handler erreichen.

## Erfasste Einstiegskandidaten für Preload und Renderer

`electron-captured-entry-candidates-v1` nutzt denselben Zulassungsbesitzer wieder. Es braucht zwischengespeicherte Manifest- und Quelltextevidenz, aber keine IPC-Analyse, und vergleicht nur exakte, verfügbare Einträge des erfassten Namensraums: keine Suche nach Basisnamen, keinen Rückfall auf Endungen, keine Dateisystemabfrage, keine automatische HTML-Analyse und keinen Importabschluss.

`javascript-captured-portable-path-candidates-v1` besitzt die privaten Pfadausdrücke. Ihre Wurzeln sind ungeschriebene CommonJS-Werte `__dirname`/`__filename` sowie `app.getAppPath()` und `import.meta.url`; einfache Aliasse, Stringverkettung, Templates, native Aufrufe von join, resolve, normalize und dirname aus `path`/`node:path` sowie fileURLToPath und URL-Konstruktoren aus `url`/`node:url` folgen endlichen Regeln in einem virtuellen Namensraum der erfassten Wurzel. Externe absolute Literale, unbekannte Arbeitsverzeichnisse, Ausbrüche aus der Wurzel, unsichere Komponenten, dynamische Suche, direktes eval und prozedurübergreifende Ergebnisse werden abgelehnt; Verweise mit Query, Fragment oder absoluter URL liegen außerhalb des Profils.

Einträge verweisen auf Grenze, Pfadwurzel und Operation und tragen eine feste Ablehnung oder einen exakten Eintragsstatus, doch Pfade und URLs erscheinen nie in der Ausgabe. Die Operationen sind `neverd_web_electron_entries_analyze_json`, `neverd_web_electron_entry_records_json`, `web_electron_entries_analyze` und `web_electron_entry_records`. Die Zusammenfassungen bleiben partiell, mit `runtime_entries_verified`, `runtime_path_bases_verified` und `selection_complete` auf false und `html_analysis: not_analyzed`.

## Grenzen und verwandte Adapter

Das separate [HTML-Profil](web-html-profile.md) prüft ausdrücklich ausgewählte HTML- und Skriptkandidaten; die Zuordnung der Einstiege bildet keinen vollständigen HTML- oder Importabschluss. Laufzeit-Kanalrouting, allgemeine Wrapper und Datenflüsse, die Authentifizierung der Distribution und die Prüfung der Laufzeitversion bleiben unqualifiziert. NW.js/VSIX, Tauri/Wails und CEF/WebView haben eigene [Desktop-Adapterprofile](../web-desktop-adapter-matrix.md); die ausgeführte Qualifizierung gehört in das [Nachweisprotokoll](../web-analysis-implementation.md), die Abnahme des gesamten Tickets in das [Abnahmeaudit](../web-epic-acceptance.md).

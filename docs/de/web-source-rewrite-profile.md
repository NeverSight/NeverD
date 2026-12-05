**Sprachen**: [English](../web-source-rewrite-profile.md) | [简体中文](../zh-CN/web-source-rewrite-profile.md) | [繁體中文](../zh-TW/web-source-rewrite-profile.md) | [日本語](../ja/web-source-rewrite-profile.md) | [한국어](../ko/web-source-rewrite-profile.md) | [Français](../fr/web-source-rewrite-profile.md) | [Deutsch](web-source-rewrite-profile.md) | [Español](../es/web-source-rewrite-profile.md) | [Italiano](../it/web-source-rewrite-profile.md) | [Русский](../ru/web-source-rewrite-profile.md) | [العربية](../ar/web-source-rewrite-profile.md)

[← Dokumentationsindex](README.md)

# Umkehrbare primitive JavaScript-Umschreibungen

> Diese Seite fasst den [englischen Leitfaden](../web-source-rewrite-profile.md) zusammen; die Fehlersemantik des Schreibers und feinere Prüfdetails bleiben dort.

`javascript-primitive-rewrite-v1` wendet einen ausdrücklich gewählten Durchlauf auf eine unveränderliche erfasste Quelle an. Alle Zulassungsentscheidungen treffen das C++-Quell-Frontend, die Bindungsanalyse, der Evaluator für Primitive und die Effektanalyse; keine Eingabe wird ausgeführt, und es kommt weder eine externe JavaScript-Laufzeit noch ein externes Werkzeug zum Einsatz.

Das Profil prüft lokale primitive Ersetzungen. Es belegt keine Äquivalenz des Gesamtprogramms, bewahrt weder `Function.prototype.toString()` noch andere Beobachtungen des Quelltexts, stellt keine ursprünglichen Namen wieder her und bescheinigt nicht, dass transformierte Dateien ausführbar sind. Erfasste Originale bleiben unverändert; strukturelle Quellansichten und lesbare Wiederherstellung sind eigene Vorgänge.

## Durchläufe und Voraussetzungen

| Gewählter Durchlauf | Zulässiges Ergebnis | Kandidatensyntax |
| --- | --- | --- |
| `string_recovery` | Exakter primitiver String | Unärer, binärer oder ungetaggter Template-Ausdruck |
| `constant_folding` | Anderer unterstützter Primitivwert | Unärer, binärer oder ungetaggter Template-Ausdruck |

Das Original muss sich mit dem ausdrücklich gewählten Ziel `script`, `module` oder `commonjs` parsen lassen und ein vollständiges, begrenztes Lexeminventar behalten. Ein mögliches direktes `eval` oder eine `with`-Objektumgebung lässt den ganzen Durchlauf scheitern. Unbekannte Werte, Objektkonvertierungen, Aufrufe, Getter, mögliche Ausnahmen, Effekte und enthaltene Deklarationen autorisieren nie eine Ersetzung. Getaggte Templates sind ausgeschlossen, ein Kommentar im Kandidatenbereich lässt diese Ersetzung scheitern, und alle übrigen Bytes bleiben exakt.

Die äußersten zulässigen Ausdrücke werden zuerst gewählt und ihre Nachfahren als `covered` vermerkt; ein abgelehnter Ausdruck kann trotzdem unabhängig zulässige Kinder enthalten, und die Wertart eines anderen Durchlaufs heißt `not_selected`. Ersetzungen sind eingeklammerte geschlossene Ausdrücke mit exaktem Escaping der UTF-16-Codeeinheiten; negative Null bleibt unterscheidbar, und NaN und Unendlich werden als Arithmetik ohne globale Lookups geschrieben.

Der vollständige Kandidat wird erneut geparst. Außerhalb der gewählten Teilbäume müssen Knotenarten, Strict-Flags, Attribute und Kindfelder mit dem Original übereinstimmen, und jede Ersetzung muss unter SameValue zum selben Primitivwert auswerten. Das fängt auch Änderungen durch automatische Semikolon-Einfügung ab: `foo()\n1+2;` darf nicht allein deshalb zu `foo()\n(3);` werden, weil beide Texte parsbar sind. Jede Abweichung lässt das ganze Ergebnis scheitern, und die exakte Anwendung der Umkehrung muss den SHA-256 des Originals reproduzieren, bevor ein Kandidat behalten wird.

Grenzen: 1 MiB je Original, Kandidat und Umkehrung, 4096 Kandidatendatensätze, 8000000 Schritte für Planung, Anwendung und Validierung sowie zwei zwischengespeicherte Ergebnisse je Sitzung. Ein Budgetfehler veröffentlicht weder Kandidatenbytes noch eine unvollständige Patchliste.

## Metadaten und lokaler Export

`source_rewrite_analyze` nimmt eine Quell-ID und einen ausdrücklichen Durchlauf entgegen. `source_rewrite_records` liefert seitenweise höchstens 512 akzeptierte, abgelehnte, abgedeckte oder nicht gewählte Datensätze mit Identitäten, festen Gründen, Bereichen, Hashes der gesamten Quelle und Prüfqualifikationen. Ersetzungsbytes und Hashes je Patch bleiben privat, und ein Beleg ist ein Nachweis lokaler Auswertung, keine Signatur, die einen Erzeuger authentifiziert.

`source_rewrite_export` ist ein eigener lokaler C-API-Vorgang. Er braucht den exakten `export_receipt` aus der Analyse, der Quell-ID, Parse-Ziel, Durchlauf, Identitäten, Hashes der gesamten Quelle und Sitzungsrevision bindet, und er fehlt in MCP und im gemeinsamen Worker-Transport. Der Schreiber legt ein neues privates Verzeichnis mit drei festen Dateien an:

- `original.js`: die exakten Originalbytes, vom Rückgängigmachen rekonstruiert und per Hash geprüft.
- `candidate.js`: der geprüfte abgeleitete Kandidat.
- `receipt.json`: Metadaten, Qualifikationen und die Bytebereiche der Umkehrung.

Schreibzugriffe sind exklusiv, folgen keinen Links und sind begrenzt, mit Hash-Rücklesung; eine fehlgeschlagene Transaktion entfernt nur die Dateien, die sie selbst angelegt hat. Der Windows-Schreiber ist auf Windows Server 2025 x64 qualifiziert; siehe den [Windows-Produktvertrag](../web-windows-product.md).

Die CLI gibt zuerst die Analysemetadaten und ihren Beleg aus:

```text
neverd web rewrite <root> <source-type> <pass> [artifact-index]
neverd web rewrite-export <root> <source-type> <pass> <artifact-index> <preview-receipt> <output-dir>
neverd web bun-rewrite <binary> <module-index> <source-type> <pass>
neverd web bun-rewrite-export <binary> <module-index> <source-type> <pass> <preview-receipt> <output-dir>
```

Die Bun-Route nutzt den Extraktor von NeverD und die unveränderlichen dekodierten Modulbytes; vorhandene Source-Map-Direktiven bleiben byteerhaltender Beleg, und für den Kandidaten wird keine Map erzeugt.

## Verwandte Profile

Das [Profil zur lexikalischen Umbenennung](../web-scope-rename-profile.md) fügt `scope_renaming` hinzu und lässt diese beiden Durchläufe samt Belegen unverändert; das [Profil für boolesche Verzweigungen](../web-boolean-branches-profile.md) wählt bewiesene boolesche Operanden. Anweisungstransformationen und weitergehende Kontrollfluss-Deobfuskation bleiben außerhalb dieser Profile; das [Epic-Abnahmeaudit](../web-epic-acceptance.md) hält die aktuelle Kriterienabdeckung fest.

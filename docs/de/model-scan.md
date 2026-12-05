**Sprachen**: [English](../model-scan.md) | [简体中文](../zh-CN/model-scan.md) | [繁體中文](../zh-TW/model-scan.md) | [日本語](../ja/model-scan.md) | [한국어](../ko/model-scan.md) | [Français](../fr/model-scan.md) | [Deutsch](model-scan.md) | [Español](../es/model-scan.md) | [Italiano](../it/model-scan.md) | [Русский](../ru/model-scan.md) | [العربية](../ar/model-scan.md)

[← Dokumentationsindex](README.md)

# Offline-Sicherheitsprüfung von Modellen

> Diese Seite fasst den [englischen Leitfaden](../model-scan.md) zusammen. Sie enthält die Befehle, die Berichtsfelder, die Exit-Codes, die wichtigsten Grenzen und die verifizierte GGUF-Rekonstruktion; Einzelheiten zu den Formaten und die Messergebnisse stehen im englischen Leitfaden.

`neverd scan --gguf` untersucht eine lokale GGUF-Datei oder ein lokales Modellpaket. Es öffnet reguläre Dateien nur lesend und meldet Nachweise als JSON `neverd.model-scan.v1`. Das gewöhnliche `neverd scan` wählt die native Speichersicherheitsanalyse; die Modellprüfung erfordert daher den ausdrücklichen Schalter.

```sh
neverd scan --gguf ./weights.gguf
neverd scan --gguf ./model-directory -o new-report.json
neverd scan --gguf ./model.safetensors.index.json --model-offset=32 --model-limit=32
neverd scan --gguf ./weights.gguf --scale-bytes=1048576
neverd scan --gguf ./graph.onnx --model-text
neverd scan --gguf ./weights.gguf --rebuild-gguf=./verified.gguf --model-options='{"template_policy":"keep"}'
neverd scan --gguf ./candidate --baseline ./trusted-local-copy --compare-bytes=67108864
```

Eine Datei darf beliebig heißen, sofern ihre Bytes einen GGUF-Header enthalten. Ein Paketverzeichnis wählt seine Modellmitglieder und die erkannten Begleitdateien aus; ein Verzeichnis, das nur Modellunterverzeichnisse enthält, wählt jedes unmittelbare Paket in sortierter Reihenfolge. Nummerierte GGUF-Teile werden gruppiert und gegen ihre Split-Deklarationen geprüft. Wer einen Safetensors-Shard auswählt, liest diese Datei und ihre Begleitdateien; für die Prüfung der vollständigen Shard-Zuordnung wählen Sie den Index oder das Verzeichnis. Das Ziel von `-o` muss eine neue Datei sein; Standard ist die Standardausgabe.

In der Desktop-Arbeitsumgebung öffnen Sie **Optionen → Analyse → Modell-Sicherheitsprüfung**, wählen eine Datei oder einen Ordner und klicken auf **Prüfen**. Die Auswahl einer Nachweiszeile zeigt ihr JSON. Das optionale Baseline-Feld, die Paginierung, der Abbruch und der Berichtsexport nutzen dieselbe Worker-Operation und dieselbe C-API wie die CLI. Das erweiterte JSON-Feld akzeptiert dieselben Optionen wie `--model-options='{"external_data":true,"tensor_range":{"name":"graph/weights","offset":0,"length":16}}'`; ausdrückliche CLI-Schalter haben Vorrang vor eingebetteten Optionen.

## Bericht lesen

Paketrelative Pfade verwenden auf jedem Host UTF-8 und `/` als Trennzeichen. Ein Tensor, der von einer externen ONNX-Datei getragen wird, nutzt denselben Pfad wie sein Eintrag in `members`.

| Feld oder Ansicht | Nachweise |
| --- | --- |
| `artifacts` | Quellidentität, Format, Dateigröße und formatspezifische Verzeichnisdetails, bei GGUF mit Byte-Reihenfolge, Version und Ausrichtung, bei Safetensors mit dem Hash des Headers. |
| `metadata`, `templates` | Typisierte GGUF-Metadaten mit Dateikoordinaten und Wert-Digests sowie Quelle, Variante und Länge der Vorlage und der Hash ihres dekodierten Texts. Vorlageninhalte und beliebige Stringwerte werden geschwärzt. |
| `tensors` | Paketrelatives Artefakt, exakter Tensorname, deklarierte Dimensionen, Elementanzahl, Speichertyp, absoluter Byte-Offset und Speicherlänge. Ein Längenwert null kennzeichnet einen ungeprüften Bereich. |
| `declared_architectures`, `named_layer_tensor_counts` | Eine Deklaration des Erzeugers und eine aus nummerierten Tensornamen-Komponenten abgeleitete Gruppierung. |
| `graphs` | Explizite ONNX-Graph- und Funktionsbereiche, Operatoren, Namen der Ein- und Ausgabewerte, Ports und Koordinaten der Initializer. |
| `findings`, `coverage_gaps` | Regel, Kategorie, Quelle, Nachweis, Konfidenz und Prüfkontext. Gründe für Abdeckungslücken sind fehlerhafte Mitglieder, nicht unterstützter Speicher, ein ausbrechender Pfad und erschöpfte Budgets. |
| `file_bytes`, `bytes_read`, `tensor_payload_bytes_read` | Summe der Größen der geöffneten Paketmitglieder, an den Reader zurückgegebene Bytes und aus Gewichten gelesene Bytes. |
| `comparison` | Zähler und Ergebnisse je Tensor für eine ausdrücklich gewählte lokale Baseline, verglichene und übersprungene Bytes sowie Kompatibilitäts- oder Budgetgrenzen. |

Exit-Code **0** bedeutet, dass die angeforderte Prüfung ohne prüfpflichtigen Befund abgeschlossen wurde; **2**, dass sie mit einem prüfpflichtigen Befund abgeschlossen wurde; **1** umfasst unvollständige Abdeckung, Abbruch, inkompatible oder unvollständige Baseline-Vergleiche sowie Eingabe- oder Befehlsfehler. Werten Sie Status, Befunde und Abdeckung gemeinsam aus; ein statischer Bericht sagt weder das Modellverhalten noch erlernte Backdoors voraus.

`--model-text` liefert eine Terminalliste. Suchen Sie Tensoren und Operatoren mit `{"search":"attention"}`, wählen Sie einen Graphen über `graph_scope` und blättern Sie mit `graph_offset` (die Graphliste) und `offset` (passende Knoten und Tensoren). Der Export schreibt das serialisierte JSON des Backends und erhält 64-Bit-Offsets.

## Prüfungen und Grenzen

- **GGUF** deckt Little-Endian-v2 sowie Little- oder Big-Endian-v3 ab. Der Reader validiert typisierte Metadaten, verschachtelte Arrays, eindeutige Namen, Ausrichtung, Tensordimensionen, Speicherlängen sowie überlappende oder abgeschnittene Bereiche und meldet Padding und nachfolgende Daten mit eigenen Koordinaten. Das Standardbudget für nicht referenzierte Bytes beträgt 4 MiB pro Anfrage; `--gap-bytes` passt es an.
- **Die optionale Quantisierungsprüfung** liest vollständige Q4_0- und Q8_0-Blöcke aus verifizierten Bereichen bis `--scale-bytes` und erfasst variierende quantisierte Codes bei Skalierung null. Das Standardbudget ist null.
- **Begleitvorlagen** sind `chat_template.jinja`, `chat_template.json` und `tokenizer_config.json`. Das ist eine begrenzte Syntaxprüfung; der Scanner ruft nie einen Renderer oder eine Modell-Laufzeit auf.
- **Safetensors** validiert Header-Grenzen, doppelte Schlüssel, Formen, dtype-Größen, lückenlose Abdeckung und Shard-Zuordnungen und meldet Konfigurationen, die eigene Loader deklarieren oder Remote-Code anfordern. Verweise und Dateinamen gelten als Daten.
- **ONNX** liest die protobuf-Felder für Graphen, Knoten, Ports, Initializer und Funktionen und überspringt längenbegrenzte Gewichte. Mit `--onnx-external-data` validiert der Reader jede lokale Datei, den Offset, die Länge und die gepackte Form, bevor er den Bereich verfügbar macht; das bloße Inventar liest kein einziges externes Gewichts-Byte.
- **Der Baseline-Vergleich** ordnet standardmäßig über exakte Tensornamen zu und akzeptiert eine eineindeutige Zuordnung des Analysten, die an beide Snapshots gebunden ist. Float-Tensoren melden die Zahl endlicher Paare und die größte endliche absolute Differenz; quantisierte Tensoren werden anhand der serialisierten Bytes verglichen. Jedes Byte auf jeder Seite wird einmal auf das Standard-Gewichtsbudget von 64 MiB angerechnet, und ganze Tensoren, die nicht hineinpassen, werden übersprungen.
- **Die Ressourcenerfassung** umfasst ein Metadatenbudget von 64 MiB pro Anfrage, 16 MiB für den JSON-Header, 1 MiB pro Vorlage, eine Tiefengrenze von 64 und 4 MiB für den serialisierten Bericht. Die Standardseitengröße ist 32, das Maximum 512; `--model-offset` und `--model-limit` paginieren die Ansichten für Tensoren, GGUF-Metadaten und ONNX-Knoten.

Um einen umbenannten Tensor zu prüfen, setzen Sie die beiden aktuellen `snapshot_id`-Werte in die folgenden Optionen ein.

```json
{
  "tensor_mapping": {
    "candidate_snapshot": "<candidate snapshot>",
    "baseline_snapshot": "<baseline snapshot>",
    "names": {"layer.new_name": "layer.old_name"}
  },
  "sample_bytes_per_tensor": 4096,
  "absolute_tolerance": 0.00001,
  "relative_tolerance": 0.0001
}
```

Ein ZIP-Checkpoint wird zuerst validiert; nur zugelassene Pickle-Mitglieder werden dekodiert, und zwar unter Prüfung von Größe, Arbeitsaufwand, Expansionsverhältnis und CRC. Pickle-Instruktionen, globale Referenzen und Verweise auf externe Puffer tragen Opcode- und Byte-Koordinaten. Die Abhängigkeitsansicht erfasst Loader-Verweise, Remote-Verweise und deklarierte Anforderungen; eine Signatur ohne Verifikationsergebnis wird als `present-unverified` gekennzeichnet.

## Verifizierte GGUF-Rekonstruktion

Wählen Sie eine eigenständige GGUF-Datei und klicken Sie auf **GGUF neu erstellen…**, oder übergeben Sie `--rebuild-gguf=NEWFILE` zusammen mit `--gguf`. Das erforderliche JSON-Feld `template_policy` ist `keep`, `remove` oder `replace`. Entfernen und Ersetzen betreffen standardmäßig das vorhandene eingebettete Feld `tokenizer.chat_template`; mit `template_key` lässt sich eine benannte Variante wählen, und beim Ersetzen wird exakt der vom Aufrufer gelieferte UTF-8-Text `template_text` verwendet.

Die Rekonstruktion streamt jeden verstandenen Tensor in geprüfte, ausgerichtete Bereiche, verwirft verifizierten nicht referenzierten Speicher und schreibt Null-Padding. Ein zweiter Parse-Durchlauf prüft Metadaten, Tensornamen, Dimensionen, Typen, Offsets und jeden Payload-Digest. Die Veröffentlichung erfordert einen neuen Pfad auf einem Dateisystem mit Hardlink-Unterstützung; Ein- und Ausgabe sind jeweils auf 64 GiB begrenzt. Geteilte Eingaben, nicht unterstützter Speicher, Änderungen, Abbruch, fehlgeschlagene Verifikation oder ein überdimensioniertes Audit verhindern die Veröffentlichung.

Die C-Einstiegspunkte sind `neverd_model_scan_json_v1` und `neverd_model_rebuild_gguf_json_v1`; beide liefern einen UTF-8-Bericht im Besitz des Aufrufers, der mit `neverd_free_string` freigegeben wird. Die Worker-Operationen heißen `model_scan` und `model_rebuild_gguf`.

Die Formatverträge werden in der [GGUF-Spezifikation](https://github.com/ggml-org/ggml/blob/master/docs/gguf.md), den [GGML-Speicherdefinitionen](https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/constants.py), der [Safetensors-Spezifikation](https://github.com/safetensors/safetensors) und dem [ONNX-Wire-Schema](https://github.com/onnx/onnx/blob/main/onnx/onnx.proto3) gepflegt.

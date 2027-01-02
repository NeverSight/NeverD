**Sprachen**: [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← Dokumentationsindex](README.md)

# Explizite Binärmodule und Debug-Informationen

> Diese Seite fasst den [englischen Leitfaden](../runtime-modules.md) zusammen; die vollständigen Verträge, Grenzen und alle Operationen stehen dort.

`NeverDModules` verwaltet einen formatunabhängigen Katalog aus vom Aufrufer gelieferten Binär- und Debug-Dateien; Systemdateien und privat gebaute Module nutzen dieselbe Schnittstelle. Die Vorbereitung erfolgt sofort oder verzögert, die Debug-Identität wird streng geprüft, Gast-Mappings sind transaktional, und Ressourcen lassen sich an validierten CPU-Stopps reparieren. Das C-SDK, die Python-Anbindung und die JSON-Lines-CLI nutzen denselben persistenten Ausführungskontext für `buffer` und `linux-kernel`. Die Adapter für Windows-Treiber und Ring3 bleiben getrennt.

## Eingaben deklarieren und vorbereiten

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

Das [Konfigurationsschema](../../resources/modules/schema/modules.schema.json) regelt diese Datei. Ein ausdrückliches absolutes Basisverzeichnis löst relative Pfade auf. Die Registrierung greift auf keine Datei zu, sodass Dateien später geliefert werden können, und unbekannte Felder, doppelte IDs, ungültige Richtlinien und übermäßige Deklarationen scheitern, bevor eine Datei gelesen wird.

`prepareEager()` bereitet alle sofortigen Deklarationen als eine einzige Katalogaktualisierung vor und veröffentlicht keine davon, wenn eine Eingabe scheitert. Das `load` eines Moduls überschreibt den Standardwert `eager`, und `lookupSymbol(id, name)` bereitet das Modul bei Bedarf vor; nichts davon bildet einen Gast-Adressraum ab oder führt eine Initialisierung aus. `reviseUnprepared(id, image, optionalDebug)` korrigiert eine Deklaration, deren Eingabe nie eine Beobachtung veröffentlicht hat, `attachDebug` fügt einer bestehenden Beobachtung Debug-Informationen hinzu, und `moduleOptionsFromFile(path)` liest eine begrenzte JSON-Datei, deren `base_directory` oder ersatzweise deren übergeordnetes Verzeichnis relative Pfade auflöst.

## C-SDK und Modul-CLI

Binden Sie [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h) ein. `neverd_module_set_t` ist eine prozesslokale, opake 64-Bit-Identität (null ist ungültig, sie wird nie wiederverwendet) und braucht weder eine Decompiler-Sitzung noch CPU-Emulation. `neverd_module_set_create_v1` nimmt eine versionierte Struktur exakter Größe entgegen, `neverd_module_set_from_file` liest eine benannte Konfiguration, und die übrigen Operationen (`add_json`, `revise_unprepared_json`, `prepare`, `prepare_eager`, `attach_debug_json`, `inspect_json`, `lookup_symbol_json`, `destroy`) tragen alle das Präfix `neverd_module_set_`. Ein Fehler liefert null oder NULL mit einer vom Aufrufer besessenen UTF-8-Diagnose (höchstens 64 KiB), JSON-Ergebnisse gehören ebenfalls dem Aufrufer (höchstens 64 MiB), und `neverd_free_string` gibt beides frei. Nebenläufige Operationen auf einem Katalog melden „busy“.

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

Die CLI ruft nur diese Funktionen auf: `inspect` meldet Deklarationen, ohne Eingaben vorzubereiten, `validate` bereitet sofortige Eingaben vor, und `lookup` bereitet nur die abgefragte Quelle vor. Exit-Code 0 bedeutet Erfolg oder gefunden, 1 eine ungültige Konfiguration oder fehlgeschlagene Operation und 2 eine erfolgreiche Abfrage ohne Treffer; JSON geht an stdout, Diagnosen an stderr.

## Dateiidentität und Lebensdauer

Die Vorbereitung liest begrenzte Quell-Bytes und behält private, schreibgeschützte Kopien, sodass Parsing, verzögerte Symbol-Lesevorgänge und künftige Ausführung einen gemeinsamen Snapshot nutzen. Das Ersetzen der Dateien des Aufrufers ändert keine bereits vorbereitete Beobachtung, und die Kopien werden mit der letzten Beobachtung entfernt. `ModuleImage` stellt die Original-Bytes, das unveränderliche `BinaryImage`, die SHA-256-Identitäten und den Debug-Provider bereit und besitzt kein Gast-, Prozess-, Sitzungs-, CPU- oder OS-Objekt, während `ModuleInstance` ausführungsspezifische Bindungen liefert. Aufrufer serialisieren die Operationen; es wird keine Host-Bibliothek ausgeführt und keine Datei heruntergeladen.

## Explizite Debug-Dateien

`debug.kind` wählt `pdb`, `dwarf` oder `map`. Ohne Deklaration besteht das Modul nur aus dem Image, und Build-Pfade sowie benachbarte Dateien werden nie gesucht. Eine deklarierte Begleitdatei ist maßgeblich und fällt nie auf ein anderes Format zurück: PDB nutzt den gemeinsamen PE/PDB-Identitätslader, geteiltes DWARF behält das Vertrauen in die Begleitdatei, und MAP liefert Namen ohne authentifizierte ABI- oder Layout-Aussagen. `attachDebug(id, input)` veröffentlicht eine neue Beobachtung, die den Binär-Snapshot teilt, und ein fehlgeschlagenes Anhängen ändert nichts. `lookupSymbol()` liefert eine Original-Imageadresse und die Symbolart, nie eine implizit gewählte Gastadresse, und mehrdeutige Namen scheitern. Symbolnamen und vorhandene Debug-Informationen autorisieren nie native Ausführung.

## Prüfung und Grenzen

`inspect()` und `moduleSetJSON()` materialisieren nie verzögerte Eingaben und melden Pfade, Ladeverhalten, Vorbereitungsstatus, Größen, Hashes, Format, ursprüngliche Basis, CodeView-Identität und Provider-Fähigkeiten. `debug_loaded` bedeutet, dass der Provider geladen wurde, während `debug_identity_verified` derzeit nur für ein passendes PDB gilt. Die Standardwerte sind 256 Module, 256 MiB pro Image, 512 MiB pro Debug-Datei, 1 GiB behaltene Quell-Bytes und 1000000 Symbolbeobachtungen pro Abfrage; `limits` kann endliche Grenzen bis zu den Schema-Obergrenzen setzen, und die Konfigurations-JSON ist auf 2 MiB begrenzt.

## Ausführungs-Modulinstanzen

`NeverDEmulationModules` liefert `ModuleBindings`, `ModuleBinding`, `ModuleInstance` und den gemeinsamen Pfad für Ressourcenanforderungen, ohne Windows-Abhängigkeit. Eine Bindung benennt eine Ressource, eine Instanz-ID, einen Gastnamen, einen Geltungsbereich, einen Adressraum sowie optional Basis und Ausdehnung; ihre Deklaration liest keine Datei. `materialize(batch, builder)` bereitet jede Beobachtung und jeden Mapping-Plan vor, bevor RAM, Instanzzustand und Exporte gemeinsam veröffentlicht werden, und `adopt(batch, validator)` lässt eine Umgebung Beobachtungen über Mappings festlegen, die sie bereits besitzt. Es gibt keinen Standard-OS-Loader: Der Builder des Aufrufers kennt Relokation, Importe, Privilegien und Laufzeitdaten. Eine Exportadresse aus `lookupSymbol(instance, name)` oder `lookupExport` ist nur Metadaten und gewährt keine Lese- oder Ausführungsberechtigung.

## Ressourcenanforderungen und Veröffentlichung

`requestModule`, `requestDependency` und `requestAddress` erzeugen pro Bindungsbesitzer eine ausstehende Anforderung. Nur ein deklarierter, nicht abgebildeter Bereich, der den Zugriff abdeckt, benennt eine Modul-ID, eine unbekannte Adresse bleibt ein `UnmappedCandidate` ohne erratenen Dateinamen, und vollständig abgebildeter Speicher, auch bei Schutzfehlern, wird nie als fehlendes Modul umklassifiziert. `supply(token, batch, builder)` prüft Besitzer, Version und Sequenz vor jeder Datei-E/A; eine fehlgeschlagene Lieferung behält Anforderung und Zustand, eine erfolgreiche verbraucht das Token einmal, und abgebildete Instanzen werden nie ersetzt. `resolveModuleRequest` führt an einer Stoppgrenze einmal einen Resolver aus und startet nie eine Ausführung, lädt keine Dateien herunter und durchsucht keine Host-Verzeichnisse. `ModulePublicationPreparer` und `ModuleMappingFinalizer` lassen einen Adapter Metadaten vorbereiten und den ganzen Stapel linken, `ModuleExport::Forwarded` kennzeichnet ein von der Umgebung aufgelöstes externes Ziel, und `AddressSpace::prepareMappings` veröffentlicht die endgültigen Rechte ohne temporäres beschreibbares Mapping, während eine fehlgeschlagene Quell-, Link- oder Patch-Vorbereitung nichts veröffentlicht.

## Validierte CPU-Ressourcenstopps

`BackendHooks::ResourcePause` ist eine optionale, reine Zulassungsrichtlinie, die keine Datei-E/A ausführen, keine Module auflösen und keine CPUs ausführen darf. Erst ein später folgendes typisiertes `ExecutionExitKind::ResourcePause` veröffentlicht die endgültige Backend-Validierung, und `ResourcePause` hält den Fehler, den Zugriff, den tatsächlichen `ResumePC`, die Neustartart und die vollständige Maske der benötigten Berechtigungen fest. Der Software-Unicorn-x64-Adapter lässt Befehlsabruf-Grenzen, skalare Ganzzahl-Ladevorgänge MOV/MOVZX/MOVSX/MOVSXD und exakte `REP MOVSB`-Iterationen zu, und andere Formen behalten ihr bisheriges Verhalten. Solange eine Pause aussteht, werden CPU-Änderungen und Snapshots abgelehnt, und `ExecutionSession::acknowledgeResourcePause()` behält einen verbindlichen Fortsetzungs-PC, den der nächste Lauf verwenden muss. `ExecutionEnvironment::prepareExecution` schließt Adapter-Metadaten ab, `ExecutionEnvironment::prepareCPUEntry` aktualisiert vor jedem CPU-Eintritt die OS-Projektionen des festgeschriebenen RAM, und `SessionModelHooks` fügt mit `Stop`, `Emulate` und `Defer` eine eigene OS-Zulassungsgrenze hinzu.

Auf ARM64 kann Unicorn den Befehlsabruf an einer ausgerichteten Adresse fortsetzen oder einen einzelnen natürlich ausgerichteten Ganzzahl-Ladevorgang der LDR/LDUR-Familien ohne Rückschreiben des Basisregisters wiederholen.

## Zeitrichtlinie über Pausen hinweg

`ExecutionBudget::create()` behält die Richtlinie mit absoluter Frist, und `createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` zählt über `enterWork()`-Bereiche die kumulierte aktive Arbeitszeit, sodass gestoppte Intervalle nichts kosten. Befehls- und Ereigniskredite bleiben erhalten und werden nie aufgefüllt. Das ist keine harte Wanduhr-Grenze für beliebige Host-Callbacks.

## Persistente Ausführungs-C-API

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) bietet 15 Ausführungs-Exporte unabhängig von Analysesitzungen. Das exakt dimensionierte `neverd_execution_options_v1` enthält `struct_size`, ein gültiges `module_set`-Handle und die erforderliche `configuration_json`, und eine Ausführung behält ihren Quellzustand, nachdem der Aufrufer dieses Handle zerstört hat. Die Konfiguration hat eine ausdrückliche `environment` sowie optionale `run`-Steuerung und `bindings`. Die Art `buffer` nimmt vom Aufrufer gelieferte Befehls- und Daten-Bytes ohne OS-Loader entgegen. Mit [`linux-kernel`](../linux-kernel.md) lassen sich Kernelfunktionen und Module ausführen. Unbekannte Arten führen zu einem Fehler.

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

Regionen sind nichtleere, seitenausgerichtete, disjunkte RAM-Bereiche innerhalb der Speichergrenze, ihre `permissions` enthalten eindeutige `r/w/x/u`-Buchstaben, und `bytes_hex` initialisiert ein begrenztes Präfix. Das Erstellen bildet den anfänglichen RAM ab, führt aber nichts aus. Das Erreichen von `stop_pc` liefert die Stufe `stopped`, sofern ausgewählt, und der optionale Plan für endliche Aufrufe braucht `stack_base`, `stack_size` und `return_pc`.

| Operationen | Vertrag |
|---|---|
| `create_v1`, `destroy` | Eine Arbeitslast halten oder freigeben; veraltete oder falsch typisierte Identitäten scheitern |
| `run_json` | Den Lauf bis zum nächsten Ereignis treiben; ein gescheiterter Gast ist ein gültiger Bericht, ein API-Fehler liefert NULL |
| `state_json`, `request_pause` | Dürfen während eines Laufs aufgerufen werden; die Pause ist kooperativ |
| `resume` | Von Paused zu Ready, ohne Ausführung und ohne Auffüllen des Kontingents |
| `inspect_json`, `instances_json` | Snapshots im Stopp-Zustand von Zustand und veröffentlichten Instanzen |
| `declare_binding_json`, `supply_json` | Eine Instanz deklarieren oder das gehaltene Token liefern |
| `invoke_json` | Einen begrenzten Aufruf mit expliziter ABI installieren |
| `read_memory`, `write_memory` | Begrenzte Puffer des Aufrufers; beendete Läufe lehnen Schreibzugriffe ab |
| `lookup_symbol_json` | Die Gastadresse einer abgebildeten Instanz liefern; kein Treffer ist trotzdem ein Erfolg |
| `command_json` | Einen Befehlsumschlag validieren und über dieselben Primitive weiterleiten |

Alle Operationsnamen tragen das Präfix `neverd_execution_`. Eingaben werden während eines Aufrufs nur geborgt, und Fehler und JSON-Ergebnisse sind besessene Zeichenketten, die `neverd_free_string` freigibt. Andere nebenläufige Operationen, auch ein destroy während eines Aufrufs, liefern „busy“, während `state_json` und `request_pause` den Busy-Schutz umgehen. Das Hinzufügen einer Quelle über die Modul-API ändert keine Gastinstanz und setzt keine CPU fort. Der Puffer-Mapper nimmt nur Images mit fester Link-Adresse ohne Importe, Relokationen oder Rebase-Anforderungen an, und OS-Relokations-, Import- und Modellrichtlinien gehören zu separat registrierten Adaptern. Bei deaktivierter CPU-Emulation bleiben die Exporte linkbar und melden, dass die Ausführung deaktiviert ist (siehe die [Build-Anleitung für deaktivierte Funktionen](../testing.md#runtime-module-resources-and-persistent-buffers)).

## Interaktive Ausführungs-CLI

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

Die CLI gibt einen `created`-Eintrag mit ihrem anfänglichen Stopp-Snapshot aus und liest dann pro stdin-Zeile einen JSON-Befehl; `--modules` ist optional. Jeder Befehl braucht eine nichtleere `id` und ein `op`, und die Antwort trägt diese ID, `schema_version: 1`, `ok: true` und ein `result`-Objekt. IDs dienen nur der Zuordnung von Antworten und ersetzen nie das Token der Ressourcenanforderung. Eine fehlgeschlagene Operation gibt `ok: false` und eine `error`-Zeichenkette aus und behält die Arbeitslast. Die CLI leitet die Original-Bytes an `neverd_execution_command_json` weiter, sodass allein das SDK Zulassung und Weiterleitung verantwortet.

| `op` | Zusätzliche Felder |
|---|---|
| `state`, `pause`, `resume`, `run`, `inspect`, `instances`, `modules`, `quit` | Keine |
| `declare` | `binding`: ein Modulinstanz-Objekt |
| `supply` | `supply`: das gehaltene `token` und der `bindings`-Stapel |
| `invoke` | `invocation`: das unten beschriebene Objekt für endliche Aufrufe |
| `read` | `address`, `size` |
| `write` | `address`, `bytes_hex` |
| `lookup` | `instance_id`, `symbol` |
| `module_add`, `module_revise` | `module`: dieselbe Quelleingabe wie in der Modul-C-API |
| `module_debug` | `module_id`, `debug`: der explizite Deskriptor der Begleitdatei |

Senden Sie jeden abhängigen Befehl erst, nachdem die vorherige Antwort eingetroffen ist:

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

Mit der obigen Konfiguration addiert die rohe Win64-Skalarfunktion ihre beiden Argumente und liefert 42. Fügen Sie bei einem `awaiting_resource`-Ereignis die Quelle hinzu oder korrigieren Sie sie, senden Sie `supply` mit dem exakten Token des Ereignisses und ausdrücklichen Bindungen und danach ein weiteres `run`.

Ein `run` läuft auf einem Worker, damit `state` und `pause` verfügbar bleiben; Antworten können daher in anderer Reihenfolge eintreffen und müssen über die ID zugeordnet werden. `quit` oder EOF fordert eine kooperative Pause an und gibt beide Handles frei, ohne implizite Fortsetzung oder Wiederholung. Exit-Code 0 bedeutet eine erfolgreiche Transportsitzung, das Ergebnis des Gasts lesen Sie also aus `result.state`; Start- oder E/A-Fehler beenden mit 1, und behebbare Befehlsfehler lassen die Sitzung am Ende mit 2 enden.

## Gemeinsames Ausführungs-JSON-Protokoll

Der C++-Codec [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) in `NeverDEmulationWorkload` ist die gemeinsame Protokollgrenze der persistenten C-API und der CLI, und `executionRunOptionsFromJSON` dekodiert nur Steueroptionen.

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

Die Zeitrichtlinie ist `active_work` oder `absolute_deadline`, und ihre Dekodierung erzeugt oder setzt kein Budget zurück. `executionSupplyFromJSON` akzeptiert genau `token` und `bindings`, wobei das Token aus `owner`, `version` und `sequence` besteht. `guestInvocationFromJSON` verlangt einen expliziten Einstiegspunkt und eine skalare ABI, nämlich `win64`, `linux_kernel_i386`, `linux_kernel_i386_cdecl` (alle Argumente auf dem Stack), `sysv_amd64` oder `aapcs64`: Eine leere `instance_id` wählt eine absolute Gastadresse, ein nichtleerer Wert macht `entry` zu einer RVA, und Pufferzeiger verwenden `buffer` mit optionalem `offset`. Alle Eingaben sind höchstens 2 MiB groß; unbekannte oder doppelte Felder, Bruchzahlen und uint64-Überlauf scheitern ausdrücklich, und vorzeichenlose Felder akzeptieren JSON-Ganzzahlen oder Dezimal-/`0x`-Zeichenketten. Encoder liefern `schema_version: 1` und schreiben jeden uint64-Wert als hexadezimale Zeichenkette.

Beim i386-Kernel belegen Gastadressen und Argumentplätze jeweils 32 Bit. Mit `{"u64":"0x1234567800000001"}` übergibst du eine 64-Bit-Ganzzahl. Mit `"return_u64":true` im Aufrufobjekt erhältst du beide Ergebniswörter als einen Wert. Auch ein übersprungenes Register zählt beim Limit von 64 Wörtern mit, wenn das Wortpaar zusammen auf dem Stack liegen muss.

## Persistente Arbeitslast und Umgebung

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) hält eine CPU, eine `ExecutionSession`, das Budget, die Modulinstanztabelle und eine [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h). Die Umgebung besitzt kanonische OS-Objekte und den Phasenzustand, und nur das Laufobjekt führt die CPU aus; eine Umgebung darf daher weder Hooks ersetzen noch eine andere CPU-Schleife starten noch Ressourcenstopps bestätigen. Das Laufobjekt validiert bei der Erstellung das Stufeninventar und die `PauseStages` des Aufrufers, und ein `StageBoundary` pausiert nur, wenn er ausgewählt ist. Der synchrone Lebenszyklus lautet:

- `create` initialisiert die Umgebung einmal und liefert `Ready`.
- `run` verlangt `Ready` und liefert ein Ereignis `Paused`, `AwaitingResource`, `Completed` oder `Failed`.
- `resume` wandelt `Paused` in `Ready` um.
- `supply(token, bindings)` oder ein erfolgreiches `resolve` wandelt `AwaitingResource` in `Ready` um, ohne Gastbefehle auszuführen.
- `Completed` und `Failed` lehnen Fortsetzung, Lieferung und Änderungen am Gastspeicher ab.

Eine fehlgeschlagene Dateivorbereitung behält die ausstehende Aktion und die Anforderung, sodass das Korrigieren der Eingabe keine abgeschlossene Arbeit wiederholt. Eine erfolgreiche Reparatur bestätigt den Stopp und setzt bei `ResumePC` fort, ungültige Eingaben oder Token behalten die Anforderung für einen erneuten Versuch, und nicht behebbare Fehler sowie erschöpfte Budgets beenden den Lauf. `state` und `requestPause` sind threadsicher, und jeder andere Aufruf erfordert Serialisierung durch den Aufrufer.

## Endliche Gastaufrufe auf einer gewählten Stufe

`ExecutionRun::invoke(GuestInvocationRequest)` startet einen Aufruf, während auf einer gewählten Stufe pausiert wird, und liefert `Ready`, ohne Befehle auszuführen; `run`, Ressourcenlieferung, Benutzerpause und `resume` treiben ihn dann voran. Die Anforderung nennt eine explizite `IntegerCallingConvention`, eine absolute Gast-`Entry` oder eine `InstanceID` plus RVA, skalare Argumente, begrenzte Puffer und endliche Grenzen, und es wird weder eine Dateiadresse noch eine ABI erraten. `planInvocation` der Umgebung liefert einen privaten, bereits abgebildeten RAM-Stack und eine ausführbare Rücksprunggrenze, `beginInvocation` betritt einen verschachtelten Frame, und am reservierten Rücksprung stellt `finishInvocation` den Besitz wieder her. Das Laufobjekt liefert dann `Paused` mit `InvocationComplete` und einem `GuestInvocationResult`, das den skalaren Rückgabewert, die Puffer und die Abrechnung enthält. Ein Fehler nach der Installation, ein unausgeglichener Rücksprung, eine erschöpfte Grenze oder ein terminaler Gastfehler beenden die Arbeitslast, statt einen älteren CPU-Snapshot wiederherzustellen.

## Verifikation

Bauen Sie mit `NEVERD_ENABLE_CPU_EMULATION=ON` und `NEVERD_ENABLE_DRIVER_EMULATION=OFF`, um die unabhängige CPU-Grenze zu prüfen. `NeverDModuleTests` und `NeverDModuleCAPITests` decken Dateiressourcen und die reine C-Grenze ab, `NeverDExecutionRunTests`, `NeverDExecutionRunJSONTests` und `NeverDExecutionCAPITests` decken Fortsetzung, endliche Aufrufe und strikte JSON-Zulassung ab, und `NeverDExecutionCAPIDisabledTests` und `NeverDExecutionSDKDisabledTests` decken deaktivierte Builds ab. Diese Prüfungen belegen weder eine OS-Umgebung noch eine Ring3-Laufzeit.

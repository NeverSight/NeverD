**Sprachen**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← Dokumentationsindex](README.md)

# Tool-Center und MCP-Gateway für Harness

> [Englische Anleitung](../harness-tools.md)

Registrieren Sie ein Programm einmal in Harness. Jede externe CLI benötigt nur einen MCP-Eintrag für das Gateway statt einer Kopie jeder Serverkonfiguration. **Gemeinsam ist der Katalog, nicht die laufenden Prozesse oder Anfrage-IDs.** Das Qt-Fenster muss nicht geöffnet bleiben.

## Quelle hinzufügen

Öffnen Sie in `neverd-harness-gui` den Menüpunkt **Arbeitsbereichseinstellungen → Allgemein → Tool-Center** oder starten Sie das Programm mit `--show-tool-center`. Wählen Sie eine lokale ausführbare Datei und geben Sie jedes Argument ohne Shell-Anführungszeichen in ein eigenes Feld ein. Für ein Prozess-Plugin wählen Sie das Manifest und den [Werkzeugkatalog](tools-layer.md). Die Registrierung installiert keine Pakete und durchsucht das Projekt nicht.

Eine neue Quelle ist aktiviert, zunächst aber für niemanden freigegeben. Wählen Sie **NeverD Harness** (`agent`), **Externe Clients** (`external`) oder beides. Änderungen werden sofort gespeichert. Ersetzen Sie die Pfade im Beispiel: Beide Seiten dürfen den Dokumentationsserver verwenden, das Rechen-Plugin dagegen nur Harness.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

Die Datei `tools.json` im Harness-Datenverzeichnis enthält Quellen und Freigaben. Sie ist nicht der Katalog des Plugins. Für eine separate Konfiguration übergeben Sie Fenster, Verwaltungs-CLI und Gateway dasselbe Verzeichnis per `--data-dir`. Eine Freigabe gilt für die ganze Quelle. Alle externen Clients mit diesem Verzeichnis teilen sich die externe Freigabe.

## Externen Client verbinden

Öffnen Sie im Tool-Center **Externe Clients verbinden**. Jede Zeile zeigt den Pfad der Benutzerkonfiguration und den Registrierungsstatus, keine Live-Verbindung. Prüfen Sie externe Änderungen mit **Aktualisieren**.

Klicken Sie neben dem gewünschten Client auf **Verbinden** und starten Sie diesen Client neu. Damit wird nur `neverd` für Ihr Benutzerkonto registriert. Es werden weder die CLI installiert noch Tools gestartet oder Aufrufe genehmigt. So kann `codex exec` weiterhin eine Freigabe verlangen.

- Codex CLI: `~/.codex/config.toml` (oder `$CODEX_HOME/config.toml`). Prüfen Sie den Eintrag mit `codex mcp get neverd`.
- Claude Code: `~/.claude.json` (oder `$CLAUDE_CONFIG_DIR/.claude.json`), nicht die Projektdatei `.mcp.json`. Prüfen Sie den Eintrag mit `claude mcp get neverd`.

Weitere Benutzerdateien (Standardpfade):

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

Verbinden, Testen und Trennen beziehen sich auf den angezeigten Pfad. Hat er sich geändert, aktualisieren und prüfen Sie ihn erneut. Sind bei OpenCode sowohl `opencode.json` als auch `opencode.jsonc` vorhanden, geben Sie mit `OPENCODE_CONFIG` den absoluten Pfad der gewünschten Datei an. Das Tool-Center wählt nicht selbst aus.

Verwenden Sie für Qt und den Client dieselben Umgebungsvariablen. Ungültige Dateien (auch leere JSON-Dateien und JSON mit Kommentaren), symbolisch verknüpfte Dateien und Verzeichnisse sowie Dateien mit mehreren Hardlinks bleiben unverändert. Eine erneute Registrierung behält deaktivierte Tools und Freigaberegeln bei. Verweist `neverd` auf einen anderen Server, tragen Sie das Gateway manuell unter einem anderen Namen ein.

**Trennen** erscheint nur bei unveränderten Einträgen des Tool-Centers. Vor dem Entfernen liest Harness die Datei erneut und prüft die Markierung `NEVERD_HARNESS_REGISTRATION`, den Befehl und das Datenverzeichnis. Der andere Client, weitere Server und Tool-Berechtigungen bleiben unverändert. Starten Sie den betroffenen Client neu.

Manuelle und ältere Einträge ohne Markierung werden auch bei gleichem Ziel nicht verwaltet. Angepasste oder deaktivierte Einträge und Namenskonflikte sind ebenfalls geschützt. Verwenden Sie `codex mcp remove neverd` oder `claude mcp remove --scope user neverd` nur, wenn Sie den Eintrag geprüft haben und ihn manuell entfernen möchten.

### Sicherungsverlauf und Vorschau

Vor jeder Änderung durch **Verbinden**, **Trennen** oder **Wiederherstellen** sichert Harness die gesamte Datei oder vermerkt, dass sie fehlte. Unter `client-backups` im Harness-Datenverzeichnis bleiben standardmäßig die letzten 10 Versionen pro Registrierung erhalten. Die bisherige Einzelsicherung ist weiterhin lesbar. Schlägt die Sicherung fehl, unterbleibt die Änderung. Aktualisieren, Vorschau, Tests und Aktionen ohne Änderung erzeugen keine Version.

Öffnen Sie beim Client den **Sicherungsverlauf**. Wählen Sie anhand von Datum und Aktion den Zustand **vor** der Aktion aus. Die neueste Version steht oben. Prüfen Sie, ob `neverd` hinzugefügt (`+`) oder entfernt (`-`) wird, klicken Sie auf **Wiederherstellen** und starten Sie den Client neu. Die Vorschau zeigt weder andere Einstellungen noch Umgebungsvariablen. Später hinzugefügte Server und Änderungen bleiben erhalten. Mit „Vor Wiederherstellung“ nehmen Sie eine Wiederherstellung zurück.

Hat sich die Datei seit der Vorschau geändert, aktualisieren und prüfen Sie sie erneut. Bei gleichem Zustand, geschütztem Eintrag, manuell gelöschter Datei oder ungültiger Sicherung wird nichts geschrieben. Nur beim Zurücknehmen der letzten Änderung an einer sonst unveränderten Datei werden die ursprünglichen Bytes wiederhergestellt oder die vom Tool-Center erstellte Datei gelöscht.

Wählen Sie im **Sicherungsverlauf** unter **Sicherungen behalten** einen Wert von 1–50 und klicken Sie auf **Speichern**. Müssen beim Senken der Grenze ältere Versionen entfallen, prüfen Sie vor der Bestätigung die Anzahl. **Version löschen…** entfernt nur die gewählte Sicherung, auch die letzte. **Alte Sicherungen löschen…** behält nur die neueste, ohne die Grenze zu ändern. Das Löschen ist endgültig. Betroffen sind nur die Sicherungen dieser Registrierung, nicht die Client-Einstellungen oder andere Clients. Prüfen Sie eine geänderte Liste erneut.

**Halten Sie Sicherungen privat.** Die Datei kann Zugangsdaten enthalten. Base64 ist keine Verschlüsselung. Laden Sie die Sicherung nicht hoch und überschreiben Sie damit nicht Ihre aktuellen Einstellungen.

### Sicherungsübersicht

Öffnen Sie **Externe Clients verbinden → Sicherungsübersicht**. Pro aktueller Registrierung sehen Sie Anzahl, letzte Sicherung in Ortszeit, Grenze und Speicherbedarf. Die Summe umfasst den Index und die darin aufgeführten Archive, nicht fremde Dateien oder nicht verfügbare Registrierungen. Auch ohne Sicherungen kann die Richtlinie etwas Platz belegen.

Wählen Sie Clients oder **Alle auswählen**. Mit **Grenze setzen…** legen Sie schon vor der ersten Sicherung 1–50 Versionen fest. **Alte Sicherungen löschen…** behält je Client nur die neueste, ohne die Grenze zu ändern. Prüfen Sie die verbleibenden und zu löschenden Mengen sowie den geschätzten Speichergewinn. Abbrechen schreibt nichts. **Änderungen anwenden** prüft die Auswahl erneut. Bei geändertem Verlauf aktualisieren Sie die Vorschau. Löschungen sind endgültig. Client-Einstellungen bleiben unverändert.

**Mehrere Clients wiederherstellen.** Markieren Sie die Clients und wählen Sie je eine Version (standardmäßig die neueste). **Vorschau der Wiederherstellung…** zeigt alle Änderungen an `neverd` zusammen. Clients ohne Sicherung entfallen. Mit **Abbrechen** ändern Sie die Auswahl. **Wiederherstellen** prüft jeden Client erneut und überspringt Konflikte, bereits passende Einträge und seit der Vorschau geänderte Dateien oder Sicherungen. Die übrigen Clients werden unabhängig davon bearbeitet. Vor jedem Schreiben wird eine Version **Vor Wiederherstellung** gesichert. Spätere Änderungen an anderen Einstellungen bleiben erhalten. Prüfen Sie das Ergebnis und starten Sie nur die wiederhergestellten Clients neu.

**Einen Stapel rückgängig machen.** Öffnen Sie **Wiederherstellungsverlauf**, wählen Sie anhand der Uhrzeit und der Clients einen Stapel und klicken Sie auf **Rückgängig-Vorschau…**. Prüfen Sie die umgekehrten Änderungen an `neverd`. **Stapel rückgängig machen** betrifft nur erfolgreiche, noch nicht rückgängig gemachte Änderungen. Konflikte, fehlende Sicherungen, spätere Gateway-Aktionen und seit der Vorschau geänderte Dateien werden einzeln übersprungen. Andere Server und später geänderte Einstellungen bleiben erhalten. Prüfen Sie nach der Konfliktlösung denselben Stapel erneut, um die übrigen Clients zu bearbeiten. Starten Sie nur die geänderten Clients neu.

Der Verlauf zeigt die letzten 50 Stapel mit Änderungen, den neuesten zuerst. Er enthält Ergebnisse, aber keine Konfigurationsinhalte. Gelöschte Sicherungen können das Rückgängigmachen verhindern. Für ältere Vorgänge ohne Stapelaufzeichnung nutzen Sie den **Sicherungsverlauf** des jeweiligen Clients.

**Selektiv rückgängig machen und Unterbrechungen prüfen.** Wählen Sie vor der Vorschau alle Clients ab, die unverändert bleiben sollen. Nur erfolgreiche, noch nicht rückgängig gemachte Änderungen sind wählbar. Starten Sie Harness nach einer Unterbrechung neu und prüfen Sie den Wiederherstellungsverlauf. Die letzten 50 Vorgänge können auch abgebrochene Versuche enthalten. Harness gleicht den offenen Eintrag mit Datei und Sicherung ab, ohne erneut in die Client-Datei zu schreiben. Prüfen Sie unbestätigte Ergebnisse selbst. Nicht gestartete Schritte werden übersprungen.

**Sicherungen verschlüsseln…** ist optional. Nach Bestätigung werden bestehende Sicherungen der aktuellen Profile und alle künftigen Sicherungen in diesem Harness-Datenverzeichnis verschlüsselt. Bis dahin bleiben alte Sicherungen direkt lesbar. Client-Einstellungen, Vorgangsverlauf und alte Sicherungen anderer Profile sind ausgenommen. Bewahren Sie die Systemanmeldedaten und `client-backups/protection` auf. Geht eines davon verloren, sind Sicherungen eventuell nicht mehr lesbar. Entsperren Sie bei Bedarf den Anmeldedatenspeicher und aktualisieren Sie die Ansicht. Nach einer Unterbrechung können noch unverschlüsselte Dateien vorliegen. Schließen Sie die Umstellung mit **Verschlüsselung prüfen…** ab. Ohne Schlüssel wird nicht im Klartext weitergeschrieben.

Nach dem Aktivieren der Verschlüsselung finden Sie **Schlüssel und Übertragung** in der Sicherungsübersicht.

- **Wiederherstellungsschlüssel erstellen**: Speichern Sie vor einem Zugriffsverlust eine neue `.ndkey`-Datei außerhalb des Harness-Datenverzeichnisses. Bewahren Sie sie sicher und getrennt von den Sicherungen auf. Wer beides hat, kann die Daten lesen. Bei Verlust der Systemanmeldedaten wählen Sie **Zugriff wiederherstellen**. Sie benötigen die passende Datei und die intakte Schutzdatei. Nachträglich lässt sich kein Schlüssel zur Entschlüsselung erstellen. Unter Windows können Sie einen lokalen Pfad wie `D:\Offline keys\recovery.ndkey` direkt eingeben. Verwenden Sie einen neuen Dateinamen und keine `..` im Pfad.
- **Verschlüsselungsschlüssel wechseln** verschlüsselt geschützte Verläufe neu und erstellt eine neue Wiederherstellungsdatei. Bewahren Sie diese bei einer Unterbrechung auf und wählen Sie **Schlüsselwechsel fortsetzen**. Frühere Exporte benötigen den jeweils damaligen Schlüssel.
- **Verschlüsselte Sicherungen exportieren** erstellt für aktuelle Profile einen neuen Ordner `client-backups`. Übertragen Sie den gesamten Ordner und den Schlüssel getrennt. Aktivieren Sie auf dem neuen Gerät die Verschlüsselung und prüfen Sie unter **Von anderem Gerät importieren** die Vorschau. Vorhandene Verläufe werden übersprungen. Der Import verschlüsselt die Versionen lokal neu, ohne Einstellungen zu ändern. Prüfen und bestätigen Sie die Wiederherstellung separat. Sie fügt nur den verwalteten Eintrag `neverd` mit lokalen Pfaden hinzu oder entfernt ihn und überspringt Konflikte.

**Systemwechsel.** Harness nutzt den macOS-Schlüsselbund, Windows DPAPI oder den Linux Secret Service. Ändern Sie unter macOS beim Umleiten eines Clientprofils nicht den Wert von `HOME` für das Konto. Unter Linux muss der Dienst in der aktuellen Desktopsitzung laufen und entsperrt sein. Unter Windows gewährt eine Kopie des Verzeichnisses `credentials` einem anderen Konto keinen Zugriff. Verwenden Sie in jeder Richtung den verschlüsselten Export mit der passenden `.ndkey`-Datei statt der Systemanmeldedaten. Erstellen Sie nach dem Import nötigenfalls einen eigenen Wiederherstellungsschlüssel für das Zielgerät. Bewahren Sie das Original bis zur erfolgreichen Wiederherstellung auf.

**Wiederherstellung in der Oberfläche prüfen.** Die `.ndkey` des Quellgeräts entsperrt den Export, nicht den lokalen Verlauf am Ziel. Mit `gh workflow run harness-native-backups.yml --ref dev` testen Sie den Ablauf, ohne Ihre Profile zu ändern. Der Test bedient `neverd-harness-gui` auf allen drei Systemen mit temporären Profilen, legt Sicherungen an, wechselt den Schlüssel und stellt den Zugriff nach einem Neustart ohne gespeicherte Systemanmeldedaten wieder her. In allen sechs Richtungen prüft er zuerst, dass der Import keine Einstellungen ändert. Erst danach folgen Vorschau und Bestätigung der Wiederherstellung.

**Systemeigene Auswahldialoge.** Unter „Schlüssel und Übertragung“ können Sie eine neue `.ndkey` speichern oder eine vorhandene öffnen. Wählen Sie für den Export den übergeordneten Ordner, für den Import den Ordner `client-backups` selbst. Der Test prüft die übernommenen Pfade und ob die Auswahl beim erneuten Öffnen und Abbrechen erhalten bleibt. Er erfordert AppKit unter macOS, den Windows Common Item Dialog oder GTK 3 unter Linux. Ein Qt-Quick-Ersatzdialog gilt nicht als Erfolg.

**Wenn das System fragt, ob die Schlüsseldatei ersetzt werden soll**, kehren Sie mit „Abbrechen“ zum Speicherdialog zurück und wählen Sie einen freien Namen. Auch wenn Sie das Ersetzen bestätigen, gibt der Dialog nur den Pfad zurück. Beim Erstellen eines Wiederherstellungsschlüssels und beim Wechsel des Verschlüsselungsschlüssels verhindert Harness beim Anwenden der Änderungen das Überschreiben. Der vorhandene Schlüssel bleibt unverändert.

**Wenn der Vorgang blockiert wird.** Prüfen Sie, ob der Schlüssel zur Sicherung passt. Speichern Sie den Schlüssel unter einem freien Dateinamen. Wählen Sie für den Export einen beschreibbaren Ordner, der noch kein `client-backups` enthält. Die GUI-Tests verwenden Dateinamen mit chinesischen Schriftzeichen, Leerzeichen, `#` und der Zeichenfolge `%23` sowie Exportpfade mit mehr als 300 Zeichen. Sie prüfen, dass der Verlauf mit einem falschen Schlüssel gesperrt bleibt und dass ein belegter Name oder fehlende Schreibrechte weder vorhandene Dateien noch den Verlauf oder die Client-Einstellungen verändern.

### Verbindung testen

Wählen Sie bei einem passenden Eintrag **Verbindung testen**. Harness startet ein neues Gateway, führt den MCP-Handshake aus und liest `tools/list`. Sie sehen den öffentlichen Namen und die Quelle (MCP-Server oder Prozess-Plugin). Nur aktive Quellen mit externem Zugriff werden gestartet. Es werden weder Modellanfragen noch `tools/call` gesendet.

Das Ergebnis zeigt, ob der Client, sein MCP-Modul oder nur das Gateway die Namen bestätigt hat. Harness sucht den Client im `PATH` und verwendet ein temporäres Profil, das nur dieses Gateway enthält. Es installiert keine Pakete und kopiert keine Zugangsdaten.

- **Codex CLI, Claude Code, Grok Build, Cursor, GitHub Copilot CLI und Qwen Code** liefern die Werkzeugnamen direkt. Copilot nutzt eine Offlinesitzung. Qwen liest das Initialisierungsereignis des lokalen Befehls `/about`.
- **OpenCode** übergibt die Werkzeugdefinitionen an einen temporären lokalen Anbieter, der nur die Namen zurückgibt. Sind keine Namen verfügbar, prüft Harness die Verbindung mit `mcp list`.
- **OMP (Oh My Pi)** nutzt das offizielle MCP-Modul. Dazu müssen `bun` und `omp` im `PATH` liegen und `omp` auf das installierte Paket `@oh-my-pi/pi-coding-agent` verweisen. Bei einer eigenständigen Binärdatei ohne Modul stammen die Ergebnisse nur vom Gateway.
- **Gemini CLI** benötigt Node.js und das neben der CLI installierte Paket `@google/gemini-cli-core`. Ohne dieses Modul prüft `mcp list` nur die Verbindung.
- **VS Code** öffnet ein temporäres Fenster mit eigenem Profil und Erweiterungsverzeichnis. Harness startet nur `neverd` und liest die von `vscode.lm.tools` veröffentlichten Namen. Dafür ist eine kompatible Desktopversion nötig (`code` im `PATH` oder die App am Standardort unter macOS). Auch die portable Version verwendet ein separates temporäres Profil.
- **Kiro, Windsurf (Cascade) und Claude Desktop**: Aktualisieren Sie `neverd` im gewohnten Client oder starten Sie den Client neu. Testen Sie bei bestehender Verbindung erneut. Bei Registrierungen aus dem Tool-Center prüft Harness, ob eine aktive Verbindung dieselbe Liste per `tools/list` angefordert hat. Das gilt auch als Ersatzprüfung für VS Code. Anmeldedaten werden weder gelesen noch kopiert. Bestätigt wird die vom Gateway gesendete Liste, **nicht** die Auswahl oder Freigabe des Clients. Ohne Treffer erscheint nur das Gateway-Ergebnis.

**Prüfen Sie die Namen im Desktop-Client.** Melden Sie sich dort bei Bedarf an. Klappen Sie `neverd` im MCP-Serverbereich von Kiro, in den MCP-Einstellungen von Windsurf Cascade oder im Konnektormenü von Claude Desktop auf. Vergleichen Sie die Namen mit dem Tool-Center und prüfen Sie, welche Tools aktiviert sind. Zeigt Harness etwa `lab__stamp` und `math__square`, aber der Client hat das zweite Tool deaktiviert, zählt nur `lab__stamp`. Ein Verbindungsstatus oder eine Anzahl bestätigt keine Namen. Ändern Sie nicht die Berechtigungen, um die Listen anzugleichen.

Sichern Sie für einen temporären Test die Client-Konfiguration **vor dem Start der App**. Verwenden Sie ein eigenes Profil und prüfen Sie das tatsächlich verwendete Verzeichnis. Unter macOS reicht eine Änderung von `HOME` nicht aus, um Claude Desktop zu isolieren. Schon vor der Anmeldung kann die App beim Start Einstellungen überschreiben.

Ist die Client-Prüfung nicht verfügbar oder schlägt sie fehl, kennzeichnet das Fenster die Ergebnisse des Gateways. Ist die Liste trotz erfolgreicher Verbindung leer, prüfen Sie den externen Zugriff und testen Sie erneut. Projektrichtlinien und Freigaben gelten in der eigentlichen Sitzung weiterhin.

### Manuelle Konfiguration

Wählen Sie **Externe Clients verbinden → Konfiguration kopieren**. Der erzeugte Eintrag enthält den tatsächlichen CLI-Pfad und das Datenverzeichnis. Für Clients im Format `mcpServers` sieht die Konfiguration mit dem Standardverzeichnis so aus:

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

Andere Formate verwenden dieselbe ausführbare Datei und Argumentliste. `serve --stdio` ist das private Desktop-Protokoll. [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) stellt nur MCP-Werkzeuge bereit, keine Unterhaltungen, Projektaktionen, Modellzugangsdaten oder verbundene Workbench-Sitzung. Ressourcen, Prompts und HTTP werden nicht weitergeleitet.

## Weg eines Aufrufs

```text
neverd-harness-gui ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. Das Fenster ruft [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml) über die bestehende Verbindung auf. Wie die CLI nutzt es [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) und [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) zur Prüfung und zum atomaren Speichern der Einstellungen. Das Auflisten startet keine Programme und zeigt keine Argumente.

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) registriert die aktivierten, für den jeweiligen Nutzer freigegebenen Quellen in dessen [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp). [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) hält die genauen Registrierungen für einen Modellschritt oder eine Gateway-Verbindung fest. Das Werkzeug `search` des Servers `docs` heißt `docs__search`. Lange oder nicht portable Namen erhalten ein Hash-Suffix. Verwenden Sie den angezeigten Namen.

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) initialisiert den Prozess, liest alle Seiten von `tools/list` und leitet `tools/call` unter Beibehaltung des Eingabeschemas weiter. Der Anbieter prüft die Argumente. Als destruktiv oder ausdrücklich nicht schreibgeschützt markierte Werkzeuge werden ausgelassen. Der separate ND-Adapter [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) prüft weiterhin die Dateiidentität und liest Ressourcen.

4. Für ein [Prozess-Plugin](plugin-host.md) bindet [`installProcessTools`](../../lib/tools/ProcessTools.cpp) die Aktionen über [`ProcessActions`](../../lib/plugin/ProcessActions.cpp) ein. Verfügbar sind nur eigenständige `read`-Aktionen ohne Oberfläche, mit `context: "none"` und ohne benötigte Hostdienste. Aus dem Rückgabewert 9 wird `{"data":9}`. NPH verarbeitet Abbrüche. Das Schließen eines Clients beendet nur dessen eigene Anbieter.

## Berechtigungen und Fehlersuche

**Prüfen Sie das Programm selbst, nicht nur seine Angaben.** Es läuft mit Ihren Benutzerrechten ohne Sandbox. Auch MCP-Werkzeuge ohne Annotationen können verfügbar sein. Argumente werden lokal gespeichert und dürfen keine Geheimnisse enthalten. Ergebnisse können in die Modelleingabe und den Verlauf gelangen.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **Werkzeug fehlt:** Prüfen Sie Verzeichnis, Aktivierung und Freigabe. Starten Sie nach einer neuen Registrierung oder Freigabe einen neuen Harness-Lauf oder verbinden Sie den Client erneut. Widerruf, Deaktivierung oder Änderung des Eintrags blockiert beim nächsten Prüfen weitere Aufrufe, selbst wenn die alte Liste den Namen noch zeigt. Bereits begonnene Arbeit wird nicht rückgängig gemacht.

- **Initialisierung fehlgeschlagen:** `doctor` prüft lokale Dateien und Katalogköpfe, nicht den Verbindungsaufbau. Korrigieren oder deaktivieren Sie die genannte Quelle und versuchen Sie es erneut. `remove` entfernt nur den Eintrag, keine Dateien.

- **Regressionstest:** Bauen Sie die CLI und Testprogramme mit aktivierten Tests. Prüfen Sie anschließend Protokoll, Anbieter und Arbeitsbereich lokal. Ein kostenpflichtiges Modell ist nicht erforderlich.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

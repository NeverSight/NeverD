**Languages**: [English](harness-tools.md) | [简体中文](zh-CN/harness-tools.md) | [繁體中文](zh-TW/harness-tools.md) | [日本語](ja/harness-tools.md) | [한국어](ko/harness-tools.md) | [Français](fr/harness-tools.md) | [Deutsch](de/harness-tools.md) | [Español](es/harness-tools.md) | [Italiano](it/harness-tools.md) | [Русский](ru/harness-tools.md) | [العربية](ar/harness-tools.md)

[← Documentation index](README.md)

# Harness Tool Center and MCP gateway

Register a program once in Harness. Each external CLI needs one MCP entry for the gateway, not a copy of every program's configuration. **The catalog is shared; running processes and request IDs are not.** You do not need to keep the Qt window open.

## Register a source

In `neverd-harness-gui` open **Workspace settings → General → Tool Center**, or start it with `--show-tool-center`. Choose a local executable and enter one argument per field without shell quoting. For a process plugin select its manifest and its [Tools catalog](tools-layer.md). Registration does not install packages or scan the project.

By default the source is enabled but neither consumer can use it. Select **NeverD Harness** (`agent`), **External clients** (`external`), or both. These changes are saved immediately. For example, after replacing the paths below, both consumers can use the documentation server, but only Harness can call the math plugin:

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

`tools.json` in the Harness home stores sources and grants. It is not the plugin's own catalog. To use a separate home, pass `--data-dir` to the window, management CLI and gateway. A grant covers the entire source. All external clients using that home share the same external grant.

## Connect an external client

Open **Connect external clients** in Tool Center. Each row shows the user configuration path and registration status, not a live connection test. Choose **Refresh** to recheck after an external edit.

Click **Connect** next to the client you want, then restart that client. This registers just `neverd` for your account. It does not install the CLI, start any tools or approve calls. For example, `codex exec` may still require approval.

- Codex CLI: `~/.codex/config.toml` (or `$CODEX_HOME/config.toml`). Check with `codex mcp get neverd`.
- Claude Code: `~/.claude.json` (or `$CLAUDE_CONFIG_DIR/.claude.json`), not the project's `.mcp.json`. Check with `claude mcp get neverd`.

Other user configuration files (defaults):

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

Connect, test and disconnect use the path shown in the row. If the path changes, refresh and check it again. For OpenCode, if both `opencode.json` and `opencode.jsonc` exist, set `OPENCODE_CONFIG` to the intended absolute path instead of letting Tool Center guess.

Use the same environment for Qt and the client. Tool Center leaves invalid files (including empty JSON or JSON with comments), symbolic links, linked directories and files with multiple hard links untouched. Reconnecting preserves disabled tools and approval rules. If `neverd` points elsewhere, add the gateway manually under another name.

**Disconnect** appears only for an unchanged gateway created by Tool Center. Before removing it, Harness rereads the file and checks the `NEVERD_HARNESS_REGISTRATION` marker, command and data directory. It leaves the other client, other servers and tool grants alone. Restart the affected client.

Manual and older entries without a marker remain unmanaged, even if they match. Customized, disabled or conflicting entries are protected too. To remove an entry manually, verify its command and data directory first. Only then run `codex mcp remove neverd` or `claude mcp remove --scope user neverd`.

### Backup history and restore preview

Before **Connect**, **Disconnect** or **Restore** changes a file, Harness saves the entire file or records that it was absent. By default it keeps the latest 10 versions per registration in `client-backups` under the Harness data directory, including any previous single backup. Backup failure stops the edit. Refresh, previews, tests and no-ops do not create versions.

Open **Backup history** beside the client. Choose a time and action, newest first. Each version shows the state **before** that action. Review the proposed addition (`+`) or removal (`-`) of `neverd`, then click **Restore** and restart the client. The preview omits unrelated settings and environment variables. Other servers and later edits stay in place. To undo a restore, choose **Before restore**.

If the file changes after preview, refresh and review it again. No write is offered for a match, a protected gateway, a manually deleted file or an invalid backup. Only undoing the latest change to an otherwise unchanged file can restore the exact original bytes or remove the file Tool Center created.

In **Backup history**, set **Backups to keep** to 1–50 and click **Save**. If fewer versions will fit, review the number to be deleted before confirming. **Delete version…** removes just the selected backup, even the last one. **Clear old backups…** keeps only the newest without changing the limit. Deletion is permanent. These actions affect only this registration’s backups, not current client settings or other clients. If the list changes, review it again.

**Keep backups private.** The file may contain credentials. Base64 is not encryption. Do not upload the backup or copy it over your current settings.

### Backup overview

Open **Connect external clients → Backup overview**. For each current registration, check the backup count, latest local time, limit and file sizes. Totals include the index and its listed archives, not unrelated files or unavailable registrations. A client with no snapshots can still use a little space for its policy.

Select clients or **Select all**. **Set limit…** applies a limit of 1–50, even before the first backup. **Clear old backups…** keeps only the newest per selected client without changing limits. Review what each client will keep and lose and the estimated space freed. **Cancel** writes nothing. **Apply changes** rechecks the selection before writing. If a history changed, refresh and preview again. Deletions are permanent; client settings stay untouched.

**Restore several clients.** Select clients and choose a version for each (newest by default). **Preview restore…** shows their `neverd` changes together. Clients without backups are omitted. Cancel to revise your choices. **Restore** rechecks each client and skips conflicts, matches and files or backups changed since preview. Other clients can still be restored. Each write saves a **Before restore** version and preserves later changes to other settings. Check the results and restart only the restored clients.

**Undo a batch.** Open **Restore history**, choose a batch by time and client, then choose **Preview undo…**. Review the reverse `neverd` diffs together. **Undo batch** only targets successful changes not already undone. Conflicts, missing backups, later gateway operations and changes since preview are skipped independently. Other servers and later preferences stay intact. After resolving a conflict, preview the same batch again to retry the remaining clients. Restart only the clients changed by the undo.

History lists the last 50 batches that changed a client, newest first. It records outcomes, not configuration contents. Deleting a backup can make an operation impossible to undo. For restores made before history was available, use the individual client’s **Backup history**.

**Selective undo and recovery.** Before previewing, uncheck any clients you want to leave alone. Only successful changes that have not been undone are selectable. If a restore or undo stops midway, restart Harness and check **Restore history**. Interrupted attempts can also appear in the last 50 batches. Harness compares the file and backup with the pending operation. It never replays a client edit. Check unconfirmed entries manually; unstarted entries are skipped.

**Encrypt backups…** is optional. Confirm to encrypt existing backups for the current profiles and all future backups in this Harness data directory. Old backups remain readable without conversion until you opt in. Live settings, operation history and other profiles are not encrypted. Keep the system credential and the `client-backups/protection` file: losing either can make backups unreadable. If locked, unlock the system credential store and refresh. If conversion stops, some files may still be plaintext. Use **Verify encryption…** to finish. A missing key blocks edits rather than saving a plaintext backup.

**Keys and transfer** is in Backup overview after encryption is enabled.

- **Create recovery key** before losing access. Save a new `.ndkey` outside the Harness data directory and keep it private, separate from the backups. Anyone with both can read them. If you lose the system credential, use **Recover access** with this file and the intact protection marker. Without prior setup, a lost credential cannot be replaced to unlock the data. On Windows you can type a local path such as `D:\Offline keys\recovery.ndkey` directly. Use a new filename and omit `..`.
- **Rotate encryption key** re-encrypts protected histories and creates a new recovery file. If interrupted, keep the new file and choose **Resume rotation**. Older exports still require the key that matched them when exported.
- **Export encrypted backups** creates a new `client-backups` folder for the current profiles. Transfer the complete folder and the key separately. Enable encryption on the new device, choose **Import from another device** and preview the import. Existing histories are skipped. Import re-encrypts versions locally without editing settings. To restore, preview and confirm separately: only the managed `neverd` entry changes, using local paths. Conflicts are skipped.

**Moving between systems.** Harness uses macOS Keychain, Windows DPAPI or Linux Secret Service. On macOS, keep the account’s `HOME` unchanged when redirecting a client profile. On Linux, sign in to a desktop session with a running, unlocked Secret Service. On Windows, copying the `credentials` directory to another account does not move access. In either direction, use the encrypted export and its matching `.ndkey`, not the system credential. After import, create a recovery file for the destination if it does not have one. Keep the source copy until you have verified a restore.

**Checking a restore in the GUI.** The source `.ndkey` opens the export, not the destination’s local history. To test without touching your own profiles, run `gh workflow run harness-native-backups.yml --ref dev`. The workflow drives `neverd-harness-gui` with temporary profiles on all three systems. It creates backups, rotates the key, restarts without the system credential and recovers access. For each of the six transfer directions it checks that import leaves settings alone, then previews and confirms a separate restore.

**Native file pickers.** In **Keys and transfer**, use **Choose key file…** to save a new `.ndkey` or open an existing one. With **Choose folder…**, select the parent directory for export but the `client-backups` directory itself for import. The workflow checks the returned paths and that reopening and cancelling keeps the previous choice. It requires AppKit on macOS, the Windows Common Item Dialog or GTK 3 on Linux; the Qt Quick fallback does not count.

**If the system asks to replace a key file**, cancel to return to Save and choose an unused name. Even if you confirm replacement, the picker only returns the path. When creating a recovery key or rotating the encryption key, Harness blocks the write on **Apply changes** and leaves the existing key intact.

**If the operation is blocked.** Check that the key matches the backup. When saving, choose an unused filename. For export, choose a writable folder that does not already contain `client-backups`. The GUI tests use filenames with Chinese characters, spaces, `#` and literal `%23`, and export paths longer than 300 characters. They check that a wrong key leaves the history locked and that a name collision or a lack of write permission leaves existing files, history and client settings unchanged.

### Test connection

For a matching registration, click **Test connection**. Harness starts a fresh gateway, performs the MCP handshake and reads `tools/list`. The results show each public name and whether it comes from an MCP server or a process plugin. Only enabled sources with external access participate. No request is sent to a model and no `tools/call` is issued.

The results distinguish names confirmed by a client or its MCP module from those reported only by the gateway. Harness looks for the client on `PATH` and uses a temporary profile containing just this gateway. It does not install packages or copy your credentials.

- **Codex CLI, Claude Code, Grok Build, Cursor, GitHub Copilot CLI and Qwen Code** report tool names directly. Copilot uses an offline session; Qwen reads the initialization event for the local `/about` command.
- **OpenCode** passes its tool declarations to a temporary local provider that returns only names. If no names are available, Harness checks connectivity with `mcp list`.
- **OMP (Oh My Pi)** uses the official MCP module. Both `bun` and `omp` must be on `PATH`, with `omp` pointing to the installed `@oh-my-pi/pi-coding-agent` package. A standalone binary without the module only gets gateway results.
- **Gemini CLI** uses Node.js and `@google/gemini-cli-core` installed alongside the CLI. Without that module, `mcp list` checks the connection, not the names.
- **VS Code** opens a temporary window with a separate profile and extensions directory. Harness starts only `neverd` and reads the names published by `vscode.lm.tools`. The check needs a compatible desktop build (`code` on `PATH` or the standard macOS app). This isolation also applies to portable installations.
- **Kiro, Windsurf (Cascade) and Claude Desktop**: in the client you already use, refresh `neverd` or restart the client. Keep it connected and test again. For a Tool Center registration, Harness checks whether a live connection requested the same `tools/list`. This also works as a fallback for VS Code. No sign-in data is read or copied. This confirms the list sent by the gateway, **not** which tools the client kept or approved. Without a match, only gateway results are shown.

**Check the names in the desktop client.** Sign in there if prompted. Expand `neverd` in Kiro’s MCP servers panel, in Windsurf’s Cascade MCP settings, or in Claude Desktop’s connector menu. Compare the names and enabled states with Tool Center. For example, if Harness lists `lab__stamp` and `math__square` but the client disables the latter, count only `lab__stamp`. If the client shows just a connection or a count, the names remain unverified. Do not change permissions to make the lists match.

For a disposable test, back up the client configuration **before launching the app**. Use a separate profile and verify the directory the client actually uses. On macOS, changing `HOME` alone does not isolate Claude Desktop. A normal launch can rewrite preferences even before sign-in.

If client discovery is unavailable or fails, the window labels the gateway results. If a successful test lists no tools, check external access and retest. Project policies and approvals still apply in real sessions.

### Manual configuration

Choose **Connect external clients → Copy configuration**. The generated entry uses the actual CLI path and data directory. For a client that reads `mcpServers`, this is the equivalent with the default home:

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

For other formats use the same executable and argument array. Do not use `serve --stdio`: that is the private desktop protocol. [`gateway --stdio`](../tools/neverd-harness/gateway/Gateway.cpp) is a tools-only MCP server. It does not export the conversation, project actions, model credentials or attached workbench session. It does not proxy resources, prompts or HTTP.

## How a call reaches a provider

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

1. The window calls [`manageTools`](../tools/neverd-harness-gui/ui/ToolCenter.qml) over its existing connection. [`ToolCommands`](../tools/neverd-harness/ToolCommands.cpp) and [`ToolCatalog`](../tools/neverd-harness/runtime/ToolCatalog.cpp) validate and atomically save the same settings as the CLI. Listing sources does not start them or display their arguments.

2. [`ToolHub`](../tools/neverd-harness/runtime/ToolHub.cpp) selects enabled sources with the consumer's grant and registers them in that consumer's [`NphTools`](../tools/neverd-harness/runtime/NphTools.cpp). A model step or gateway connection freezes the exact registrations through [`ToolRegistry`](../lib/tools/ToolRegistry.cpp). A server named `docs` offering `search` appears as `docs__search`. Long or nonportable names receive a digest suffix; use the advertised name.

3. [`StdioMcpClient`](../tools/neverd-harness/runtime/StdioMcpClient.cpp) initializes the process, follows `tools/list` pages and forwards `tools/call` with the original input schema. The server validates the arguments. Tools marked destructive or explicitly non-read-only are skipped. The separate ND adapter [`AnalysisSession`](../tools/neverd-harness/runtime/AnalysisSession.cpp) retains its file identity check and resource reads.

4. For a [process plugin](plugin-host.md), [`installProcessTools`](../lib/tools/ProcessTools.cpp) binds actions through [`ProcessActions`](../lib/plugin/ProcessActions.cpp). Only independent headless `read` actions with `context: "none"` and no required host services are available. A return value of 9 becomes `{"data":9}`. Cancellation goes through NPH; closing a client retires only its own providers.

## Permissions and troubleshooting

**Trust the executable, not just its annotations.** Programs run as your user, outside a sandbox. An unannotated MCP tool may still be available. Arguments are saved locally; keep secrets out of them. Results may enter model input and history.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **Missing tool:** check the home, enabled flag and grant. Start a new Harness run or reconnect after adding or granting access. Revocation, disabling or changing the catalog entry blocks subsequent calls when rechecked, even if an old list still shows the name. It does not undo work already started.

- **Initialization failed:** `doctor` checks local files and catalog headers, not the live handshake. Fix or disable the named source and retry. `remove` removes only the entry, not the files.

- **Regression check:** after building the CLI and fixtures with tests enabled, run the local protocol, provider and workspace tests. No paid model is needed.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```

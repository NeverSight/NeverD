# NeverD Harness terminal workspace

Run `ndh-tui --project .` in an existing Harness project to resume its selected
main conversation. Run `ndh-tui` to restore the last workspace. On first use,
the welcome screen lets you open or create a project. Type to filter the menu,
move with the arrow keys and press Enter to select. The long command is
`neverd-harness-tui`.

The full-screen workspace uses the Harness GUI's graphite reading colors.
The welcome mark collapses in small windows. At 100 columns or more, opening
an evidence record shows it beside the conversation. Narrower terminals give
the record the full width. Press Esc to return to the same conversation.

## First question

If the API URL or model needs attention, press **F9** on the welcome screen
or in a conversation. You can still read saved messages and evidence before
configuring a provider.

1. Type or paste an API URL over the selected suggestion, or press Tab to
   accept it. Use Up/Down to move between fields, Left/Right on the protocol
   to switch it, and Ctrl-U to clear a field.
2. Type a model ID or press **F3** to browse models. If the provider requires
   an API key, enter it before browsing. Type to filter the list, then press
   Enter to select or Esc to return to the form.
3. Press **F5** to save or Esc to cancel. If you tried to send a question
   before setup, your draft is still in the editor. Review it and press
   **F5** in the conversation to send it.

Harness masks the API key and saves it in its normal credential store.
Existing installations use their saved model and tool access settings.

## Keyboard shortcuts

| Key | Action |
| --- | --- |
| F2 | Find a conversation, switch projects or objects, or configure a provider. You can filter the list while a send is pending. Press Enter to switch once Harness acknowledges the input. |
| Enter | Send or queue when the terminal confirms bracketed paste support. On other terminals, insert a newline. In a picker, select the highlighted row. |
| Ctrl-F | Search the current conversation, including long replies. Type a phrase, choose an occurrence with the arrow keys and press Enter to jump to the highlighted passage. F4 opens evidence from that turn. Esc from the passage returns to the latest messages. |
| Ctrl-L | Choose the interface language for this session. |
| Ctrl-N | Insert a newline in the draft. |
| F5 | Send the draft, or queue it when a turn is running. Bracketed paste preserves tabs and empty lines, and normalizes CRLF to one newline. Pasted text stays in the editor until submitted. |
| F6 / F7 | Add the draft to the running turn / stop that turn. |
| F3 | Read current activity and the input queue. |
| F4 | Inspect saved evidence from the conversation. Select an earlier reply by its question to find evidence the assistant did not cite. Choose a record with Enter. PgUp/PgDn scroll within its displayed byte range. N opens the next range, P the previous range and R the first. Press A to attach it to the next question or Esc to return. |
| Ctrl-P | Open the command list, including the interface language and tool access for all chats. |
| Ctrl-R | After a backend disconnect, reopen the same project and conversation. Check the saved conversation before restoring interrupted input from Ctrl-P. Restoration only fills an empty draft. |
| F8 | Review pending analysis objects. |
| F9 | Configure the API URL, protocol, model and optional API key. |
| PgUp / PgDn | Scroll through the conversation or the open evidence. |
| F10 | Save and close the workspace. |

## Interface language

The terminal starts in the language saved by the Harness GUI for the selected
`--data-dir`, including the GUI's choices to follow the workbench or system.
A new store follows the workbench. Use `ndh-tui --language ja` to override the
language for one launch, including help and startup messages.

Press **Ctrl-L** on the welcome screen or in a conversation. You can also
choose **Interface language** from **Ctrl-P** or **F2**. Select a language by
its own name or filter by code. The change applies to the open terminal and
its Harness session, leaving saved preferences, messages and drafts intact.

The [same 11 languages as the GUI](../neverd-gui/app/Languages.def) are
available. Codes are `en`, `zh-CN`, `zh-TW`, `ja`, `ko`, `fr`, `de`, `es`, `it`,
`ru` and `ar`. Use a terminal and font that support the chosen script.

Terminals that handle bidirectional text receive logical Unicode. When
pkg-config finds FriBidi 1.0 or later at build time, the VS Code terminal
also gets Arabic shaping for read-only text. Set `NEVERD_TUI_BIDI=visual`
to use this rendering on another cell-based terminal, or
`NEVERD_TUI_BIDI=logical` to leave ordering to the terminal. The editor,
evidence bytes, search queries and saved messages keep their original text.

## Conversation and evidence

Evidence attachments retain the exact ID of the saved record. To let the model
read its contents during a follow-up, select **Ctrl-P → Tool access for all
chats → Read only**. Ctrl-P also lets you review or remove a draft attachment.

The terminal client starts a matching `neverd-harness serve --stdio` and opens
a workspace session. If a standalone GUI is using the same data directory,
close it, then enter `r` at the terminal's startup prompt. The next client
restores the saved conversation. Shell scripts can continue using `ndh run`.

## Build

Harness-enabled repository builds and desktop builds include the target.
All three build paths compile the [NeverSight FTXUI fork](https://github.com/NeverSight/FTXUI)
directly from `third_party/FTXUI`. Initialize the recorded revision from the
NeverD repository root before configuring. The standalone terminal needs Qt
6.12 Core and LinguistTools, CMake 3.24 or later and a C++20 compiler. Make
the matching Harness CLI and its runtime helpers available from the installation
or on `PATH`.

```sh
git submodule update --init third_party/FTXUI
cmake -S tools/neverd-harness-tui -B build-harness-tui -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-harness-tui --target neverd-harness-tui
build-harness-tui/bin/ndh-tui --project /path/to/project
```

For local terminal work, edit the files in `third_party/FTXUI` and rerun the
build command. CMake picks up local changes without downloading a second copy
or generating patched sources. When sharing a change, push the tested commit
to the fork's `main` branch first, then stage `third_party/FTXUI` in NeverD to
record that revision. See [third-party sources](../../third_party/README.md).

For a standalone test build, set
`-DNEVERD_HARNESS_TEST_CLI=/path/to/neverd-harness` (or `neverd-harness.exe`
on Windows). Keep the matching worker and runtime libraries in their installed
layout. To test first use, languages and saved conversations, run

```sh
ctest --test-dir build-harness-tui -C Release -R '^NeverDHarness[.]Terminal(Startup|Languages|Bidi|Session)$' --no-tests=error -V
```

The startup test configures a provider before and after project creation,
checks missing URL and model prompts, and verifies that saving settings
keeps the draft without sending it.

The language test checks translated help, setup and error messages in every
GUI language. It also switches languages during a saved chat and verifies the
draft, the language of the next model request and the original GUI preference.
Builds with FriBidi additionally check Arabic display and search.

The session test restores a temporary project through a macOS or Linux PTY or a
Windows ConPTY. It checks that the first question includes the old conversation
and F4 displays the real worker's disassembly. The test starts a follow-up
in English, switches the interface to Japanese and verifies that the draft
and attached evidence survive. The loopback model reads and cites that record.
Reopening in Simplified Chinese checks the session ID, citation, attachments
and unsent draft.
The `terminal_only` input of the Desktop GUI workflow builds the current TUI and
runs the session test on macOS and Windows against pinned official runtime packages.

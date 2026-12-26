# NeverD Harness terminal workspace

Run `ndh-tui --project .` in an existing Harness project to resume its selected
main conversation. Run `ndh-tui` to restore the last workspace or open the
project picker on first use. The long command is `neverd-harness-tui`.

| Key | Action |
| --- | --- |
| F2 | Find a conversation, switch projects or objects, or configure a provider. Type in the picker to filter. |
| Enter | Send or queue when the terminal confirms bracketed paste support. On other terminals, insert a newline. In a picker, select the highlighted row. |
| Ctrl-N | Insert a newline in the draft. |
| F5 | Send the draft, or queue it when a turn is running. Multiline pasted text stays in the editor until submitted. |
| F6 / F7 | Add the draft to the running turn / stop that turn. |
| F3 | Read current activity and the input queue. |
| F4 | Inspect saved evidence from the conversation. Select an earlier reply by its question to find evidence the assistant did not cite. Choose a record with Enter, page through its contents, and press A to attach it to the next question or Esc to return. |
| Ctrl-P | Open the command list, including tool access for all chats. |
| Ctrl-R | After a backend disconnect, reopen the same project and conversation. Check the saved conversation before restoring interrupted input from Ctrl-P. Restoration only fills an empty draft. |
| F8 | Review pending analysis objects. |
| PgUp / PgDn | Scroll through the conversation or the open evidence. |
| F10 | Save and close the workspace. |

On first use, open **F2 → Configure model provider**. Enter the protocol,
endpoint and optional API key. Press **F3** to fetch the provider's model
list, type to filter, and select a model with Enter. Esc returns to the form.
You can also enter a model ID directly. Press **F5** to save.
The API key is masked and saved by Harness in
its normal credential store. Existing installations use their saved model and
tool access settings. `--data-dir` selects the Harness store. `--language`
selects the interface language. Terminal menus support English and Simplified
Chinese (`--language zh-CN`) and default to the workbench language. Other
workbench languages use English terminal menus with localized runtime messages.

Evidence attachments retain the exact ID of the saved record. To let the model
read its contents during a follow-up, select **Ctrl-P → Tool access for all
chats → Read only**. Ctrl-P also lets you review or remove a draft attachment.

The terminal client starts a matching `neverd-harness serve --stdio` and opens
a workspace session. If a standalone GUI is using the same data directory,
close it, then enter `r` at the terminal's startup prompt. The next client
restores the saved conversation. Shell scripts can continue using `ndh run`.

## Build

Harness-enabled repository builds and desktop builds include the target.
The terminal client also builds independently against Qt 6.12 Core and
LinguistTools with CMake 3.24 or later and a C++20 compiler. CMake fetches
the pinned FTXUI source. For a standalone build, make the matching Harness
CLI and its runtime helpers available from the installation or on `PATH`.

```sh
cmake -S tools/neverd-harness-tui -B build-harness-tui -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-harness-tui --target neverd-harness-tui
build-harness-tui/bin/ndh-tui --project /path/to/project
```

On Unix, configuring with `-DNEVERD_HARNESS_TEST_CLI=/path/to/neverd-harness`
enables the terminal session test for an independent build. Its companion
worker provides the test evidence. Run `ctest --test-dir build-harness-tui -R
NeverDHarness.Terminal --output-on-failure` to exercise the PTY workflow with
a local fixture model.

# NeverD Harness terminal workspace

Run `ndh-tui --project .` in an existing Harness project to resume its selected
main conversation. Run `ndh-tui` to restore the last workspace. On first use,
the welcome screen lets you open or create a project. Type to filter the menu,
move with the arrow keys and press Enter to select. The long command is
`neverd-harness-tui`.

In a narrow split, the welcome screen shortens action names. Type either
the short or the full name to find an action. Press **Ctrl-L** to switch
languages, **F9** to set up the model or **F10** to quit.

The full-screen workspace uses the Harness GUI's graphite reading colors.
The welcome mark collapses in small windows. At 100 columns or more, opening
an evidence record shows it beside the conversation. Narrower terminals give
the record the full width. Press Esc to return to the same conversation.
When the header cannot fit both names, it keeps the active conversation
title. The header and conversation lists keep both ends of long names
so a version number or other identifying suffix stays visible. When you
search for a word in the middle, the list shows that word and keeps
the suffix when space allows. In a narrow side chat, **↳** marks the
side chat title. Press Esc while composing to return to the main chat.

On 16-color terminals the NeverD label and code keywords use the terminal's
bright yellow. Set `NO_COLOR=1` to use your terminal's default colors.
Text selections use reverse video in both modes.

For mouse navigation, start with `ndh-tui --mouse`. Use the wheel to read
older messages and evidence or move through a list. Click a row to select
its action, a category to switch groups, or a shortcut such as **F4 Evidence**
to open its view. In chat, click the model name, context meter, attachment
count, queue or tool access setting to inspect it. Dragging off a control
cancels a click. Confirmations and approvals still require the indicated
keys. Leave out `--mouse` to keep the terminal's usual mouse selection and
copy behavior.

## First question

If the API URL or model needs attention, press **F9** on the welcome screen
or in a conversation. You can still read saved messages and evidence before
configuring a provider. If a draft brings you to setup, resizing the
terminal changes the length of the reminder. Your text and attached
evidence stay in the conversation until you return.

For [subscription sign-in](../neverd-harness/README.md#subscription-sign-in),
press **F6** in the provider form and choose **Sign in with Grok** or
**Sign in with OpenCode Go**. Press **Enter** to open the verification
page or use the address shown. **Ctrl-Y**, then **Y**, copies just the
code through OSC 52. Confirm the code on the provider's page. **Esc**
cancels sign-in. If the code expires, press **Enter** to try again.
For Go, choose a subscribed workspace and check **Use balance**: enabling
it can charge overages to your balance. Press **F5** to save. The provider
form now edits only the model ID. Use **F6 → Switch** and **F5** for another
saved subscription. **F6 → Sign out…** restores the previous API settings.
For API providers:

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
Leave the key field blank to keep a saved key. To remove it, choose **F6 →
Remove saved key** and confirm. The key field shows the pending removal.
Press **F5** to save or **Esc** to discard the change. Typing a replacement
key cancels the pending removal.
Existing installations use their saved model and tool access settings.

For a custom API serving multiple model families, open **F9 → F6** and
toggle **Automatic (by model)**. Choose the fallback protocol with Left or
Right and press **F5**. The runtime [chooses a route for each model](../neverd-harness/README.md#model-configuration-and-execution)
when a turn starts. A fixed protocol stays fixed until you opt in.
Subscriptions manage their own routing.

## Resume, check a source and follow up

1. Press **Ctrl-K** to search conversations across projects. If you already
   typed a filter in the **F2** workspace, **Ctrl-K** searches all projects
   with that text. **Esc** restores the workspace filter and selection.
   Titles, pin status, drafts and pending approvals appear together. Select
   a chat with Enter. Use **Ctrl-S** to put a draft aside before trying
   another question.
2. Ask a question and press **F5**. For an earlier answer, press **Ctrl-F**,
   type a phrase and press Enter. **F6** in search offers a case-sensitive
   filter and a choice of questions, replies or both. After a jump,
   press **Ctrl-G** or **Alt-G** to move to the next or previous occurrence.
3. Press **F4** and choose a saved source. **Ctrl-F** searches the current
   page. Enter or Down moves to the next match and Up moves to the previous
   one. Esc closes search. Use **A** to attach the displayed evidence to the
   current draft, or Esc to keep reading the chat.
4. Press **Ctrl-P**, type `/preview` and press Enter. Choose **Draft
   attachments** to check the evidence ID. Press Enter to read the saved
   evidence. If several records are attached, select one by ID first.
   Esc goes back one step at a time, through the attachments and preview
   to the draft. You can also open `/attachments` directly from
   Ctrl-P. Both commands leave the draft intact. Ask the follow-up and
   press **F5**.
5. To explore independently, use **Ctrl-B** to open a side chat. While
   composing there, Esc returns to the main chat. Each has its own draft,
   queue, attachments and model overrides.

The attachment summary shows the saved evidence ID, address and revision
when available. It keeps quoted text and file excerpts searchable. Press
**R** to see the stored reference as JSON, including the fields sent with
that attachment. Press R again or Esc to return to the summary. After
reading the JSON or opening the original evidence, you can resume at the
same passage even if the width changed. In a list of records you can also
open a reference from `/context` and choose
**Details** to inspect its fields.

The context preview compares usage with the threshold for compaction,
as in the Harness GUI. A new model profile can have a saved conversation
without a matching measurement. The preview says when usage is unavailable
and only shows a next-input estimate when the runtime supplies one.
You can still inspect the saved messages and draft attachments.

The status line shows output tokens per second (TPS) when space and timing
data allow. A tilde marks an estimate. The last reading stays visible during
a pause or after cancellation. A completed reply uses model request time,
including the wait for the first token and excluding tool and approval waits.
Switching chats clears the reading. A reopened chat can show the most recent
rate saved in that chat. Side chats skip inherited replies.

## Work with another conversation

Use `/related` to find other main conversations in the current project that
share an exact excerpt, saved evidence or a location on the same file version.
Type part of a title or the reason for the match, or start with
`/related <filter>`. **Enter** opens the latest matching question. **Esc**
leaves your draft in place. After switching, use `/back` to return. This
lookup is local and excludes archived conversations and unsent drafts.

Both features below start off. They require full tool access in a standalone
project and are available from a main chat. Use **Ctrl-P** to open either
command while keeping your draft in place.

* **Same project.** Open `/coordination`, select the first row and choose
  **Collaborate** or **Verify existing work**. Optionally set a short public
  label. Press **F5** to review and **Y** to confirm. Repeat in a second main
  chat and ask a question there. Only work started after joining appears
  in the list. Select a peer to open its chat, inspect its evidence or preview a
  verified report. Participating models see the label, activity and result
  references. Each chat keeps its own transcript and drafts. Return to
  **Independent** to leave.
* **Another machine.** Open `/collab`, enter your
  [NeverD Collab](../neverd-collab/README.md) server and channel, then
  press **F5** to review the destination and **Y** to confirm. If you left
  **Token file** empty, enter your token in the masked field. Anyone in
  that channel can read posts. Select a message
  to read it or reply. **F5** previews your message, **Esc** returns to
  editing and **Y** sends. **Ctrl-K** leaves the preview without sending
  and opens conversation search. If a receipt is missing, **Retry** reuses
  the same request. **Esc** from the inbox keeps receiving updates. Use
  **Disconnect** to stop. Only the read position survives a restart.

An agent token adds a separate [**Agent collaboration** menu](#cross-machine-collaboration).
While enabled, new tasks from that peer can trigger paid requests even with
the panel closed. Use **Stop local agent** to end the grant. See the
[limits and billing rules](../neverd-harness/README.md#agent-collaboration-separate-opt-in).

## Review an image before sending

1. Open `/image` or choose **Add images** in the **@** menu. With an existing
   draft, press **Ctrl-P** first. For a single file you can use
   `/image /absolute/path/to/screenshot.png` directly.
2. Use **F3** to browse, or enter one absolute local path per line and press
   **F5** to preview. Quoted paths, local `file:` URLs and spaces escaped by
   macOS or Linux terminals work too. In an empty image field, **F6** reads
   a screenshot from the clipboard of the machine running the TUI. This
   requires a graphical session.
3. Use **N** and **P** to switch images, **+** and **−** to zoom, the arrows
   to pan and **0** to fit. With `--mouse` you can scroll to zoom and drag
   the enlarged image. **Esc** returns to the path list, even while an
   image is loading. **Y** adds the reviewed batch to the draft.
4. Check `/attachments` to preview a draft image or remove it with **D**.
   Back in the conversation, **F5** submits the draft, even with no text.
   To use a previous image in a follow-up, open `/messages`, select the
   original question, choose **View image** and press **A**.

The viewer draws into ordinary terminal cells and uses a brightness ramp
with `NO_COLOR`. The runtime saves a normalized PNG in the project. Original
paths and camera metadata stay out of the model request. Each message can
include up to eight still images, subject to the desktop decoder's format
and size limits. A model that lacks image support leaves the draft intact.
Check **Advanced run settings → Image input** in `/advanced` or remove
the images. Older runtimes without image storage omit the attachment action.

## Keyboard shortcuts

While a task runs, **F5** queues the next request without changing the
current task. **F6** adds a correction now. The shortcut bar marks the
Enter action when the terminal supports it. To change the default, open
**/settings → General → Enter while a task is running**, choose an action
and press **F5** to save. The GUI and TUI use the same preference in the
same Harness home. F5 and F6 in chat work independently of that choice.

To use an already queued message as a correction, open **/queue** (or
**F3**, then **Enter**), select the message and press **F6**. This sends
the selected message and its saved context, not the draft in the editor.
Other messages keep their order. Stopping a task pauses the queue.

| Key | Action |
| --- | --- |
| F1 | Search shortcuts and common commands. Press Esc or F1 again to return. |
| / | In an empty draft, browse local commands. Tab completes a command. To leave an existing draft in place, use Ctrl-P and type the command with its leading slash. |
| Ctrl-K | Search projects and chats. Use Left and Right to filter results and F6 for actions on one result. |
| Ctrl-B | Open side chats. |
| Ctrl-S | Stash or swap a chat draft. In the file editor, save to disk. |
| Up / Down | Move between visible rows of a draft or multiline field. Up with an empty draft opens earlier questions. |
| F2 | Find a conversation, switch projects or objects, or configure a provider. You can filter the list while a send is pending. Press Enter to switch once Harness acknowledges the input. |
| Enter | With confirmed bracketed paste, send when idle or use the selected follow-up action (queue by default) during a task. On other terminals, insert a newline. In a picker, select the highlighted row. |
| Ctrl-F | Search the current conversation, including long replies. Choose an occurrence and press Enter. Ctrl-G and Alt-G move between matches. F4 opens that turn’s evidence. Esc returns to the latest message. |
| Ctrl-L | Choose the interface language for this session. |
| Ctrl-T | Open the conversation map without changing the draft. In the file editor, switch buffers. |
| Ctrl-N | Insert a newline in the draft. |
| F5 | Send the draft, or queue it when a turn is running. Bracketed paste preserves tabs and empty lines, and normalizes CRLF to one newline. Pasted text stays in the editor until submitted. |
| F6 / F7 | Add the draft to the running turn / stop that turn. |
| F3 | Read current activity and the input queue. |
| F4 | Inspect saved evidence from the conversation. Select an earlier reply by its question to find evidence the assistant did not cite. Choose a record with Enter. PgUp/PgDn scroll within its displayed byte range. N opens the next range and P the previous one. For complete reference tables, N and P jump between groups of 24 rows. R toggles raw text on verified source and reference views or jumps back to the first range of a paged record. Press A to attach it to the next question or Esc to return. |
| Ctrl-P | Open the command list, including the interface language and tool access for all chats. |
| Ctrl-R | Recall a previous prompt. After a backend disconnect, reopen the same project and conversation. Check the saved conversation before restoring interrupted input from Ctrl-P. Restoration only fills an empty draft. |
| F8 | Review pending analysis objects. Use Y or N for one request, or F6 for a project rule. |
| F9 | Configure the API URL, protocol, model and optional API key. F6 in this form opens advanced settings, credential controls, connection tests and server limits. |
| PgUp / PgDn | Scroll through the conversation or the open evidence. |
| F10 | Save and close the workspace. |

Long drafts and multiline settings wrap to fit the window. The caret follows
the displayed column across tabs and wide characters. Wrapping and resizing
leave the stored text alone. Use **Ctrl-N** to add a line break to a draft.
Each literal tab in these inputs appears as `⇥`.

## Find an action

Open **F1** to look up a key or action without leaving a draft, a form,
a file or a review. Combine a group or action with a key, for example
`editor Ctrl + S`. Spaces around `+` are optional. `Return` finds `Enter`, and
`F1` finds the help shortcut without matching `F10`.
Matching entries appear by area, with the current area first. Use the
arrow keys or PgUp/PgDn to scroll, Ctrl-U to clear the filter and Esc
to return to the same place. Keys shown in this guide are for reference.

Press **Ctrl-P** at any point in a draft. With an empty search box, Left and
Right cycle through Quick access, Chat, Context, Project, Research, Settings
and All. Start typing to search across every group. You can use translated
labels or a command such as `/resume release notes`. Tab completes the command
and Enter selects it. Pasted text in the chat stays in the draft.
In a list, **Ctrl-W** removes the last search word and **Ctrl-U** clears the filter.

**Ctrl-K** accepts several words in any order across a project and its
conversation titles. Matches include IDs and project paths. Left and Right
switch between all, pinned, draft, running and approval views. Press **F6**
on a result to see its full title and path, pin it, change its name or export
it without leaving the current conversation. The selected row shows the
project path and the time of the last message in your local time zone.

| Area | Commands | What you can do |
| --- | --- | --- |
| Navigation | `/workspace`, `/resume`, `/next`, `/previous`, `/back`, `/forward` | Switch projects and conversations, then revisit a previous location. |
| Conversation | `/new`, `/rename`, `/pin`, `/export`, `/archive`, `/archived`, `/delete`, `/related` | Manage conversations and find chats with shared references. `/export notes.md` creates a new file. `/export` also offers clipboard export. |
| Collaboration | `/coordination`, `/collab` | [Share work in one project or connect to a channel](#work-with-another-conversation). |
| Side chats | `/side`, `/main`, `/inherited`, `/history`, `/prompts` | Browse side chats and inherited messages, or recall an earlier question. `/history` opens prompt history in the main conversation and side chat history in a side chat. |
| Replies | `/map`, `/find`, `/messages`, `/links`, `/outline`, `/copy`, `/edit` | Find questions and citations, ask about a passage, open a file location or copy a code block. `/copy 2` selects the second most recent completed reply. |
| Alternatives | `/branch`, `/fork`, `/rewind`, `/transfer` | Continue from a message, rewind to a question or review what will be quoted in a new chat. |
| In progress | `/stash`, `/queue`, `/progress`, `/stop`, `/execution` | Swap drafts, edit queued questions, inspect active tools and review a turn’s execution. |
| Context | `/context`, `/image`, `/attachments`, `/detach`, `/preview`, `/compact`, `/usage` | Add an excerpt or image, check what the next request will include, manage summaries and set usage alerts. Type **@** at the start of a word at the end of the draft to add context. |
| Objects | `/objects`, `/inspect`, `/evidence`, `/approvals`, `/review` | Select an object, inspect a function, revisit saved evidence, answer approval requests and review proposed changes. |
| Project | `/project`, `/files`, `/open`, `/create`, `/tabs`, `/git` | Manage the project, preview and edit local files, and review changes in Git. |
| Research | `/research`, `/goal`, `/memory`, `/experts`, `/batch` | Review the research log, manage a persistent goal, edit scoped notes, configure experts and preview batch work. |
| Models | `/model`, `/chatmodel`, `/effort`, `/connection`, `/advanced`, `/advisor` | Test a provider, change per-chat overrides or ask for a second opinion. Use `/chatmodel inherit` and `/effort inherit` to follow the global settings again. |
| Workspace | `/settings`, `/prompt`, `/access`, `/tools`, `/backups`, `/updates` | Edit instructions by scope, change tool access, manage sources, clients and backups, and check for updates. |
| Interface | `/appearance`, `/language`, `/help`, `/quit` | Save appearance preferences, temporarily switch languages and review the keyboard guide. |

Commands are available when their target exists. For instance, `/detach`
requires an attachment. GUI aliases include `/attach`, `/chat`, `/config`,
`/log`, `/shortcuts` and `/undo`. Copy actions show a confirmation before
writing to the terminal clipboard via OSC 52. If the terminal blocks OSC 52,
use Markdown export or the terminal's own text selection.

## Ask an expert

The terminal and desktop show **Ask an expert** when the connected Harness
CLI supports questions. With an older CLI, `/experts` still offers checked
assignments and batches. Update the CLI to enable questions and follow-ups.

In a main or side chat choose **`/experts` → Ask an expert**. Enter a name
and question. The form warns if the chat needs Full access, at least two
agents or a delegation depth of one or more. Opening it leaves your settings
unchanged. **F5** saves a multiline field. **F5** on the form dispatches the
question. The optional token and time limits default to 0 (unlimited).
Time includes the queue. The expert uses the configured model and its
own history; it does not consume the draft. On a wide terminal the heading
shows the active count or the latest question's status.

Select an active question to **Send update**, inspect **Details** or
**Cancel** just that job. Choose **Refresh** to reload the team. Press **F6**
on a question in the list for its JSON receipt. Select a
finished question to read the answer and press **Enter** to follow up by
name. No file is checked or published. For a checked delivery instead,
choose **New assignment** and provide the trusted checker and destination.
See [expert questions and checks](../neverd-harness/README.md#ask-and-redirect-an-expert)
for the shared runtime requirements and the equivalent CLI options.

## Cross-machine collaboration

In a full-access main chat, open **Ctrl-P → /collab** to
[connect manually](#work-with-another-conversation) or use
`/collab /private/a.json` to prefill the form from the same trusted
[profile as the CLI](../neverd-harness/README.md#cli-profiles-and-events).
Press **F5** to review the destination and token file, then **Y** to connect.
Never paste a token into the command or chat. Reading and writing channel
messages does not start a model. Disconnect before changing servers.

To work without manual forwarding, connect a different agent identity on
each machine. Choose **Agent collaboration → Enable for this chat**, set
the other agent's name, then press **F5** to review the model, peer and
limits. Confirm with **Y**. Both grants are off by default. The
default is **4 rounds per machine and no spending limit**. To enable a
cap, select **Set a local spending limit** and fill in both USD fields.
Review the reservation before confirming a cap. The default wait option
lets either side start first. To start a task, choose one of the actions
below, write the brief and press **F5** to review, then **Y** to send.

- **Assign as written** sends the public task without a local planning call.
- **Divide work** asks the local model to contribute and send a brief.
- Select a task by thread number to read its brief and result. Results are
  untrusted text, not commands. Everyone in the channel can read them.
- **Esc** returns to the channel, then **Esc** again returns to your chat
  without stopping the listener. The main model can delegate while it works
  on another part. Reopen **/collab → Agent collaboration** to see progress
  or **Stop local agent**. Use **Disconnect** in the inbox to leave the
  channel. Exiting the runtime ends the grant. Nothing reconnects on restart.

See [NeverD Collab](../neverd-collab/README.md#two-agents-no-manual-relay)
for the local two-client setup and channel visibility rules.

## Work with a reply

Press **Ctrl-T** or open `/map` for the current conversation. Type a question, heading,
saved quote, follow-up, citation number or research step to filter the list. For
example, `/map [1]` finds each occurrence of the first numbered citation.
Press **Enter** to open a saved record and **Esc** to see the cited line.
The map uses the same numbered links as the transcript. Examples in code
blocks stay literal. Opening a destination leaves the draft intact.
Open the map again to resume at the current section or citation.

Open `/messages` to select a saved question or reply. The reply outline
jumps to a heading or code block. Choose a numbered block to copy it, add it
to the draft or attach it with a link to the original message. **Details** opens
the whole block. Chat wraps prose between words when space allows. For code
and tables it keeps the original spacing and uses the available columns.
Headings, emphasis, links and fenced code use the reading theme. The terminal
uses the GUI's language names and fenced code aliases.

### Ask about one passage

In the main chat, open `/messages`, highlight a question or reply and press
**F6** for details. Use **Ctrl-F** to find the passage and **F6** to select it.
Adjust the selection with the arrow keys or drag with `--mouse`. Press
**F5** on the selection to open **Ask separately**. To ask about the entire
message, choose **Ask separately** directly from its actions.

Review the quote with **F6**. **Enter** opens the follow-up editor from the
reader. In the editor, **Enter** inserts a line, **Esc** saves the draft and
**F5** sends it. The model receives the selected passage, your question and
the earlier turns in this thread. It gets no tools or main conversation
history. **Esc** returns to chat while the answer streams. Reopen the
thread from `/map` to see its progress. **F7** stops the follow-up and
keeps its question as a draft. Quitting asks before stopping active work.
If the URL or model is missing, **F5** saves the question and opens model
settings. **F9** opens the same settings directly. Saving or cancelling
returns to the selected passage. Press **F5** again when ready to send.

If the runtime disconnects during an edit, press **Ctrl-R**, then
**Ctrl-P → View interrupted input · Follow-ups**. Check the quote and
press **Enter** to restore the question in that thread. If the draft or
answer version changed, you can still copy the interrupted text. Recovery
never sends a request or puts the question in the main draft.

Use `/map` or the message's **Follow-ups** entry to return. Each answer
version keeps its own thread. Selecting a different passage while a draft
exists asks before changing the quote. In the follow-up reader, **F6**
offers **Go to source** and the option to quote a specific answer back into
the main draft. Confirm with **Y** to attach it.

Use a matching CLI for passage threads and related chats. With older
runtimes, the terminal keeps the existing Quote and side chat actions.

### Try another answer

Open `/messages` in the main conversation or a side chat. Updates added to a
running task appear between the original question and the answer.

* On a reply, **Regenerate answer** repeats the question with all accepted
  updates. **Edit and resend** opens the last accepted update, or the question
  if there were no updates.
* Select a specific update to revise it while keeping the question and earlier
  updates. Select the original question to start over without its updates.

In the editor, **Enter** inserts a line and **F5** opens the preview. Check
the inputs and their original references. **Esc** returns to editing.
**Y** sends the revision. Later updates stay with the previous answer.
Your current draft and its attachments stay in the composer.
Use `/edit` to change saved text without sending a request.

Each answer keeps the follow-ups written under it. **Previous answer** and
**Next answer** restore the selected version and its follow-ups without
contacting the model. The answer number appears beside NeverD. Press **F4**
to inspect evidence from that turn or **Esc** to return to the composer.
These actions need a runtime with reply versions and an idle conversation.

### Open links and evidence

In `/links`, press **Enter** to visit a file location. For a file inside the
project, **F6** offers **Copy file path** and **Show in folder**. Confirm the
destination with **Y** or press **Esc** to return to the filtered list.
macOS and Windows select the file. Linux opens the containing directory.

Numbered evidence links in a reply appear as `[1]`, `[2]` and so on. With
`--mouse`, click a number to open the verified record. With the keyboard,
press **F4** and choose the citation. Press **A** to attach it to your draft
or **Esc** to return. Opening a record does not attach it.

**Ctrl-F** can find the full evidence ID and reveals the original Markdown
at the match. Press **Esc** to return to the short citations. In **Details**,
Markdown markers stay visible in a quieter color so that selection, copying
and quoting all use the same source text.

### Select part of a reply, file or evidence record

On an evidence page, **Ctrl-Y** with no selection previews a copy of the
current page. Formatted source omits the record header. Use **R** first
to copy the raw page. Confirm with **Y**, or press **Esc** to return
without writing to the clipboard.

Open **Details** on a message or code block, preview a file, or read a saved
record with **F4**. For a formatted cross-reference table, press **R** first
to see the original text.

1. Press **Ctrl-F** and search for the passage. Press Enter to choose the
   exact occurrence, then **F6** to select it. Without a search, **F6** begins
   at the visible file range or the top of the reader. With `--mouse`, drag
   across the text in either direction.
2. Use the arrow keys to extend the selection. Home and End move to the
   edges of the displayed line. Space sets a new starting point.
3. Press **Enter** to quote the selection in your draft, **Ctrl-B** to ask
   about it in a new side chat from the main conversation, or **Ctrl-Y** to
   copy it. Review the text and press **Y** to confirm. Esc returns to your
   selection. Press Esc again to resume reading.

A quoted message keeps a link to the selected occurrence. A file or evidence
excerpt is a text attachment. Press **A** outside selection mode to attach
the saved evidence record by ID. A side question stays in its own draft
until you send it. Esc returns to the original draft.

You can also choose **Quote** in the message menu, leave the desired text in
the quote editor and press **F5**. For repeated text, choose a line and column.

Use **Go to source** on an attachment in `/context` or on a sent message.
Harness checks both the message ID and the saved position. Older desktop
selections can use a position in rendered Markdown. If the position no
longer matches, the reader shows the saved quote. You can attach a sent
reference again without editing the earlier message.

Choose **Timing and usage** on a response to see cache hits, reasoning
effort and time spent waiting and streaming. Enter opens the recorded data.
**Execution** shows calls from that response. Filter to failed calls, copy
their details, or open any result. If a call has saved evidence, Enter opens
it and Ctrl-Y offers to copy the call. For a recorded subtask in the same
chat with full tool access, **Ctrl-B** offers a follow-up in the draft.
Review it before sending.

## Browse a local path

To add a group of analysis objects, open `/objects` and choose **Add multiple
files…**. Paste one absolute local path or `file:///` URL per line. Quotes
around a path are optional. Press **F5** to review the project and files,
then **Y** to add them. **Esc** returns to the list you entered. A directory,
an unreadable file or a remote path blocks the whole selection before import.
Adding files preserves the draft and does not start analysis or send a turn.

Choose **Copy · Project folder** in `/project` to review and copy the full
directory. File locations use paths relative to this directory. In the
editor, **Ctrl-O → Copy file location** includes both line and column.
With a compatible terminal, press **Y** to copy using OSC 52. Esc cancels.

Press **F3** when a path field shows **Browse…**. This works for opening or
creating a project, adding or relocating an analysis object, exporting a
conversation and choosing files or folders in settings. Type part of a name
to filter the list. Enter opens a folder or returns the selected path to
the original form. **F6** offers locations, sorting by name or size, hidden
files and refresh. In a folder picker you can also create a subfolder after
confirming its full path.

Esc restores the original input and cursor. Review the filled path and
press Enter to apply it. For export, enter the Markdown file name before
browsing to keep it when you select another folder. A relative export path
starts in the project that owns the conversation.

## Files and Git

Use `/files` to read a project file without opening an editor. Enter expands
a folder. Type parts of a path in any order to narrow the list. For example,
`/files chapter notes:12-18` shows the matching files in expanded folders.
Press Enter to highlight the lines. Use **A** to attach the displayed range,
**Ctrl-G** or **Ctrl-L** to jump to another location and **Ctrl-O** to edit
at that line.
At a specific column, the preview highlights one character and **A** attaches
the line containing it. Without a location, **A** attaches the file. Enter
lists all actions. Esc returns to the filtered list.

The preview keeps line numbers visible as you scroll. Press **Alt-Z** to
turn wrapping off and use Left and Right to pan across long lines. **Ctrl-F**
brings a match into view. **Ctrl-Y** offers to copy the file location. With
text selected, it offers to copy the text instead. Quoting part of a file
includes the relative path and line range in the attachment title. To copy
the file preview, press **Enter** and choose **Copy original text**.

In a trusted Git project, the two marks beside a changed file show staged and
working-tree status. **F6** opens file actions, including either diff when available.
Status comes from the last Git refresh. Opening the file picker never runs Git.

Open an editor directly with `/open notes.md:12:4` or create a file with
`/create notes.md`. **Ctrl-P** in the editor searches the listed files and
open buffers. Type a path or a few words and an optional line, line and column,
or range. Enter jumps to that location. If a file name itself ends with a
colon and digits, an exact file name takes precedence. Esc cancels the picker
without changing the current buffer. Esc in the editor returns to chat and
leaves the buffer open. **Ctrl-O** from chat returns to the open buffers.

The editor detects the language from the file name and the beginning of the
file. Use **Ctrl-O → Select language mode** to pick another language, turn
off highlighting with **Plain text**, or return to **Automatic**. You can
search by name or extension. In a file preview, press **Enter** for the same
choice. The preview and each open editor keep their own display mode.

| In the file editor | Action |
| --- | --- |
| Ctrl-O | Open file actions, including line operations, location history, copy and reload. |
| Ctrl-P, Ctrl-T, Ctrl-N, Ctrl-W | Browse files, switch buffers, create a file or close the current buffer. |
| Ctrl-G or Ctrl-L | Go to a line or column, or enter a range such as `12-18` to review an excerpt before attaching it. |
| Ctrl-F, Ctrl-R | Find or replace. Set **Find in selection** to a range such as `2-5` to restrict the operation. Leave it empty to use the whole file. Apply with F5. |
| F3, F4 | Go to the next or previous match. |
| Alt-Z | Toggle word wrap. This option is also in the file actions menu. |
| Ctrl-Z, Ctrl-Y | Undo or redo. |
| Ctrl-S or F5 | Save the current buffer. Use the buffer list to save all files. |

The editor checks for changes on disk before saving. Review a conflict before
reloading because a reload discards local edits. Files share the desktop
editor's UTF-8, project boundary and size checks. Files containing terminal
control characters cannot be edited here.

Open `/git` in a trusted project. Local Git filters and hooks can run. The
Git view covers working and staged changes, file and line staging, commits,
history, comparisons, remotes and explicit fetch and push actions.
In a diff, **F7** and **F8** move between changes in the current file.
**N** and **P** step through the next and previous files in the same group
of working, staged or committed changes. **Ctrl-O** from a working
change opens the corresponding file line when available. Esc returns to
the change. The editor marks added, modified and removed lines with **+**,
**~** and **-** when the saved file matches the reviewed working changes.
Use **F7** or **F8** to preview the change at the cursor or the next or
previous block. Press Esc to return. Click a marker with `--mouse` to review
that block. Markers disappear while you edit. **Ctrl-O** offers file history
and available working or staged diffs after you trust the project.

In **Compare side by side**, a subtle background marks the changed part of
paired lines. Use **Left** and **Right** to scroll both columns together
while the line numbers stay in place. Press **S** and enter the leftmost
row number or a range to stage or unstage just those rows. The confirmation
shows the complete selected lines, including both sides of a replacement.

## Tools and backups

When NeverD asks to add an analysis object, press **F8** and choose the
request. **Y** allows it once and **N** declines it once. To remember a
decision, press **F6** and choose the rule. Verify the requesting project
and directory before confirming. A request can belong to a different project
from the chat you are reading.

In `/settings` → **General**, choose whether the current project should use
the workspace default, always ask, allow automatically or decline
automatically. Press **F5** to review a project change and **Y** to save it.
Earlier runtimes offer only the workspace default and one-time decisions.

Use `/tools` to review a tool source. Enabling the source, granting Harness
access and granting external clients access are separate choices. On a
narrow screen the full confirmation question scrolls with the program path.
Press **Y** to apply the change or **Esc** to return to the same source,
search and action without changing access.

Select **Connect external clients**. Choose a client to
review the exact configuration path before confirming a change. After
registration, **Test connection** says whether the client verified the list
or only the gateway reported it. A timeout or changed configuration clears
the result. Esc returns to the client list.

Use **Backup history** for one client or `/backups` for several. Review
the affected profiles and the proposed gateway settings before a restore.
Refresh a stale preview before trying again. Keep recovery keys separate
from exported backups.

## Interface language

The terminal starts in the language saved by the Harness GUI for the selected
`--data-dir`, including the GUI's choices to follow the workbench or system.
A new store follows the workbench. Use `ndh-tui --language ja` to override the
language for one launch, including help and startup messages.

Press **Ctrl-L** on the welcome screen or in a conversation. You can also
choose **Interface language** from **Ctrl-P** or **F2**. Select a language by
its own name or filter by code. The change applies to the open terminal and
its Harness session, leaving saved preferences, messages and drafts intact.

To change the language saved for both applications, open **Ctrl-P → /appearance**.
Font sizes and the theme in that form affect the GUI. Terminal fonts come from your terminal emulator.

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

For a function, open `/inspect`, choose the analysis object and enter a name
or address. **Disassembly** and **Pseudocode** use source colors for complete
records whose metadata matches the object address and revision. Press **R**
to check the original text, including the metadata line. An unexpected header,
partial page or mismatch leaves the source text visible in its original form.

For Lua, Java, Python, Web, Wasm and .NET documents, choose the file in
`/inspect`. Document menus need a CLI and worker with document support.
If an older CLI asks for an address, update the CLI and worker together.
Java and Python also offer **Components**. Press **Enter** in a list to
filter by name or ID. Press **Enter** again to open the member or function
by its saved ID. You can also set **Component ID** or **Function ID**
directly. Clearing a field restores the worker default.

Choose **Find** in that menu or press **F** while reading a document.
Choose the scope, type a literal search of up to 256 characters and press
**Enter**. Searches ignore case and preserve spaces. Press **Ctrl-U** to
clear a previous query. You can search member names, function names,
source text and VM instructions where available. For
archives, select the member before searching its contents. **Ctrl-F**
still searches just the open page.

Use **N** to see more matches. Press **Enter** to pick a result by its
line label, text or function ID. A source line and a VM row both count
from one. A VM row can differ from the instruction address. **P** returns
to the saved results and remembers the chosen row. Searching a document
does not submit a prompt or change the draft.

**Source** shows the text or recovered body. On a VM document, use **Enter**
to switch between source and **Instructions**. **N** finishes the current
saved record before requesting the next set of lines. **P** returns to the
previous saved page or list without repeating the read. Press **A** to attach
the page to your draft. A partial or mismatched record stays readable as raw
text. Only a verified document location offers a workbench jump.

The **Cross references** view shows the direction, count, addresses and
locations of a complete table. Use **N** and **P** to jump by groups of 24
or scroll one row at a time. **Ctrl-F** searches across all groups. Resizing the terminal keeps
the current row in view. Press **R** to check the stored text and again to
return to your place in the table. Incomplete or malformed tables open as
plain text. Press **Enter** for actions on the verified record. Individual
table cells cannot open a file or run a command.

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
6.12 Core, Gui, Concurrent and LinguistTools, CMake 3.24 or later and a C++20
compiler. Include Qt's image format plugins for formats such as JPEG and
WebP. Browsing local files and previewing images work without a display
server. Make the matching Harness CLI and its runtime helpers available
from the installation or on `PATH`.

```sh
git submodule update --init third_party/FTXUI
cmake -S tools/neverd-harness-tui -B build-harness-tui -G Ninja -DCMAKE_BUILD_TYPE=Release
python3 -B scripts/build.py build-harness-tui --target neverd-harness-tui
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
layout. Optionally set `-DNEVERD_HARNESS_TEST_COLLAB=/path/to/neverd-collab`
to include the real terminal and loopback peer test. To run all terminal fixtures, use

```sh
ctest --test-dir build-harness-tui -C Release -R '^NeverDHarness[.]Terminal' --no-tests=error -V
```

The startup test configures a provider before and after project creation,
checks missing URL and model prompts, and verifies that saving settings
keeps the draft without sending it.

Use a CLI built from the same revision for the complete suite. The side chat
test checks that a quoted answer reaches the main composer before another
keystroke can save the old draft. The image test reopens a draft after the
source files are removed, checks the normalized PNG in a follow-up and
sends an image without text in a separate side chat. The file tests cover concurrent edits,
Unicode, line ranges and a 60,000-line document. The syntax fixture checks
language selection, a multiline comment spanning hundreds of lines and an
unchanged save after undo. The tool fixture registers a temporary profile,
checks discovery without an installed client and restores the original state.
Git tests use a disposable local repository and verify the actual index
after resizing a split diff and unstaging a pair of rows. They also verify that
an unsaved edit hides the controls for staging that working change. The path
fixture browses Unicode file names, cancels a folder creation and saves a
conversation to the selected directory. Reply tests cover duplicate passages,
clipboard output in a private PTY and missing sources. The Linux package
check cancels a slow request, retries against a loopback manifest and stops
before downloading an update.

The sharing test uses two saved chats and an isolated HTTP fixture. It
checks independent drafts, restricted access, token masking, rejected
posts, retries with the same request ID and a bounded agent exchange. The
POSIX sign-in test uses a local CLI fixture to check the code screen, copy
confirmation, retry and cancellation without contacting an identity provider.

With a matching runtime, the revisions test switches main and side answers,
reopens a saved conversation and checks the drafts and request count.
The related chats test distinguishes the latest matching question from
similar or unsent excerpts. The passage test checks exactly what reaches
the model, stops a streaming follow-up and reopens the saved draft. The
approvals test declines a single request, cancels a proposed rule, verifies
a saved rule after restart and resets it. With the real worker, the revision
evidence test restores an earlier answer, checks that **F4** targets that
turn, attaches its record and checks the next question after reopening.
The reply updates test edits a correction, switches answers with different
numbers of updates and finds the original evidence from a search result.
The navigation test also checks that a file moved during confirmation cannot
open a stale destination.

The session, inspection, mouse, history and evidence-page tests need a worker
that fingerprints and disassembles the sample ELF. The desktop fixture SDK
supplies synthetic identities and listings, so the real-engine handoff job
requires all five results by name on each platform. Standalone builds using
an installed CLI run these tests with its matching worker.

The mouse test uses terminal cell positions to navigate a saved conversation,
open citations in left-to-right and right-to-left text, attach evidence,
switch between wide and narrow layouts and choose a language. The workspace
test edits a wrapped Unicode draft, resizes the terminal and verifies the
exact saved draft. The inspection test checks the original evidence ID,
table layout, raw data and fallback behavior for malformed cross references.

The language test checks translated help, setup and error messages in every
GUI language. It switches languages during a saved chat and verifies the
command palette, settings, draft, language of the next model request and
original GUI preference.
Builds with FriBidi additionally check Arabic display, search and the order
of percentages and output rates with mouse navigation on and off.

Windows ConPTY and the macOS and Linux PTYs share the history, transcript
search, evidence paging, queue and model catalog tests. The backend suspension
and raw input mode tests use POSIX signals and termios on macOS and Linux.
The POSIX inspection test also delivers the CLI reply and the evidence
notification together, which can happen when a local read finishes quickly.

The full project build with `NEVERD_WORKER_REAL_ENGINE_TESTS=ON` adds
`NeverDHarness.TerminalScriptDocuments`. It reads a JavaScript file across
pages, opens a .NET method by its recorded ID, switches views and reopens
the attached source. It checks name, source and instruction searches,
including a later results page, a resized pane and a return to the picked
row. Neither input is executed. A mismatched saved header or search result
must leave the stored text readable with navigation disabled.

The session test restores a temporary project in each terminal. It checks that
the first question includes the old conversation and **F4** displays the real
worker's disassembly. The test starts a follow-up in English, switches the
interface to Japanese and verifies that the draft and attached evidence
survive. The loopback model reads and cites that record.
Reopening in Simplified Chinese checks the session ID, citation, attachments
and unsent draft.
The `terminal_only` input of the Desktop GUI workflow builds the current TUI and
runs the session test on macOS and Windows against pinned official runtime packages.

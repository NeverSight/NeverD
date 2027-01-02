---
name: qt-ui-design
description: >-
  Design or audit UI for Qt/QML, Qt projects, web, or embedded MPU or MCU targets. Use when creating screens, layouts, navigation, or auditing UX.
license: LicenseRef-Qt-Commercial OR BSD-3-Clause
metadata:
  author: qt-ai-skills
  version: "1.172"
  qt-version: "6.x"
  category: conceptual
  changelog: "Read the last word of wrapped diagnostics, keep related metadata together, and check feedback as a selection disappears and returns."
---
# Qt UI Design

## NeverD desktop profile

For NeverD screens, read [the NeverD desktop profile](references/neverd-desktop.md)
before designing or auditing. It records the product's established visual
direction, workbench chrome, content hierarchy, resizing behavior, and Qt
rendering checks. Start with its "Style at a glance" section, which gathers
the color roles, type, sizes and the rules every window keeps on one page,
each pointing to the section with its reasons.
Apply its desktop density and layout guidance in place of
the generic sizing defaults below; preserve accessibility requirements and the
user's current instructions.

If installed, use the Emil skills as optional review lenses, not as a
second design system. Try `break-ui` on a real long label or path,
`fix-layout-shift` between a keypress and the reply, and
`emil-design-eng` on the focus and feedback of a frequent action.
Reserve `improve-animations` for motion that already exists. Use native
Qt layout, palette and keyboard behavior; do not port browser units,
easing libraries or a web theme. Show the ordinary window first, then
label each stress case separately.

Check what Return will do while hovering a different row. Follow a
popup from hover to open to dismissal. If it takes window activation,
its origin should still be legible. Check the shortcut against the
field behind it, not the window. Filter a full list to one row, then
none and back. Watch the column edges as the scrollbar disappears.
Check that a hit in the middle of a name doesn't move its suffix.
Read the last word of a wrapped diagnostic in the actual window. A fully
visible row can still end in an ellipsis. Narrow the window until a group
of values moves to another line, then widen it again.
In narrow panes,
compare two long titles that differ only at the end. After browsing a
preview and backing out, check the original cursor and selection, not
just the text.
With two panes open, move focus without changing tabs. Can you see
which pane will receive a key, even in high contrast? Watch for title
and close-button movement. Change the language without closing F5 and
check the controls and folded heading together, not just the tab.
Compare the actual opening size first. Label a narrow layout, a larger
reading size and a single oversized label as three different tests. In
a warning, can you see what differs and predict what Return does without
reading a paragraph? On repeated keyboard navigation, compare the frame
before the reply to the frame after it. Reserve room for the answer
instead of animating the shift.
Compare a whole menu or toolbar before and after, not a sheet of swatches.
Find the main command in each group without reading the tooltip. Compare
the same tool in the menu, normal and focus toolbars, then disable it,
change themes and turn it back on. Can you tell a held menu from hover?
In a compact chat with several conversations, compare History, a row's
context menu, More and `/`. Can you still spot the model and navigation
controls? Keep the caption clock neutral. Move the pointer off the
keyboard selection. Which row will Enter use? In standalone Harness
check the model sliders and sidebar gear beside neutral controls. Type
`/`, then open command search separately: only the first list uses
color to distinguish related actions.
Check the first-run mark with New and Open at normal and maximum type.
The project and its files should own the space once work starts.
Drop a class, archive, Web file or VM module onto Quick Start. Read a
method in both panes, change members and check an unmapped line. Can you
tell which pane copied without reading a toast? Follow a citation from
compact chat, return to the draft and switch objects in standalone Harness.
Then open a native program. Are its tabs and navigation band back where
you left them?
Check a flat footer command against the line above it. Do the actual icons
and first letters line up, even before hover reveals the hit area? Try the
same check with the keyboard, a mirrored layout and fractional scaling.
Can you tell a jump from a list without color? Narrow the list until the
addresses shorten. Filter two names with the same long prefix. Can you see
the hit, tell the endings apart and still copy the full value? Press Down
once in a jump filter and keep typing. Check the row and the caret. Turn
wrapping off, reach the last match and press Next. Can you still see your
position? Change language there. The count and the range message should
stay distinct, even in a mirrored window. Compare two alternative keys
with a single chord. At large type, check the last line of a wrapped
paragraph and the last visible item, not just the height of the panel.
In a short settings list, expand a confirmation on the last row,
then cancel it by keyboard. Check which button has focus and where it is
on screen. Open references on a line that uses the same variable twice.
Can you distinguish the two uses even after narrowing the code column?
Page through a long saved table from both ends without having to scroll
for the arrows. Search a shortcut with two alternatives by its second key.
Compare Simplified Chinese on Traditional and Simplified Chinese desktops
at the same scale.
Check the darkest inset in a sheet against the sheet itself, not just
the full window. Tab through a row with a shortened name. Can you tell
which item an action affects without guessing or using the mouse?
Break one bound of a range, change an unrelated control, then fix the
bound. Does the error stay with the right field? At large type, measure
the actual action buttons, not just the dialog. Select an excerpt, Tab
to the action, then dismiss and reopen. What should survive each step?
In the workbench chat, use **⋯** to detach, return, find, change text size
and reopen the menu. Compare a long conversation and an empty card. Does
the same draft survive? Try the chat's shortcut with focus inside, then
outside. Close under the pointer and reopen from the launcher. Check
that the idle cross is neutral and right-clicking a chat keeps the list
beside its actions. Try a model refresh with an unsaved draft and only
the keyboard. Check [the compact chat rules](references/neverd-desktop.md#plugin-views-and-the-agent).
Click a citation near the bottom of a long reply. Can you read both the
reference and the excerpt, open the workbench and return to your draft?
For a framed transfer, capture the unknown-size and extraction stages too.
Check the title, path, progress and action in the actual frame, not just
the progress bar in isolation.
In Harness, open side chat and resize until it floats. Fold the projects
pane. Can you send from the main conversation when both columns now fit?
Check **Reset desktop** with an open pane and with its closed placeholder.
Verify the actual tab group and split geometry. Send Tab to the active
window immediately after reset, without refocusing the listing in the test.
Try a narrow Harness pane with a large interface font, long translated
actions and two different references whose visible prefixes match.
Open the same folder in the two file pickers. Can you find Home, Documents
and Downloads by shape alone? Compare the closed path with the popup,
then try an empty folder, a filter miss and Save. In a new project, look
for competing folder marks near Browse. Check the files pane with no files,
then with a long path; give the path the space between compact actions.
Open the theme list in Colors, General and Harness. Can you read the
sample while browsing options with the mouse or arrow keys? Press Esc,
then try a different option and cancel the dialog. Check the sample, the
field and the saved value separately. Repeat with the largest code size.
Shorten General until its scrollbar appears, then grow it again. Do both
edges of the preview stay put? In Code font, check the first and last
highlight in each column against the rounded corners.
Search for a documented English command in a translated workbench. Can
you see why it matched? Clear a filter that isolated a late shortcut and
check where the selection is. Do both dividers stay put when a filter
hides the scrollbar? In Harness, compare two nearly identical
long names by keyboard, then hold the key and filter down to no matches.
Stretch Find in view, then narrow it. Does the input take the space
without separating the three options? In Harness, open /copy on a reply
with a quote and several languages. Inspect the gap above the composer
at both ends of the list. Check that moving the highlight preserves the
language marks, then click the history arrow rather than its row.
Compare an empty Plugin manager with a filtered one. Does the filter
stay under the pointer? In Tool Center try a long source ID, then check
that both Browse actions identify the file they choose.
Compare Quick Start's recent menu and the Harness project menu. Can you
distinguish removing one list entry from permanently deleting records with
colour turned off? Toggle the choice without moving the pointer. Check the
Cancel position, dismiss and reopen. Narrow Quick Start with a long translation
and a missing file selected; try the same window with no history.
Read the title with the project tree open and closed. No duplicate folder
or empty icon slot; pin a conversation and check its mark and the switcher.
Compare the Files and Side chat marks in the title bar with their sidebar
counterparts. Keep utilities neutral. Distinguish a destructive command from
a dismiss button by shape, even without colour.
Maximize a detached pane. Can you tell Dock from Restore by shape alone?
In the editor, close a workspace with same-name files in different folders.
Reach the last pending file by keyboard in a short window, then cancel and
check that the edits are still there.
Load a library with several long, similar member paths. Check the fifth
row and the final keyboard selection. In a format with editable fields,
type a bad value and correct it. Does a one-line message move the buttons?
Switch back to a format without fields and check for leftover space.
In Harness, pick a multi-line reply
and a question in reverse order. Check the row positions, the preview's
literal text and the scrollbar gutter in both reading directions.
For a paired view, read both sides without color. Check the baseline before,
during and after copying an ID. Narrow the window and verify the last line
and the controls below it, including with larger translated labels.
Read a reference in a full window and after shrinking it. The current entry
stays in sight unless the reader has scrolled away. Check category ink, not
a column of bright links. Compare the current graph node with its route.
In a mirrored conversation, check both ends of a multi-line code block,
including a line with only a closing brace. Test the copy confirmation.
In the [icon family guide](references/neverd-desktop.md#icon-family),
distinguish destinations, operations and status from the chrome that
surrounds them. Keep a record of which components were only scanned,
which were rendered, and which were exercised in their actual window.
Keep color on workbench landmarks, not on every button. Use one hue per
family in the menus and tabs. In a crowded strip, compare Open and Back
with the quieter Save, Copy, Settings and Zoom. Check the same commands
when enabled, checked and unavailable. Reserve dimming for unavailable
actions. Compare the folder with a warning and with a directory list.
Compare Quick Start with a full history, an empty one and a missing file.
Hover a second action. The filled shortcut key, not a stroke at the
start of the row, identifies what Return will do. Repeat in the command
palette, Jump and the workbench chat picker: use the whole selection
surface, with a solid outline versus a dashed hover in high contrast.
Preserve the keyboard focus cue and any actual document or diff marks.
Compare a full toolbar with an
idle one. Check that a workbench divider lights from end to end. Drag
near the ends of both a splitter and the Harness sidebar; the latter
keeps its short grip. Check reduced motion separately.
Read the folder and date on the selected row in both high-contrast themes.
Match the same file in the File menu and picker without opening it to
choose an icon. Check About and Quick Start on both sides of a theme change.
Open the focus sidebar after it loads out of sight. Check that the columns
fill the row before dragging the first Functions divider both ways, then
narrow and widen the pane.
Open another disassembly and close the first. Check where
the next document and the next dialog land, including after a manual split.
Compare the project, object, conversation and add-view menus side by side.
In standalone Harness, compare Open with an actual folder. The command
brightens on hover or keyboard focus, the folder keeps its identity.
Check Copy before, during and after confirmation. Only one settings
section should have an accent. The workbench can have several action groups.
Sample the background while holding a row, on release and on pressing the
selected row again. A settled screenshot can hide an intermediate flash.
Inspect the painted glyph, not just its configured color. Check a disabled
command, both contrast themes and the keyboard path. Compare Git opened
from Files with Ctrl+Shift+G: only the latter starts with a keyboard ring.
Measure the Files strip from one glyph center to the next. A smaller glyph
in the same square makes the gaps look wider. Check the hit areas meet,
the hover faces stay separate, and long titles get the space back. In About
align product and description to the leading edge; keep version and runtime
selectable at the trailing edge without a copy button. Check Copy with
and without a selection. Separate Jump's history from its preview.
Search two long names with the same prefix. Can you tell them apart
without a mouse? Narrow the list, refine the query, then clear it.
Check the last visible result and what Enter would actually choose.
In a diagram, select a report and a snapshot separately. Read the line
between two nodes before zooming. Check three similarly named releases
at minimum width and resize again after dragging a column. In both chats,
type past the visible lines; inspect both ends of the draft after resizing.
Start with no projects. New and Open should appear only once, with Settings
and keyboard help still reachable. Try again with an unavailable folder.
Open object approval at a large font and in a mirrored layout. Can you tell
a one-time choice from a project rule, including the last words? Dismiss
the menu and check that nothing happened. Change the pending file between
press and release: the next file must not inherit the click. Hold Return
or Escape across the same transition; one press decides at most one request.
Check Binary comparison with one path, expanded settings, a failed attempt
and a result. The empty form should not resemble a report with zero rows.
Restore Object Inspector before and after a project opens. Does it show
the current file? Confirm a change with the keyboard and with the pointer,
then switch targets with the tab in the background.
Compare two files with the same name in different directories. Scroll from
both sides, select a one-sided change, narrow the tab and check the row again.
Open a detail from a detail. Back should retrace the two steps without
losing the selection or submitting a draft. Repeat in the packaged app:
a floating shortcut can cover a command that was visible in the test pane.
Resize the command center with a long filename and a reassigned shortcut.
Check the opening group for repeated warm icons. Keep search lighter
than the command panel. Compare a single key with a chord and check the
last row and the empty state.
Focus Output at full width. In Harness compare the Files rail with the
stacked picker and query in Evidence. Check Show source and compact Cancel
with the pointer and Tab. Reserve outlines for keyboard focus and high contrast.
In both command lists, page through filtered results without stealing the
typing caret. Verify empty results and both writing directions.
In main and side chat, select the fourth command with the keyboard and
hover the third. Compare the file glyph with the sidebar. Open both
assignment forms: the heading identifies the current mode and the switch
identifies its destination. Check staged and unstaged changes side by side.
Measure workbench shortcut text against its own key, not the panel.

Open [Edit comment](references/neverd-desktop.md#rename-and-comment-editors)
from the listing. Check the empty field on first focus, then type, select
text and return from Cancel. A keyboard ring that works on a short field
is too bright around a full page. Keep the outline in high contrast.

For standalone Harness, check [the two workspace backgrounds](references/neverd-desktop.md#standalone-harness-backgrounds)
and [the conversation and composer rules](references/neverd-desktop.md#the-harness-window).
Check the two inputs, their keyboard paths and a rendered answer, not just
the welcome page. Never blend an icon color into the reading background.
In forms, compare the title, field name, value and help at normal and
large type. Keep checked icons free of blue rings and file tabs free of a
raised top stripe. For Harness inputs use the same quiet fill change on
click, Tab, Backtab and shortcut focus. No underline, bright perimeter or
accent wash. Keep the caret distinct from a selection. Use InputSurface
for forms. Put a hovered field next to the active one in both light and
dark themes. Check the complete ink outline in both high-contrast themes
and confirm that switching focus never moves the text.
Compare the same conversation before and after the change. Include a code
fence, a parked draft and a finished tool call. Check Copy, Edit and More
before moving the pointer. Include one failed tool in an otherwise successful
reply. Check a project with no objects before using a populated one. Hover, resize to side-pane
width, then expand the log. The controls should wrap, not the reading
column. Open a project with a saved draft at startup, not just after
interacting. Check the last sidebar icon below the scroll boundary.
Compare primary, secondary, hover, press, focus and disabled faces on each
actual surface. Inspect the whole edit bubble, not just its buttons. Match
the visible right and bottom gutters. Test a long translation and a draft
that scrolls without moving Save and Cancel. Test keyboard
focus after editing and when reopening a side draft. Keep finding text and
recalling a prompt separate. In both chats restore the last question,
undo once, then search for a word near the end of a long question. Cycle
in both directions without disturbing a selected draft. Check the jump
arrow in the rendered popup, not just the item tree.

Open two requests for the same conversation. Check that its clock counts
once and that browsing it grants nothing. With several side tabs open,
narrow the window, search for a hidden tab and dismiss the picker. Hide and
restore the pane, then close tabs down to zero. Check focus, the view menu
and the saved side draft. In Progress, copy both truncated file details and
verify the full values. Drag both inner edges through the width where
reply actions change rows. Check the independent saved widths and reset
one. Mirror the window and check its floating pane.
Preview another theme and a large font together, then leave without saving.
Compare empty and populated Tool Center pages at the same size.
Drag model settings by its title and the blank part of its header. Check
the scrolled field, focus and footer, resize the host and double-click the
title to center it. Open a folder and leave a draft in the same project:
the navigation icons must not read as pending work.

In the same tree, put C++, Python, Markdown and JSON beside a folder.
Use the built-in VS Code Seti outlines and theme ink, not a generic code
mark. Compare the selected file in the tree, Open, quick open, editor tabs
and Git. In high contrast the shape must still identify the file.
Check every syntax ID and its suffixes, including QML, patches and XSL.

Compare a side chat title at rest, open and after pressing Down. The
popup should read as a separate surface, not as a second input frame.
Keep the check on the saved chat until activation. Test Esc, a long
title, large type and a mirrored pane. Jump between modified files and
back to a reverse selection. Find a commit by its body beyond page one,
then by author, without losing a pinned revision in that file.

Open two same-name files in different folders. Check the highlighted row
and the relative path after switching. Find a phrase in the rendered
Markdown, copy the source, then return to both drafts. In model pickers,
check a display name identical to the ID and a genuinely different alias.
Try an exact path with a line range, a wrapped long line and a horizontal
scroll. Cancel a jump: the selection and both scroll axes should survive.
Try an invalid column after a valid one. Accept a range, then go Back once:
only the accepted destination should have made a navigation stop.
Use the themed picker for Open, Save, folders and overwrites. Check that
its keys do not reach the editor behind it. Move and resize it with a
selection, restore it, then navigate a clipped path. Move and duplicate
selected lines, undo and change a dirty file externally. In a disposable
repository, review two separated Git blocks, stage just the later one,
then re-stage externally before confirming. Filter out a staged file and
check that review still lists it. Stage one of two adjacent replacements
from either side. Check the index bytes, not just colors. Select only
context: the same key must not stage the block. Cancel and reopen a commit
with a description. In a side-by-side diff, check different
numbers of old and new lines, Unicode edits and the jump from a hunk
header to the corresponding file. Search an added line near the end of a
large block, a deleted line and context text. Only edits should match.
Dismiss without moving, staging or applying anything. Peek at a late change from its gutter
mark, copy just the patch text and return to the same selection. Paste a
file location into Quick Open, change the rail width and edit from that
column. Replace whole words in a backwards
selection. Undo once and verify the text on both sides stayed intact.
Initialize a disposable folder, then try a folder inside a checkout.
Confirm the destination before creating the nested repository. Cancel
first, then verify the parent index is unchanged. Open a working file
from staged changes without replacing dirty text or staging anything.
Inspect a past commit and publish to a local bare remote. Verify the
result in a second clone. Commit and publish are separate actions:
no implicit upload, checkout, merge or force push.

Close a file in the middle of a line. Reopen it, then repeat after the
file is shortened externally. Check that discarded edits never reappear.
Resize Files and Git independently. In a trusted repository, open both
diffs for a mixed file from the tree. Pin a non-parent revision with
Space and compare with Enter. Check both split headings, return to the
same history position and verify the dirty buffer was not replaced.
Filter a long list with a path in both groups. Wrap across both ends
by keyboard before the filter finishes taking space. Follow that file
in the diff and check that the row stays fully visible. Narrow the strip,
search open tabs and switch between the dirty editor and the saved diff.
Neither tab selection nor commit review should write to the repository.

Open a project with both an object and a conversation selected. Compare
the two resting row fills in the rendered sidebar, not just a theme swatch.
Use neutral gray in light and dark; keep the high contrast foreground,
outline and focus indicator. Keep counts in accessible names, not beside
the two add buttons, for empty, single and multiple items. In the slash
menu reuse the neutral row with a brighter title, not a blue-grey slab.

Select part of a main or side draft, open the shortcut guide, filter by
translated action and key, then press Enter and Esc. Nothing should run;
return to the same selection. Check title and key columns in a mirrored
popup as well as the underlying window. Follow one row from its label to
either key. The hint must not shift the keys or look like a button.
Right-click a missing file, empty space and the heading in Quick Start.
Only the file gets individual actions. Escape keeps the selection.

Select real text with the pointer in both transcripts. Compare quoting it,
asking in a side chat and copying it with finding the same words.
Preview two references with the same title and
confirm which one will be removed before clicking. Follow a sent quote back
to the second of two identical phrases. Verify the saved text after an edit.
Jump through repeated questions, then return to the same line in a long
reply. Check headings, wrapped tables and code at two reading sizes.
Open a long reply's outline, filter by language and jump to a fence.
Return to the same line. Quote that block with a different phrase selected:
the phrase, clipboard and draft must survive. In a tool-heavy reply, check
the folded counts without loading the trace. Expand once to find an early
failure and expand again for the full list. Check single-call and failed-only
copies with an isolated clipboard. Scroll the glyphs off both edges at 2×.
Place the outline and return controls outside both reading columns.
Select the third occurrence of a word in code and open **Find**. Check the
highlight as well as the count. With both searches open, step from each
draft without moving the other pane or taking focus from the composer.
Drag to select part of a draft in each composer and copy it. Clear the
draft and click the padding to type again. During a reply, type **/** and
hold Down past the first page. Interrupt repeats with progress notifications
and a menu borrowing focus. Check the selected command, visible rows, input
focus and draft, not only whether the menu opens. Dismiss with Escape and
an outside click. Type **/** again, both over a selected slash and after
it. The menu must reopen without duplicating the slash. Check a literal
network path and an IME preedit separately.
End the reply while Stop is highlighted: neither Enter nor Tab may choose
a replacement. Shrink the window and repeat the check in a contrast theme.
Check a long answer at full and side width. Follow Branch, Fork and Rewind
from the message menu to confirmation. Compare the visible end of a long
queued question before and after hover, then repeat using Tab. Open a real
single-line workbench prompt too: measure the field, not just a sample edit.
Trace a selection to its draft chip and preview. Compare the search bar at
both widths. Drag the /compact sheet and double-click its heading to recenter.
Queue two follow-ups, move the second up and edit it as the reply ends.
Check the saved order, unchanged references and separate composer draft.
Only an explicit resume should dispatch a paused queue.
In a completed turn, edit the second of three updates. Check that **Save**
does not send, **Send from here** stops the request history at that input
and switching back restores the third update and later replies. Verify
the waiting draft and selection in compact, main and side chats.
Measure the caption from the visible frame, not its shadow. Compare the
control centers and hover faces on the conversation and settings pages.
Read the same comment and line number on plain, current and linked rows.
Hide and restore projects with a draft focused, the other pane open and a
long title.
Check the one-line brand and compare the bookmark with the folder at
ordinary and large text sizes. Open the goal dialog by keyboard. Cycle
project conversations with the sidebar hidden and verify each draft.
Switch across two projects with identically named chats and a hidden sidebar.
Check the project qualifier, the checkmark, the moving highlight and Escape.
Rename the highlighted chat without switching and check it after restart.
Pin a background result and check the active draft and selection. Test the
first conversation in two projects, archive and restore a pin, and remove
the highlighted match from Pinned. Enter must not open its neighbor.
Cycle activity filters with the search intact and inspect narrow RTL rows.
Rewind the second of two identical questions. Verify the previous chat,
the new draft and the actual next model input. Save an advisor without
sending anything. Check one explicit consultation and one requested by
the main model; inspect the tool trace and the chat-only setting.
Keep workspace permissions in General, separate from the per-request
scope. Try changing them, cancelling, then saving with a paused queue.
Switch effort in each composer, check the other one and the model form,
then cancel an edit in that form. Use the workbench's short **Default**
label in every language. Keep a known level in the tooltip. Compare
an advertised subset with a profile that has no level list. Check
**Ctrl+Shift+M** with a draft selection and the pointer parked over a
different level. Try arrows, Escape, reopen, Enter, then switch to the
mouse. Use `/effort xhigh`, a full translated label, an unknown level and
`/effort auto`. Verify a restart and the request field.
Scroll a nested editor to its limit, then scroll the surrounding form.
Test a burst, reversal and thumb drag, then Page Up in an empty draft.
Open model settings at minimum height, collapse advanced settings, then
reopen with /effort. Check the focused row, the footer and the scrollbar
hit area in both layout directions. Check protocol changes with unfinished
edits. Reopen model settings with a saved ID but no fetched list. Check the
arrow, Down, type-ahead and Escape during loading. In a long list, compare
one mouse detent with four partial steps and a precision gesture. Reverse
mid-scroll, then filter and page by keyboard without changing the saved ID.
Check a new 256-round goal with the token cap blank and reopen a saved
20-round goal. In each theme inspect the completion review, a missing
requirement, a pause during review and a stalled run. Confirm that the
review is charged to this round without entering the transcript. Test
explicit restart at the review limit as well as ordinary edit and resume.
Renumber identical evidence and check that it still stalls. Distinguish
a blocked worker from a failed review, and a missing check from a bad
citation or truncated response. Select and copy the exact note in Details.
Compare the workbench's main, dialog and floating controls with Harness.
Exercise [live answers](references/neverd-desktop.md#streaming-a-harness-reply)
as well: a plain reply, a tool round, and a growing code block with the
reader scrolled away from the end. Zoom in that state, jump to a question
without inserting it and expand the elapsed time in a narrow side chat.
For other products, use the general guidance without importing NeverD's palette
or screen dimensions.

For Windows custom-frame, dialog, transparency, or shadow work, also read
[the Windows desktop notes](references/windows.md). They cover existing native
handles, alpha-format ordering, and checks against the real Windows desktop.

For macOS Qt work, also read [macOS rendering and input](references/macos-qt.md)
for platform font sizes, menu defaults, precision scrolling, Retina captures
and native test limits.

Before producing UI output, confirm you know: target platform, screen geometry, design system, content priority, viewing distance, locale, and input methods. Run the seven items below as a check against the conversation and the project state; ask only the items that are genuinely missing. When the user cannot answer an item, choose a sensible Qt default and name it in your response so the user can correct it.

Small edits to an existing design — for example *"move the OK button to the right"*, *"change this label"*, *"make this red"* — do not trigger the checklist. Apply section 1 silently and verify section 2 (contrast, hit-target) where relevant.

## 0. Context check (before designing)

Use the seven items below to decide what is already known and what to ask. If the conversation or repository has already answered an item, do not re-ask.

1. **Target platform** — Desktop, web browser, mobile, or specific hardware (MCU, Raspberry Pi, other embedded board)?
   - If a specific board: ask whether a board-specific skill exists for it and load it if so.
2. **Screen shape** — Rectangle (default), Square, or Circle?
3. **Resolution and DPI** — Do you know the screen resolution and DPI? (Approximate is fine.)
4. **Design system** — Check whether the project already uses a design system or Qt Quick Controls style. If so, follow it and reuse its tokens. If not, recommend a Qt Quick Controls style: Basic, Fusion, Imagine, Material, Universal, iOS, or FluentWinUI3 (the iOS and FluentWinUI3 styles require Qt 6.7 or later). Where the project follows a third-party design language (Material Design 3, Apple Human Interface Guidelines, Fluent 2), map its tokens to the corresponding Qt Quick Controls style rather than introducing a parallel token vocabulary.
5. **Content priority** — What information is most important (primary), secondary, and tertiary on this screen?
6. **Viewing distance** — How far will users be from the screen? (e.g. handheld ~30 cm, desk ~60 cm, panel ~1.5 m, wall ~3 m)
7. **Locale and input** — What is the primary locale/language? Is RTL (Arabic, Hebrew, Farsi, Urdu) support required? What input methods must be supported (touch, keyboard, mouse/pointer, hardware buttons, voice)?
If the target is an embedded or MCU device, also read **section 4** in full before any design decisions — it overrides several desktop defaults.

If the user is requesting an **audit of an existing design**, skip to section 5 (Audit).

---

## 1. Design principles to apply (all targets)

Apply these while designing. Do not ask about each one — use them to inform decisions silently.

**Content and layout:**
- **Golden Ratio + Rule of Thirds:** Place primary elements at visual intersections.
- **Progressive Disclosure:** Show only what is needed at the current step.
- **Inverted Pyramid:** Critical information first, elaboration after.
- **Modularity:** Divide complex flows into smaller, self-contained screens.
- **Ockham's Razor:** When two designs are equivalent, choose the simpler one.
- **Performance Load:** Fewer steps = higher task completion.
- **Five Hat Racks:** Organise by category, time, location, alphabet, or continuum.
**Perception and interaction:**
- **Jakob's Law:** Match patterns users already know.
- **Affordance:** Controls should look like what they do.
- **Hick's Law:** More choices = slower decisions. Limit options per screen.
- **Miller's Law:** Working memory holds ~7 items. Chunk accordingly.
- **Recognition Over Recall:** Show options; don't require memorisation.
- **Proximity + Similarity:** Group related elements visually.
- **Uniform Connectedness:** Shared border or color = same group.
- **von Restorff Effect:** One visually distinct element draws attention — use sparingly.
- **Peak-End Rule:** Users remember the peak moment and the ending. Design completion states (e.g. installer finish screens) to feel rewarding, not abrupt.
- **Doherty Threshold:** System feedback within 400 ms, or show a progress indicator.
- **Aesthetic-Usability Effect:** Polished design is perceived as more usable.
- **Wayfinding:** Users must always know where they are, where they've been, where they can go.
**Reading patterns (use to guide information placement):**
- **F-shaped:** Text-heavy content — top bar, shorter secondary bar, left-edge scan.
- **Z-shaped:** Sparse content — top-left → top-right → diagonal → bottom-right.
- **Layer-cake:** Users scan headings and skip body text.
- **Spotted:** Users jump to landmarks — links, capitals, list items.
**Buttons and CTAs:**
- Limit CTA buttons per group. OK + Cancel = one group; additional actions must be visually secondary.
- Use Proximity and Similarity to distinguish primary, secondary, and tertiary controls.
**Error prevention:**
- Design affordances that guide correct use.
- Allow undo wherever technically possible.
- Confirm before destructive or irreversible actions.
- Add alarms or prompts for danger states.
**Responsiveness (desktop/web only — embedded: see section 4):**
- Design to your primary target's resolution first — desktop with chrome, embedded fixed-resolution, or a window-resize range typical for the application. Stack, collapse, or hide secondary content for narrower widths.
- Minimum layout width: 240 px. Stack or collapse elements below this.
- Hide secondary features behind menus or dropdowns when space is tight.

### 1.1 Motion and animation (desktop/web — embedded: see section 4)

Motion communicates state, relationship, and causality. Every animation must be functional, not decorative.

- **Enter animations:** Use deceleration easing (fast start, slow end). Elements should appear to arrive, not just pop.
- **Exit animations:** Use acceleration easing (slow start, fast end). Elements should appear to leave, not vanish.
- **Direct manipulation feedback:** Respond within 100 ms. Operations taking > 1 s must show a progress indicator; > 10 s must show estimated time.
- **Duration budgets:** Small elements (icons, badges): 100–150 ms. Medium elements (cards, panels): 200–300 ms. Full-screen transitions: 300–400 ms. Never exceed 500 ms for any UI animation — slower feels broken.
- **Limit simultaneous animations** to one or two elements. Animating the whole screen at once disorients.
- **Animate only `transform` and `opacity`** in QML/CSS — these are GPU-composited. Animating geometry (width, height, anchors) triggers layout recalculation and causes jank.
- **Honour user preference for reduced motion.** On the web, gate non-essential animation behind the `prefers-reduced-motion` CSS media query. On Qt 6.12 and newer, check the system [motion preference](https://doc.qt.io/qt-6/qaccessibilityhints.html#motionPreference-prop) via `QGuiApplication::styleHints()->accessibility()` or `Application.styleHints.accessibility` in QML. On older versions use a project-level setting or a platform preference. When the user opts out, replace animation with instant transitions — do not simply slow them down.
- **Spatial consistency:** Elements that move between screens should animate in the direction that matches their destination (forward = slide left, back = slide right for LTR layouts).
### 1.2 Typography scale (desktop/web)

For embedded typography, see section 4.4. This subsection governs desktop and web targets only.

**Use a modular scale to derive all type sizes.** A modular scale is a sequence of numbers related by a fixed ratio — every size is mathematically proportional to every other, producing a scale that feels harmonious rather than arbitrary. The ratios are listed below; see also https://www.modularscale.com/ for an interactive generator.

#### How to build the scale

1. **Choose a base** — the size at which your body text looks best at the target viewing distance. For desktop at ~60 cm, 16 px is a reliable starting point. The base is your `ms(0)`.
2. **Choose a ratio** — multiply the base by this ratio to get the next step up, divide to get the next step down. Pick based on the character of the product:
| Ratio | Name | Factor | Character |
|---|---|---|---|
| 8:9 | Major second | 1.125 | Compact, dense — good for data-heavy UIs, installer flows |
| 5:6 | Minor third | 1.200 | Moderate — good for general desktop apps |
| 4:5 | Major third | 1.250 | Open, comfortable — good for marketing, onboarding |
| 3:4 | Perfect fourth | 1.333 | Strong contrast — good for dashboards, bold hierarchy |
| 1:1.618 | Golden section | 1.618 | High contrast — use sparingly; large gaps between steps |

3. **Map scale steps to roles** — assign a step number to each typographic role. Never add roles not on the scale; if a size is needed, pick the nearest step.
#### Worked example (base 16 px, Perfect Fourth 1.333)

| ms() | Value (px, rounded) | Role |
|---|---|---|
| ms(3) | 37.9 → 38 px | Display / hero text |
| ms(2) | 28.4 → 28 px | Page title / H1 |
| ms(1) | 21.3 → 21 px | Section heading / H2 |
| ms(0) | 16 px | Body — **base** |
| ms(-1) | 12.0 → 12 px | Caption / label / metadata |

Use a maximum of **three to four of these steps per screen**. More than four active sizes creates visual noise.

#### Rules that apply to all modular scales

- **Body (ms(0)) minimum is 16 px** at desktop viewing distance (~60 cm). Never use ms(-1) or smaller for primary reading content.
- **Line height:** 1.4–1.6× for body. 1.1–1.2× for headings (they need less leading).
- **Line length:** 45–75 characters per line for comfortable reading. Use `max-width` on text containers — do not let prose span the full viewport.
- **Weight pairs:** Use Regular (400) for body and captions; Medium (500) for headings. Never use Bold (700) inside body text.
- **System font first.** Use the OS/platform system font by default (Segoe UI Variable on Windows, SF Pro on macOS, Roboto on Android/Linux). Only introduce a custom font when there is a brand requirement and a Figma token exists for it.
- **Verify at Large system font size.** Do not hardcode pixel values that ignore the OS font scale. In Qt, prefer `font.pointSize` (which respects the platform DPI scale) over `font.pixelSize` for body text, or derive sizes from a singleton driven by `Screen.pixelDensity`. On the web, use relative units (`rem`).
#### Qt/QML implementation

In QML, define the scale as a singleton (e.g. `TypeScale.qml`) so sizes are referenced by role name, not hardcoded values:

```qml
// TypeScale.qml — generated from modular scale, base 16, ratio 1.333
pragma Singleton
import QtQuick

QtObject {
    readonly property real base:    16   // ms(0)
    readonly property real h2:      21   // ms(1)
    readonly property real h1:      28   // ms(2)
    readonly property real display: 38   // ms(3)
    readonly property real caption: 12   // ms(-1)
}
```

Reference via `TypeScale.h1` in components. Recalculate the whole singleton when the base or ratio changes — never patch individual values.

Register the singleton in your QML module so it can be imported. In a `qmldir` file:

```
module MyApp.Theme
singleton TypeScale 1.0 TypeScale.qml
```

In CMake with `qt_add_qml_module`:

```cmake
qt_add_qml_module(myapp_theme
    URI MyApp.Theme
    VERSION 1.0
    QML_FILES TypeScale.qml
)
set_source_files_properties(TypeScale.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
```

### 1.3 Multi-input and keyboard navigation (desktop/web)

Every desktop and web interface must support multiple input methods. Do not design for pointer alone.

- **Full keyboard navigability is required.** Tab order must follow the visual reading order (top-left to bottom-right for LTR). Always render a visible focus indicator — in QML, drive it from `activeFocus` (for example a `Rectangle` border or scale bound to `activeFocus`) or use the style-specific focus visuals on `Control`. On the web, do not remove the focus ring without a styled replacement.
- **No keyboard traps.** Users navigating by keyboard must always be able to exit any modal, popover, or overlay using Escape or a keyboard-accessible close control.
- **Every interactive element** must be reachable by pointer, keyboard, and — where Qt's accessibility APIs expose it — screen reader. This is a requirement, not a recommendation.
- **Separate hit area from paint.** Center an icon, its hover or press fill and keyboard focus ring together inside the original button. Test the unpainted margin too. A tooltip is a hint, not a second window: use a distinct surface and reserve its outline for high contrast. Check a translated label beside the window edge.
- **Hover states are an enhancement, not the primary disclosure mechanism.** Any information shown on hover must also be accessible without a pointer (e.g. a visible label, a dedicated info button, or keyboard-triggered tooltip).
- **Touch and pointer coexist.** On touch devices that also support a stylus or pointer, do not remove touch targets when a pointer is detected.
### 1.4 Semantic colour

Colour should communicate meaning consistently across the entire interface. Avoid arbitrary colour choices.

- **Use role-based tokens, not raw hex values.** Token names should describe the role a colour plays (interactive, surface, on-surface, error, outline), not its appearance (blue, dark-blue, grey-2). The role vocabulary above mirrors Material Design 3; when the project's design language is Fluent 2 or Apple Human Interface Guidelines, map to the equivalent role names from those systems rather than mixing vocabularies. If the project ships with a Figma token set, copy the tokens manually into a singleton until tooling is available to extract them.
- **Distinguish interactive colour from decorative colour.** A colour used on a button to signal "this is tappable" must not also be used as a background accent that doesn't invite interaction. Reusing interactive colour decoratively trains users to tap things that aren't tappable.
- **Colour is never the sole carrier of state.** Already covered in section 2 (WCAG), but applies equally to non-disabled states: success, warning, and error must always pair colour with an icon or text label.
- **Dark mode:** Design for both light and dark themes from the start. Token-based colour systems handle this automatically — if hardcoded colours are used, a dark variant must be explicitly defined.
- **High contrast:** Where the platform has a high contrast mode (Windows High Contrast themes, macOS Increase Contrast), ship high contrast themes and follow the setting. They mark hover, selection and the current item with an outline rather than a fill, draw every edge in one contrast border colour, and keep text at 7:1. Give each outline its own token, transparent in the other themes, so those paint exactly as before.
- **Culturally variable colour meanings** (see also §1.5): Red = danger in Western contexts but good fortune in some East Asian contexts. White = purity in Western contexts but mourning in some East Asian contexts. For safety-critical or internationally shipped products, do not rely on colour alone to convey critical meaning — always pair with text or universal iconography.
- **Test live palette changes.** Compare an already open window after a theme switch with one opened directly in the new theme. A label holding a pixmap is a snapshot even when the original icon is theme-aware. Refresh from the current icon; never reset a status to its initial glyph.

### 1.5 Localisation and RTL layout

Ask question 7 in the intake. Act on the answer here.

- **Date, time, and number formats** must be locale-aware. Never hardcode format strings like `DD/MM/YYYY`. Use Qt's `QLocale` or the platform locale API.
- **RTL layout mirroring:** For Arabic, Hebrew, Farsi, and Urdu, the entire layout mirrors horizontally. Navigation moves from right to left. Back buttons point right. Icons that imply direction (arrows, chevrons, playback controls) must flip. Enable `LayoutMirroring.enabled` with `LayoutMirroring.childrenInherit: true` near the root of your scene; it handles anchors and Qt Quick Layouts. The following items still need explicit attention even when `LayoutMirroring` is enabled: `Text.horizontalAlignment` defaults, `Image` content (use `mirror: true` on directional icons), custom `Canvas` painting, and any manual `x` positions.
- **Text expansion:** Translated strings are typically 30–40% longer than English source. Design containers and buttons to accommodate expansion — avoid fixed-width containers for any user-visible string.
- **Icons:** Avoid icons that are culturally specific or that carry variable meaning across regions (e.g. a thumbs-up, certain hand gestures). Prefer universal symbols (checkmark for success, X for close, magnifying glass for search).
- **Avoid embedding text in images or icons.** Localisation requires all text to be in string resources — text baked into assets cannot be translated.
### 1.6 Crisp strokes on the pixel grid (desktop/web)

Thin lines show their full colour only where they cover whole pixels. A 1 px line centred on a pixel boundary renders as two pixels at half strength, and a 1.4 px stroke as two pixels at about 70%. The line looks blurred, and darker and duller than its colour token. Users report this as a colour problem ("the blue looks heavy"), not as blur.

- **Snap straight strokes at the size the asset is drawn.** Centre strokes at least 1 px and under 2 px wide on pixel centres (x.5), centre 2 px strokes on pixel boundaries, and put the edges of unstroked fills on whole pixels. Curves and diagonals always antialias. An icon drawn on a 16 px grid stays crisp at 16 px and at whole multiples (32, 48), but not at 20 or 24.
- **In paint code**, fill hairlines as integer rectangles or offset 1 px pens by 0.5. Round a computed position before drawing a thin line with antialiasing on. In QML, place thin items and icons at whole-pixel positions (for example with `Math.round`), and draw icons at their native size or a whole multiple of it.
- **Choose thin-stroke colours by how they render.** On dark surfaces, a thin icon needs a lighter tone than text of the same hue. Visual Studio Code, for example, uses `#75BEFF` for coloured icons and `#4DAAFC` for links.
- **Verify at 100% scale** in a capture of the real UI, because 100% is common on desktop monitors. Then check 125%, 150% and 200%. At a fractional scale a toolkit can place a widget at a fraction of a device pixel, so a 1 px border drawn at that position spreads over two pixels. Paint chrome borders and hairlines in device pixels instead: round each side to the nearest device pixel and give a 1 px line one device pixel, as browsers snap border widths. Icons and text cannot be snapped everywhere; keep them no worse.
### 1.7 Quiet states, command rows and gutters (desktop/web)

A screen looks calm when each part is only as loud as its job. It looks wrong, and users say "ugly" without naming a cause, when parts that cannot act or that only divide are as loud as the parts that matter. Measure loudness instead of judging it by eye: take the WCAG contrast ratio of each part (fill, edge, label) against what lies directly behind it, after compositing any transparency. 1.00:1 is invisible; an enabled button's face usually stands at 1.1–1.4:1 on its surface.

**A state is the same control turned up or down, never another drawing.**
- A control that cannot act keeps the shape of the enabled one and recedes. Its fill fades and its label dims to about 2–3:1. Visual Studio Code fades the whole button to 40%; Windows 11 keeps a fill of about 4% white (30% of the fill in its light theme) inside an edge of 6–7%.
- Nothing about a disabled control should stand out from the surface by more than about 1.25:1, and all of it must stay quieter than the enabled control beside it.
- Two failures bracket the target. A full-strength fill behind a gray label reads as a dead block. An outline alone at the enabled border's strength reads as an empty frame, and a row of them as wire: the outline is as loud as the fill it replaced, around nothing.
- Keep the fill where the enabled control has one. A transparent box with an outline is what several systems draw for an *enabled* secondary button, so it cannot also mean "cannot act".
- Add an edge to a receded fill only where the fill alone would be lost, which is usually the light theme (a 40% fill can sit within 1.05:1 of a light surface). On a dark surface an edge that faint glows more than it helps.
- A primary (accent) control that cannot act keeps a faint accent, so the screen's next step stays recognizable. If the mode rules that action out entirely, move the accent to the action that applies. Do not make that action a Return shortcut as a side effect.
- A known read-only value is not a disabled input. Present it as selectable text, keep keyboard focus visible, and distinguish missing data from a real zero.
- In short forms, give each field a short, associated label. Move constraints to a wrapping line and show the combined effect of multiple fields where it can update without moving the inputs. Start focus on the first required value, not an optional field.
- In a single-field prompt, name the action instead of using OK. Keep the format example visible beside the label as the user types. An example is not a default value, and a remembered value is not an example.

**Measure a design system; do not quote it.**
- Before writing "as Windows 11 draws it" or "as Visual Studio Code does", read the source of the values (theme resource files, CSS, token files), composite them over that system's own surface, and compare the numbers with yours, per theme. A claim can hold in the light theme and fail in the dark one.
- Note what each system composites an edge over: the surface, the fill, or half of each. The same alpha gives a different edge.
- Record the numbers beside the rule, so the next change is checked against them and not against memory.

**Count before restyling.**
- When a window shows many controls that cannot act at once, no disabled style makes it look right; the count is the problem. Hide by mode, disable by selection: commands that cannot apply in the window's current mode (nothing loaded, nothing compared yet) stay away as a group and appear with the content they act on. From then on single commands disable in place, so positions stay stable.
- A reveal that coincides with the content arriving does not read as a jumping layout.

**One accent, on the main action; the key is a separate decision.**
- Give a window one filled accent button: the action the window is for. In a dialog that asks one thing it is the accept. In a window of tools it is the command that brings the content in or produces it (import, connect, trace), or the accept of a form inside it. In a window that only shows things it is the way on (Close, OK). A window with buttons and no accent looks unfinished beside every window that has one; users say it has "only one color".
- At most one. While the main action cannot act yet, keep its accent, faint, so the way forward stays recognizable. Where pressing it again would only redo finished work (a comparison that is already shown), take the Return key away from it and keep the accent: the window still needs its one. Do not move the accent from button to button with a window's state unless the window is built as a sequence of steps and each step is tested. One case is not a move but a fallback: a main action must be on show, so where it sits on a page of tabs, a command that stays visible takes the accent while that page is hidden.
- Choose the button from evidence, not taste: the window's own line of help names it, Return in a field already runs it, it is the window's only command, or the window does nothing but show. Where nothing names it, take the command that acts on what is selected, as OK does in a chooser, or the first step of a sequence. Never leave a window without one: shown renders of candidates for four windows left bare, the user answered that every window keeps at least one, on its key action.
- The accent is a look and the default is a key: decide them separately. A toolkit ties them together and then chooses for you. Qt makes a dialog's first push button its default and then each button that takes focus, which puts the accent on an arbitrary button and binds Return to it. Where that key does harm, take the key away and keep the look: give the style a state it draws exactly like the default (a property on the button) without making the button the default.
- Decide what Return does in each kind of place, and test each. On a focused button it presses that button. In an input that feeds the main action it runs that action, but only where the input changed what would run, so the key cannot throw finished work away, and again after a run that failed. In a filter, a table or a toggle it starts nothing.
- A window that owns child windows needs its own Return handling once it has no default: Qt's dialog looks for a default button among all its descendants and presses one in a child window.

**Command rows.**
- In a keyboard chooser, give the next key once, where the preview will appear. When the user chooses a row, show the target and position instead. Keep full key help available to the field and assistive technology. A position among recent choices is not a search total: test both, then step back and clear the field.
- Group commands by what they act on, in the order of use. Keep a group close and leave a wider gap between groups. Prefer the gap to a separator line.
- In a result footer, keep commands on the current view or the two paging buttons together at the leading edge. Put report export at the trailing edge, beside Close if present. Wrap each group as a unit. Tab across the break and check long translations in both reading directions, light, dark, both high contrast themes and System.
- Hide export until a report exists and paging until there is another page. Keep both page buttons in place on the last page. An empty tab disables its own commands, not the report. Clear the input and cancel a page request separately: neither should offer an obsolete export, but the latter still needs a way back.
- A short page range belongs beside its controls, not on a line of its own or squeezed between buttons. Wrap a command group before breaking the count. Give a longer message the width of the pane. Resize both ways with the longest translation and check the first column, the last line of the message and the space left for results.
- In a row of many commands, let each take its natural width and let the row wrap, a group whole. A grid that stretches a row of commands to its columns scatters them and hides the grouping; a row that cannot wrap is clipped by a long translation or a narrow window.
- One command, or a small block of them, at the foot of a list may span the list. It reads as the list's foot, as a footer button does; cut down to its label it leaves the pane looking empty. Leave such a layout as its window has it.
- Keyboard order follows the visual order.
- A row of commands at the top of a view, such as a docked list, is that view's toolbar. Inset it as the view's other rows are inset. Put the main action first, in the accent, with what it reports beside it as a status line in the quieter text color, and put the commands that act on the selection at the row's end, faint until something is chosen. A button whose task has finished names that task again, faint; it does not offer to continue what has ended.
- Give such a row a widget and a layout of its own, with margins and spacing set explicitly. A layout added inside another inherits that layout's spacing and has no margins: in a view that stacks its parts with no spacing, the row's buttons meet face to face, its text touches them, and they touch the tabs above and the headings below. Two plates of nearly one gray that meet read as one two-toned block, and the user calls the colors ugly.
- In a command row, give each secondary action an icon and a verb, not a gray tile. In NeverD use `styleCommandButton` on the existing push button. Keep its translated text and shortcuts. At rest they sit directly on the window; a disabled one dims in place. Keep a thin edge on standalone text-only buttons so they cannot be mistaken for labels.
- Test the shortest window with optional groups expanded, not just the opening view. A visible widget can be two pixels tall. Give the form a scrollable body before controls collapse, keep Stop and diagnostics reachable, and put away only fields that cannot apply in the selected mode. See [short windows](references/neverd-desktop.md#resizing-is-part-of-the-design).
- Start from what the user does. A path owns its file picker (`FilePathEdit`); keep a separate folder command if directories mean something different. A filter owns a passive search cue and Clear (`makeFilterEdit`). A result picker with no results can wait; never hide the inputs or diagnostics needed to get there.
- Preserve the distinction between typing, choosing, acting and selecting, not the same shade on every surface. In NeverD compare the same form in Dark+, Light+, both high contrast palettes and while following System. Keep list selection off button faces. Check the workbench focus edge and the Harness fill change separately. Check that a primary-looking command does not accidentally take Return from an editor. See [control states](references/neverd-desktop.md#control-states).
- Check the row at rest, under the pointer, pressed, checked and with keyboard focus. Keep the focus frame and high-contrast outlines. Check the populated result, not just the empty window: switch tabs, select a row and page forward. Compare the number of wrapped rows and room for the page count before and after adding icons, also at a narrow width with a long translation.

**Read a tab and the toolbar below it together.**
- In a split view, each pane has a current page but only one pane has focus. Join the current tab to its page and give the focused pane's title the strongest contrast. Avoid stacking a tab underline over a field border. Keep keyboard focus visible independently, and give selection a distinct edge when high contrast makes the surfaces identical.
- A non-editable view selector beside toolbar buttons can show just its label and chevron at rest. Match the buttons' hover and open fills, and keep a visible focus outline. Leave ordinary form fields framed. Change the paint, not the hit area or layout.

**Gutters, dividers and alignment.**
- No control touches a divider or the next pane. Leave at least the layout's spacing on either side of a dividing line.
- A divider is a hairline in the middle of its room. Its grab area may be wider than the line, but is never painted whole: a band beside a field, in the field's own gray, merges with the field.
- Neighbors of one color merge. Check every seam for two shapes of the same color meeting.
- Line up what adjacent panes show first: their first rows share a text line, and the rows below start level. Rows that miss each other by a few pixels read as clutter even when every control is drawn well.
- A page of tabs that opens with controls keeps them a layout step below the tabs. A tab bar is a divider too: a combo box standing on it reads as part of the bar. A page that opens with a list or a text needs no such step, since those are surfaces.
- Keep a status line's action (Cancel, Retry) a command with the face every other command has, text only, trimmed to the line's height and inset from the line's end. At a push button's full height the face stood in the corner and made the line taller, so the list jumped each time the action came and went. Made flat with a colored glyph instead, it was the only colored mark in a quiet gray line and read as an alarm, and the user found it jarring; the face trimmed to the line kept the look they liked and lost both faults.
- Give an inset at a row's end as a trailing space, not as a margin on one side. A layout's left and right margins stay where they are right to left while its items mirror, so a right margin left the mirrored button flush against the left edge.
- Fill a tool button that is on, pressed, or holding its menu open with a neutral gray a step beyond the hover gray, under its label at full strength, and keep the selection color for what is selected in lists and menus. A solid selection blue behind a toggle in a row of quiet controls reads as one more selected item and outshouts the content; the step beyond hover still tells on from merely pointed at. Do not take the gray of a neighboring field: a toggle that is on would read as a second drop-down.
- Give every list the same first column: each row's icon before its text, the icon of what the row is (a function, a library function, an import, data, a string, a segment, an export, an entry, a library) or, where the rows have none of their own (references, search results, bookmarks), the list's own icon on each row. When one list has it and its neighbors do not, the bare lists read as unfinished; asked for icons on three lists, the user went on to name each remaining one.
- Keep icon accents out of violet and lavender. In a desktop tool styled after Visual Studio Code, a violet group (and a periwinkle tint beside indigo) reads as another product's style, as the generic look of AI products, rather than as the editor's; carry views and settings in the editor's blue.
- Let everything that folds fold back where it opened. A text whose blocks show a triangle in the gutter gives the same triangle to every other region that folds (a header of declarations, a trailer of metadata), on the region's first line, folded or open. A summary that opens on a click but leaves no marker behind traps the person in the open state, with only a key or a menu to know about.

**Leave room for the user's work.**
- Judge an empty editor in the full window. When a separate startup dialog and the toolbar already offer Open, leave the canvas clear instead of repeating a logo, a primary button and help links. Check that keyboard and file drop still work.
- In a shallow dock, try one row per item before adding a scrollbar. Let a descriptive hint yield to the name in a narrow pane. Keep the full text available on hover and to screen readers, and put commands that do not fit into an overflow menu.
- Shorten repetitive missing values in the view, not in the data. A dash can stand for an unassigned key if the full term is still readable on hover, searchable and available to a screen reader.

**Judge on the user's screen.**
- Render the real UI with the user's font size, scale and window size before judging spacing or wrapping. A headless platform's default font can be two points smaller than the desktop's, and everything then looks roomier than it is.
- Compare variants in place: same size, same position, switched back and forth. Side by side, the eye compares two layouts; switched in place, it sees the one thing that changed.
- Check both themes, 125%, the minimum window size, the longest bundled language and a right-to-left one before settling a layout.
- Turn each rule into a test with a number in it (a contrast bound, a count of pixels across a seam, two tops that must be equal), and plant the old behavior once to see the test fail.
- Find out which build a screenshot came from before reasoning from its details. A window left open for days shows an older binary.

### 1.8 Auditing every window (desktop/web)

A polished main screen says little about the rest. Defects collect in the windows that were added later and are opened rarely, and each of them breaks a rule the main screen already keeps. When asked to look at everything, work from the code, measure before judging, and keep a baseline.

**Take the inventory from the code.**
- List every dialog class, every dialog built inline in a function, every pane, every menu and context menu, and every prompt that only a file or a state can raise. A walk through the menus misses the windows a button inside another window opens, those a selection enables, and those shown while a file loads.
- Exercise both size axes together: narrow the window, reduce the height, widen it again, then repeat with a larger font, a long translation and RTL. Inspect the visible text and actual button rectangles, not just the dialog's size hint. A row that wraps consumes more height even when its individual controls still fit.
- Keep one table of window against capture. An empty cell is a window nobody looked at; the report says so.
- Capture each window as it first opens and again holding content. Complaints are about first sight as often as about a busy state, and some commands only appear with content.
- A search cue is not a command. Paint it inside the leading margin of a list filter, with the same ink as the placeholder. A click there should focus the editor. Leave the opposite end for Clear and check both ends after switching layout direction. Do not add a lens to every field with a clear button.
- Filter a command list down to no matches, press Return, then clear the filter. The empty message must not be a selectable command, and clearing the filter must restore usable results.
- In a details pane, distinguish the name, the current state and any diagnostic from supporting identifiers and counters. Keep them together as selectable text. Try changing theme with a passage selected: repaint the secondary text without rebuilding the document.
- In a filtered master/detail view, check the current item as well as the visible row count. Hiding the current row need not deselect it. Verify that no button acts on a hidden item, and that clearing a query or backing out of a selection retires old previews, even if a delayed reply arrives.
- For delayed searches, edit the query and press Return twice before the reply. Neither a default button nor direct row activation may accept the previous result. Restore a real selection by identity after a miss, not by row number.
- In a picker that also accepts direct input, test a valid destination with zero name matches. A missing suggestion is not a failed resolution. Let the preview use the spare width, preserve the splitter when suggestions return and keep the actual destination beside the action.
- In a declaration editor, try a blank draft in each language and verify that the example is not part of the document. Show a long diagnostic, correct it, then change language. Keep the action row still and retire both the obsolete message and its line highlight. A valid preview with no rows is different from a failed check.
- Resize a table wide, narrow and wide again. When it fits, the selected row should reach the viewport edge. Give extra space to the name, not a short numeric field. When it cannot fit, keep the name and translated headings readable and let the table scroll.
- In a wide comparison, let the two texts share the extra space. Drag a column and resize again. In a list with a details pane, select text before changing the layout and check that it stays selected. Try the same resize with a filter matching nothing.
- In a settings window, group controls by what they affect. Put a live example next to the settings it reflects. Check the number of visible choices before and after adding headings or space: the same window size can conceal a shorter list. Test a long translation, a large font, Cancel and reopening.
- In an opening or import dialog, try a long directory and a short file name, then the reverse. Distinguish values the file already supplies from choices the user must make. Switch both ways, check retained edits and the default action, and verify that expanding the dialog does not push the buttons below a small screen.
- Run the commands from each kind of place they act on (a listing line, a source line that calls, a function with a frame), and record what a command said when it opened nothing, so "nothing to show here" stays apart from "missed".

**Capture what the user sees.**
- Match the user's interface font (family and size), code font, scale, theme and screen before the first capture. Find out where the application takes its font from: one that bundles a family and reads only the size from the desktop shows neither the desktop's family nor a headless platform's size.
- Put that font in place before the first widget exists. A font set later leaves widgets built at startup with sizes they computed under the old one, and those stale sizes then look like defects of the product.
- Make captures repeatable: stop the caret blinking, keep input paths the same from run to run, wait for lists to fill. Then capture the untouched build twice and compare. What still differs (a clock, free disk space, a list of open windows) is the noise to ignore later.
- Read captures at their own size. A sheet scaled to fit loses hairlines and offsets of a few pixels, which are what the audit is for.

**Measure, then look.**
- Test a result list wide, split, narrow and wide again with a row selected. Check that the value people came to read is visible, not just its metadata. Try a sort, keyboard navigation and Copy while space is tight.
- Save each window's widget tree beside its picture: class, name, rectangle, text, enabled, default, font, alignment, layout margins. A question about every window is then a query: which button is the default as each window opens, which buttons are wider than their labels need, which headings are centered, which windows set a font of their own, which controls on one row differ in height, whose margins are the outliers.
- Find touching controls in the widget dumps: two faces (push buttons, fields, combo boxes, spin boxes, tool buttons that are on) side by side or stacked with at most a pixel between, a face within a pixel of a tab bar, a list's headings or a bare hairline, and a label within a few pixels of a face. Discard faces beside a splitter that already has a gutter and content a scroll area clips. States that appear only while something runs (a list's Cancel during a search) need a capture of their own.
- Numbers find candidates and the picture decides. A measured outlier can be deliberate, so read the code, its comments and the tests that pin a layout before changing it.
- Group findings by cause. Where one cause explains many windows (a toolkit default, a style rule), fix it once in the shared layer and name the windows it changes.

**What the numbers usually find.**
- *A default nobody chose.* The first push button of a window: Refresh, Reload, Close, Reset or a file chooser's opener draws the accent and takes Return from every field and list. List each window's default at first show and ask two things of it: is this the window's main action, and should Return press it from a field or a list? A window of tools leaves Return with the focused control; a command that discards work (Reset) never takes the key.
- *An accident that did two jobs.* Before removing what a toolkit put there by accident, ask what it was doing. The accidental default bound a key, which did harm, and gave the window its one colored button, which did not. An audit that removed both left fourteen windows in one color, and the user asked for the color back. Fix the job that fails and keep the other on purpose (section 1.7).
- *One thing drawn two ways.* Headings centered in one list and left in the next, or bold only while a row is selected; a list inset in one chooser and edge to edge in another. Toolkits give each widget class its own defaults, so two classes that show the same kind of table disagree until the style sets one.
- *An outlier that is a design.* A measurement that stands out is a question, not a finding. A lone button as wide as the list above it measured 835 pixels and read, on a sheet of numbers, as a band; cut down to its label it left the pane empty, and the user wanted it back: "the earlier design was fine". Before changing a layout that is consistent within its window, look at the whole window with and without the change, and prefer what was there unless something in it fails.
- *A window with a font of its own.* A size set in one constructor makes that window larger than every other.
- *A frame around nothing.* A group whose fields show only while it is checked draws an empty box when it is not. A flat group, a rule beside its title, frames nothing.
- *Forms that miss each other.* Two forms stacked in one column each size their own label column, so their fields start on two edges; give them one. A label beside a group of boxes belongs level with the first box. A box without a title keeps no room for one above its frame.
- *Panes on a hairline.* A second pane whose title or tabs start on the dividing line (section 1.7).
- *Text that fits only at the test font.* A one-line label written at a headless platform's size ends mid-word at the desktop's. Wrap what can outgrow its window.

**Change against a baseline.**
- Save every capture before the first edit, in every theme. After the edits compare all of them again: every window that changed must be one you meant to change, and the shared-layer fixes must have changed the windows you named and no others.
- For anything that changes behavior, write the test first and watch it fail on the old code with the harm in the failure (the request sent twice, the chooser that opened, the setting that flipped), not only a property that differs.
- A layout that looks arbitrary may be holding something up: a margin that keeps a control inside a right-to-left pane, a grid that keeps two rows of commands inside the narrowest window. Run the window's own tests, at its minimum size and in the longest and the right-to-left languages, before and after; when one fails, find what the old layout was protecting and keep that.
- Land what applies a rule the user has already confirmed. Show without landing, as renders, what needs a new judgment: commands renamed or removed, new colors, a size that would move every window.

**Keep it true on the other platforms.**
- A fix proven on one desktop is a claim about one desktop. Change shared code, not a platform's branch, and ask of each change what differs elsewhere: the interface font and its size, the display scale, which keys press a focused button, native dialogs in place of the toolkit's own, window frames that take room inside the client area.
- A size measured before a window shows is an estimate on another platform. Let the window correct itself once it shows (grow to what its layout needs) instead of trusting the number.
- Write each check so it holds on a native screen at 150% and 200%: draw into an image at a scale the check names, count device pixels in proportion to that scale, and never compare two pictures taken on either side of the moment a real window becomes active.
- A check that expects no dialog to open must not hang where the dialog would be a native one; make the toolkit use its own for the length of the check.
- A check that presses a key in a window waits until that window is the active one. A window is visible, and the modal one, before it is active; until then the key belongs to the window behind it and can run that window's shortcut instead. Such a check passes on a quiet machine and fails on a busy one.
- Run the whole suite, not the one new test by name, before saying it passes, and get the other platforms' verdict from their own machines before the change reaches the shared branch.

### 1.9 Floating panels and conversations (desktop/web)

A panel that floats over a workbench (a chat, a quick input, a palette) is placed by the application the first time and by the person afterwards. Both places need a rule, and a conversation inside such a panel reads best in the shape people know from their editor's chat.

**Open it at the golden section, on the side lines start from.**
- Across, put the smaller golden part (0.382, that is 2 − φ) of the free room before the panel: left of the middle in a left-to-right language, right of it in a right-to-left one. The dead middle reads as stiff and the corner beside the panel's button as an afterthought; the golden section is where a reader's eye begins (Golden Ratio and Rule of Thirds, section 1). Take the share of the free room, not of the window, so a panel that nearly fills the window still fits and one that fills little still stands off the middle.
- Down, check where the middle of the whole window falls. Toolbars along the top already put it above the middle of the panes below them, near the optical center; a golden section down the whole window would then press the panel against the toolbars.
- Keep the person's place as a share of the room the panel moves in, so the panel holds its relative place while the window resizes. Snap it back to where it opens when it is let go a short distance away (20 pixels, as VS Code snaps its quick input to the horizontal center), and put it back there, at its first size, on a double click on its title.

**Take floating views along wherever the person works.**
- A focus mode, a full-screen view or a detached workspace that covers the main window takes the floating entry point and its panel with it, at the same corner and share, and its window takes their shortcuts. A button left under a covering window reads as a feature that switched itself off. They come back with the main window.
- In Qt, move such views by reparenting. A new parent hides a widget, so record whether each was hidden and restore that. A view that places itself as a share of its parent places itself again on `QEvent::ParentChange`. A window shortcut belongs to the windows its action was added to: add the actions to the covering window while it holds the views and remove them after.
- When something else may destroy the covering window, such as a docking library closing a floating window, take the views back from its `destroyed()` signal: `QWidget` emits it before it deletes its children. Return them explicitly before your own code tears the window down, and keep the signal as the safety net.

**Lay out a conversation as an editor's chat view.**
- Let one small mark carry the conversation's identity. Use a neutral, opaque launcher surface over code. Keep the glyph's color stable on hover and selection; show state in the surface. Preserve the drag target and keyboard focus.
- Center a short welcome in the available space. Offer first questions just above the composer as quiet rows, not three outlined inputs. On a short panel collapse the illustration and description before the actions.
- Give the composer one surface. A captured context chip says once what goes along; remove and add use different glyphs. Leave a line for model and effort, keeping Send the same size as Stop. Elide a long model ID in the middle before hiding its text, keep the full accessible name, and do not cut translated labels mid-word.
- Look at the actual focused editor and the corners of Send, not just the container's stylesheet. A host can paint a second rectangular field or push-button face underneath a custom control. Match the backing fill in both states. Reserve an explicit outline for keyboard navigation and high contrast.
- When the view cannot send yet, say why in the context chip's place, beside a send button that waits. A placeholder alone leaves the waiting button unexplained once typing hides it.
- Type prose in the interface font, as VS Code's chat input does, even where the application types its text fields in a code font. Grow the prompt with its lines, two to eight, then scroll; measure the laid-out lines, because a line mixing scripts (Chinese among Latin) is taller than the font's line.
- Keep the window's one accent on the send button: the mark, the chips and the entry toggle stay gray.

**Shape a window that holds a conversation as a conversation application, not as a tool window.** A title band, hairlines between panes, tight corners, one text size and a status bar suit a dense tool window and read as dated around a conversation. The proportions below were measured on the desktop stylesheet of OpenAI's Codex application; they hold with any palette, so take them and keep the product's own colors.
- Build the window as two columns: a side list that runs the window's height, with the application's name on the strip that moves the window, and the conversation under a strip with its title, its commands and the window's controls. Part the columns by their fills, and draw a line only in a theme where the fills are one, such as high contrast. Leave out a status bar that has nothing to report: show what the application reports as a note that leaves again.
- Make a side-list row about 30 pixels high, with a 16-pixel glyph, 8 pixels of padding and corners of 8 to 10. The whole row answers the pointer, and the open row carries a quiet neutral fill, not the selection color, so the accent stays on the main button. A row's own actions show while the pointer or keyboard is on it.
- Step corners with the size of the thing: 8 to 10 for rows, buttons and fields, 12 to 16 for cards, menus and dialogs, about 20 for the composer and a message bubble, none for the window. Keep spacing on a grid of 4 pixels.
- Use a type scale in steps of the platform's interface size, never fixed pixels: about 0.93 for notes, 1.15 for a dialog's title, 1.3 for a heading, and one line at about twice the size, in the regular weight, on a page with nothing else to show. Center that page's mark, line, sentence and buttons, a little above the middle.
- Read a conversation in one centered column no wider than about 768 pixels. Show who spoke by position: the person's words in a bubble at the trailing edge, at most four fifths of the column wide, and an answer plain across it. Write a name only where it adds something, and keep the footer quiet. For completed Harness replies keep Copy, Edit and More discoverable without hover; use hover or keyboard focus for feedback, not entry. A header in every bubble reads as a form.
- Make the composer the window's main object: an elevated surface with the largest corners, growing with its lines, its pickers quiet until hovered, and the send button a disc in the accent.
- Where the reference orders its surfaces differently from the product (its content lighter than its side list, the product's darker), keep the product's order. Do not add a color to copy the lift.
- Every entry of a list the application keeps (projects, recent folders) can leave it from its own menu. When removing only forgets the entry, call it "remove", and let the confirmation say what stays on disk and how the entry comes back; keep "delete" for what destroys data. An entry whose target is gone stays as a quieter row with its reason in a tool tip, a click that tries it again and the same way off the list. An error dialog at every start with no way to drop the entry is a dead end. Where the same confirmation can also destroy data, offer that as a check box that starts clear every time, and let the sentence and the button's label change with it to say what is deleted, what is kept and that it cannot be undone.
- Show text the application did not write (a name from a file, a symbol from a binary, a model's words) as plain text. A Qt Quick `Text` or `Label` left to its default, and a `QLabel` or tool tip in widgets, lays text out as markup when it looks like markup; Qt Quick then fetches an image the text names. State the plain format on every such label, check it in CI, and give a window that needs no network an engine without one.

**Keep file reading literal.** Color ranges in the original document; don't
turn code into HTML or a stack of individually selectable rows. Keep line
numbers out of selection and copy. Check long wrapped lines, Shift-click
across the anchor, same-language Markdown fences, a theme switch and an
unknown file with a manual language choice. Test both directions of text
selection before and after recoloring. Open minified text in the actual
narrow pane, then switch away: a detached document has no wrap cost.

**Give color a job in chat.** A quiet transcript still needs distinctions:
use the theme's navigation ink for live work, a warm file glyph for unsent
writing and a result color for confirmation. Keep the label or glyph distinct
without color. A live update must not move the reader. A draft action must
not submit anything. Put infrequent, consequential actions behind a named,
keyboard-accessible menu and preview the affected message before branching.

**Let people find a command without replacing their draft.** Keep inline
completion in the editor. Give explicit search its own field and reuse the
same commands, selection and shortcuts. After Escape, test both pressing
the trigger and committing it via an input method. Test cancellation too:
restoring focus or cancelling composition is not another keystroke.

### 1.10 Modes that change how a view is made (desktop/web)

A mode that makes the same view another way, such as a quick rough version of a slow exact one, is a property of the view, not another view. Put it where the view is chosen and let it say what it is doing.

**Make it a toggle beside the selector it modifies.**
- Give it a checkable tool button right after the view's selector, with an icon and a one-word label, and the checked fill while it is on. A list of views chooses what is shown; the mode chooses how. Listing both doubles the list (Pseudocode, Fast pseudocode, C, Fast C) and hides that the entries are one view made two ways.
- Make the mode one for every window of that kind. A toggle in one window sets them all, and each shows its content again; windows that disagree about how they were made read as broken.
- Keep two questions apart: the toggle answers "what do I read now" and lasts for the session; a setting beside the application's other defaults answers "what does every start begin with". Saving each click of the toggle would make the start depend on the last click instead of on a choice the person made. Do not ask at every open of a file: a mode that is not the file's and changes nothing in loading has nothing to decide there.

**Say what shows, and why something else does.**
- Name the kind of content on the view's status line while the mode is on. The same text shape from two makers looks alike; the status line is where the view says which one made it.
- Where the mode has no result for one item, show the full form and say why on the status line, and leave the toggle as it was set: the mode is the person's choice, the gap is the item's. The next item that has a result shows it in the mode again.
- Where the mode cannot apply to the whole input, keep the toggle in place, disabled, with its tooltip saying why. Hiding it would move the row's controls between inputs.
- Hide by mode the commands that only the full form takes (transformations, options of its maker), so the row shows what can act on what is shown.
- Start a mode whose result is less exact than the full form off, and say the cost where it is turned on (the toggle's tooltip, the setting's line). A quick result people mistake for the exact one costs more than the wait it saves.

**Keep a control that holds the view apart from the ones that change it.** A control that keeps the view on its subject while the rest of the window moves on, such as a padlock, stands at the end of the row, after the stretch, as a window's own controls stand at the end of its title bar. Between a mode toggle and a menu of transformations it reads as one more of them, and three small controls side by side crowd the row.

**Let edits follow the text on screen.** An edit taken from a line or a word of the view (a rename, a comment, a patch) carries the kind of text it was taken from, not the window's identity, so a target found in one text is never applied to a line of the other. Where only the full form takes the edit, the edit is refused by name rather than guessed.

---

## 2. Accessibility (WCAG 2.2)

Check every design against these before delivering:

- **Perceivable:** All information has a non-visual equivalent (alt text, labels). Contrast ≥ 4.5:1 for text, ≥ 3:1 for large text and UI components.
- **Operable:** Full keyboard navigation, no focus traps. All interactive targets reachable without a pointer.
- **Understandable:** Labels, instructions, and error messages are plain language.
- **Robust:** Markup and structure work with screen readers and assistive tools.
- Never rely on color alone to communicate state — always pair with shape, icon, or text.
- **Test with OS font size set to Large** — verify that layout tolerates text scaling without truncation or overflow.
- **Test with a colour-blindness simulation** (Deuteranopia is the most common) — confirm that all state changes are distinguishable without colour.
- **Validate focus order** — tab through every interactive element and confirm the sequence is logical. Focus must be visible at all times — see §1.3 for the Qt-side focus indicator pattern.
---

## 3. AI-specific UX

When designing screens that involve AI features:

- **User Control:** Users must be able to start, stop, and modify AI actions. Always include Undo or Regenerate.
- **Transparency:** Show why the AI made a decision when it affects the user.
- **Graceful Failure:** When AI fails, provide a clear manual fallback path.
- **Value over Novelty:** AI features must solve a real problem — not exist for demonstration.
- **Uncertainty Communication:** AI output is probabilistic. When confidence is low or the result may be incorrect, surface that — use hedging language ("suggested", "approximately", "review before using"), visual confidence indicators, or explicit labelling. Never present probabilistic output as authoritative fact. For Qt AI Assistant and similar features, provide a "show source" or "why this?" affordance wherever the answer affects consequential decisions.
- **Latency patterns:** AI operations typically take 1–15 seconds. Do not show a generic spinner — users cannot estimate duration from a spinner and become anxious after ~3 s.
  - **Streaming output** (text generation): begin rendering partial results immediately. Show a blinking cursor or pulsing indicator at the insertion point while generation continues.
  - **Long operations** (code generation, image processing): show a skeleton screen or placeholder that matches the shape of the expected result. This anchors attention and sets expectations.
  - **Background operations** (indexing, analysis): surface as a subtle persistent status indicator (progress bar in a status bar, animated icon in a toolbar), not a blocking modal.
  - Never blank the entire screen while waiting for an AI response.
- **Consent before action:** If an AI feature will read, send, or modify user data (files, code, settings), make this explicit before the action executes. A one-line confirmation ("This will read your project files to generate a suggestion") is sufficient — it does not need to be a modal dialog.
---

## 4. Embedded and MCU targets

This section overrides desktop defaults. Read it fully before designing for any embedded, MCU, or hardware-constrained target.

Hardware facts that drive every decision (collect these during the intake step above if not already answered):
- Physical pixel dimensions and DPI
- GPU present? If unknown, assume none.
- Available RAM and flash for UI assets
- Input method: touchscreen, hardware buttons, rotary encoder, pointer
- Whether a board-specific skill exists
### 4.1 Rendering without a GPU

Software rasterisation means every visual effect costs CPU time.

| Allowed | Not allowed |
|---|---|
| Flat solid fills | Gradients |
| 1 px solid strokes | Drop shadows |
| Bitmap (PNG) icons and fonts | Blur or transparency layers |
| Opacity-only transitions | Simultaneous move + fade animations |
| Fixed pixel layout | Flexbox or fluid layout |

Prefer bitmap icons over vector paths — raster cost is paid at compile time, not runtime. Relax these constraints only when a GPU is confirmed.
**Exceptions.** The constraints above apply to runtime software rasterisation. Qt Quick Ultralite supports compile-time-baked gradients via its static rendering pipeline. Some MCUs ship with a 2D blitter or a small GPU that relaxes the no-blur and no-transparency constraints. Verify the hardware data sheet and the Qt toolchain in use before treating the table as a hard prohibition.

### 4.2 Layout

- Fixed pixel layout. No fluid grids, no breakpoints. Design to the exact screen dimensions.
- One task per screen. No overlapping panels.
- Flat navigation: move between screens, not within them. Max 2 levels deep.
- System state (connected, error, active mode) must be permanently visible — no tooltips or hover states.
### 4.3 Interaction

- No hover states. Replace hover-triggered disclosure with explicit buttons or dedicated screens.
- Touch minimum: 48 px is the default. Some controlled environments (fixed-grip medical instruments, secured industrial panels) may justify smaller targets after explicit safety review. Gloved-hand environments (industrial, outdoor): 60–72 px.
- Every action must have a hardware button fallback. No touch-only actions.
- No drag, scroll inertia, or multi-touch unless hardware confirms support.
- Confirm before any action that controls a physical actuator.
### 4.4 Typography

Embedded fonts are bitmaps — size is fixed at build time. Get it right from the start.

| Viewing distance | Minimum size |
|---|---|
| ~50 cm (handheld, appliance) | 14 px min, 16 px preferred |
| ~1.0–1.5 m (HMI, instrument cluster) | 20 px min |
| ~2–3 m (wall panel, public display) | 28 px min |

Contrast ≥ 4.5:1 for all text. Embedded screens often have poor viewing angles and bright ambient light — higher contrast is always better.

### 4.5 Error and safety

- Confirm before irreversible physical actuator commands — this is a safety requirement.
- Error state indicators must be persistent: driven by application state, not transient UI state. They must survive a screen repaint.
- Alarms require three independent cues: color + shape + text.
- Define a safe default screen the UI returns to if the application crashes or loses communication.
- No silent failures — unacknowledged hardware commands must be surfaced visibly.
### 4.6 Desktop → MCU quick reference

| Rule | Desktop / web | MCU / embedded |
|---|---|---|
| Responsiveness | Flexbox, fluid | Fixed pixel layout |
| Animation | Easing curves, ≤ 400 ms | Opacity-only, < 200 ms |
| Progressive disclosure | Tooltips, hover | Explicit button only |
| Touch targets | 44 px recommended | 48 px default (relax only with explicit safety review) |
| Font rendering | Vector, OS-scalable | Bitmap, fixed at build time |
| Status communication | Color + token-based | Color + shape + text |
| Error recovery | Undo | Confirm before action |
| State visibility | Status bar / tooltip | Always on screen |
| Navigation depth | Unlimited | Max 2 levels |
| Localisation | QLocale, RTL mirroring | QLocale only (RTL rarely applicable) |

---

## 5. Audit instructions

When auditing an existing design, categorize every finding:

1. **Critical** — Violates a core UX law or WCAG accessibility rule. Must fix.
2. **Warning** — Potential friction or elevated cognitive load. Should fix.
3. **Opportunity** — Enhancement or AI-driven improvement. Consider.
Apply section 4 constraints first if the target is embedded.

**Extended audit checklist for desktop/web targets:**
- [ ] Motion: are animations ≤ 400 ms, functional, and does a reduced-motion path exist?
- [ ] Typography: are body text ≥ 16 px and no more than three type sizes used per screen?
- [ ] Keyboard: is every interactive element reachable and operable by keyboard alone?
- [ ] Split views: when focus moves between panes, can you still identify both current tabs, the focused pane and the keyboard target without any controls shifting? Check the selector below the tabs at rest, on hover and with its menu open.
- [ ] Colour: are all colours token-based or semantically named? Is colour paired with a second cue for all state changes?
- [ ] Crispness: at 100% scale, do straight icon strokes and 1 px lines cover whole pixels, so thin elements show their real colour? At 125%, does each border and hairline still take one whole device pixel?
- [ ] States: does every control read differently at rest, under the pointer, pressed, with keyboard focus, checked and disabled, in every theme, and does a disabled control stay legible rather than vanish or look enabled?
- [ ] Disabled look: is a control that cannot act its enabled self turned down (same shape, its fill kept and faded, nothing louder than about 1.25:1 on the surface), not a dead block and not an empty outline?
- [ ] Command load: does the window show only the commands that can apply in its current mode, one accent on its main action, and its commands in groups by what they act on, a group wrapping whole?
- [ ] Return key: does Return press the focused button, run the main action only from that action's own inputs, and start nothing from a filter, a table or a child window's default?
- [ ] Seams: does any control touch a divider or the next pane, is any divider wider than a hairline painted whole, and do adjacent panes' first rows share a line?
- [ ] View rows: does every row of commands inside a view have margins and spacing of its own, not a zero inherited from the view's stack; does its main action wear the accent with its report beside it; and do the commands on the selection stand at the end, faint until something is chosen?
- [ ] Touching controls: does a measurement of every window's widget dump, including states that only show while something runs, find two faces within a pixel of each other, a face on tabs, headings or a bare hairline, or a status line whose action makes it taller?
- [ ] Every window: is each window, pane, menu and prompt of the application in an inventory taken from its code, captured at the user's font and theme, and looked at; which were not?
- [ ] Default at open: for each window, which button is the default as it first shows, and should Return press it from a field or a list? Does Return in every field and list of a window without a default start nothing?
- [ ] One accent per window: does every window with buttons show exactly one in the accent, chosen where the window is built, and is each exception on a list with its reason?
- [ ] One drawing per thing: do all lists align and weight their headings alike, all windows take the application's font, and no frame stand around nothing?
- [ ] What worked stays: for each layout changed, is there a failure it fixes, beyond a number that looked unusual? Does the window look as full and as finished as before?
- [ ] High contrast: in the high contrast themes, does each state still read by its outline, is text at least 7:1 and every line at least 3:1, and does selected or highlighted text keep a colour of its own?
- [ ] Localisation: do all user-visible strings use locale-aware formatting? Are containers able to expand 30–40% for translated text?
- [ ] Languages: does every window fit its texts in every bundled language, does a live language switch reword every pane, and do layouts placed by hand mirror right to left?
- [ ] Floating panels: does each open at the golden section on the side lines start from rather than in the dead middle or a corner, snap back to that place, and stay with the person, shortcuts included, in every mode that covers the main window?
- [ ] Conversations: does an empty one say what it does in the middle, are first questions compact chips above one composer box, is the context said once, is prose in the interface font, and is the send button the only accent?
- [ ] Conversation windows: is the window two columns parted by fill, without a title band or an idle status bar; do rows, cards and the composer step up in corner size; is there a type scale with one large line on an empty page; is the conversation one centered column that shows who spoke by position; and does the open row take a quiet fill so the accent stays on the main button?
- [ ] Kept lists: can every project or recent entry be removed from its own menu; does the confirmation say what stays and how it comes back; and does an entry whose folder is gone stay listed with its reason, a retry and the same removal, instead of an error at every start?
- [ ] Foreign text: is every label that shows a name, a path, a symbol or generated text in the plain format, is that checked in CI, and does a window that needs no network have an engine without one?
- [ ] List icons: does every list show each row's icon in its first column, the icon of what the row is or else the list's own, and does a first column of addresses still fit its text beside the icon?
- [ ] Icon palette: is every icon accent and tint outside violet and lavender, with no two groups in nearly the same hue?
- [ ] Tool button states: does a toggle that is on, or a button whose menu is open, take a neutral gray a step beyond the hover gray, unlike any neighboring field's gray, with its label at 7:1, and is the selection color left to selected items?
- [ ] Folds: does every region that folds, not only the code's own blocks, show the gutter's triangle on its first line in both states, so a click folds back what a click opened?
- [ ] Modes: is a mode that makes a view another way a toggle beside the view's selector, one for every window of that kind, off at start where its result is less exact; does the status line say what made the content and why an item fell back; is the toggle disabled with its reason where the input cannot have the mode; does every edit carry the kind of text it was taken from; and does a padlock or other control that holds the view stand at the row's end, apart from the toggles?
- [ ] AI features: are latency patterns, uncertainty, and consent handled per section 3?
---

## 6. References

- Nielsen Norman Group — 10 Usability Heuristics: https://www.nngroup.com/articles/ten-usability-heuristics/
- Laws of UX: https://lawsofux.com/
- WCAG 2.2: https://www.w3.org/TR/WCAG22/
- Modular Scale calculator: https://www.modularscale.com/
- Apple Human Interface Guidelines: https://developer.apple.com/design/human-interface-guidelines
- Microsoft Fluent 2 Design Principles: https://fluent2.microsoft.design/design-principles
- Google Material Design 3 Foundations: https://m3.material.io/foundations
- Windows UX Guide — disabling or removing controls: https://learn.microsoft.com/en-us/windows/win32/uxguide/win-dialog-box#disabling-or-removing-controls-vs-giving-error-messages
- WinUI theme resources (the values behind each control state): https://github.com/microsoft/microsoft-ui-xaml/tree/main/controls/dev/CommonStyles
- Visual Studio Code button states: https://github.com/microsoft/vscode/blob/main/src/vs/base/browser/ui/button/button.css
- Visual Studio Code UX Guidelines: https://code.visualstudio.com/api/ux-guidelines/overview
- Qt QLocale (localisation API): https://doc.qt.io/qt-6/qlocale.html
- Qt LayoutMirroring (RTL): https://doc.qt.io/qt-6/qml-qtquick-layoutmirroring.html

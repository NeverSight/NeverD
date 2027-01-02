# NeverD desktop design profile

Use this profile for NeverD's Qt desktop UI. It captures decisions established
through the Quick Start iterations and the workbench refinement pass, including
user feedback and actual Qt renders. These are product defaults, not a
universal definition of good taste.
Carry forward choices the user has accepted; change them when new evidence or
an explicit request warrants it.

## Style at a glance

NeverD's style on one page, for building a window or judging one. Each line
names where its value lives and the section below that gives the reasons.
The code is the authority: colors are roles in
`ChromeColors.def` (chrome) and `ThemeColors.def` (code views), shapes live in
`theme.qss` and `WorkbenchStyle.cpp`, sizes in `Config.h` and
`ResourceLimits.h`. Where a number here differs from them, they are right;
correct this page in the change that moves one.

The workbench keeps IDA's layout, window names, menus and shortcuts, in Visual
Studio Code's Dark+ (the default) and Light+ colors and its two high contrast
themes; the System theme follows the desktop's light or dark mode, and its
high contrast setting on Windows and macOS. It is a calm, precise analysis
tool: a few solid surfaces a step apart, parted by hairlines, with no
gradients, halos or shadows inside the window. Color is kept for meaning: the
solid-color icons of toolbars and menus, a blue that marks state, and at most
one blue button for a window's primary action. Asked for more polish, the user
wanted this style unchanged, so refine within it ("Visual direction",
"Workbench chrome").

### Colors

Roles in `ChromeColors.def`. The high contrast themes have columns of their
own there and outline what these two themes fill ("Lists, fields, and
states").
For the standalone app, also see [Standalone Harness backgrounds](#standalone-harness-backgrounds).

| Role | Dark+ | Light+ | Used for |
| --- | --- | --- | --- |
| `Window` | `#252526` | `#F3F3F3` | Dialogs, panes and the status bar |
| `TabBar`, `HeaderBackground` | `#292A2C`, `#222325` | `#ECEEF0`, `#F9FAFB` | Tab strip, then table headings and document controls above the page |
| `Base` | `#1E1E1E` | `#FFFFFF` | Lists and read-only text; code views and listings fill with the same value from `CodeBackground` and `ListingBackground` in `ThemeColors.def` |
| `TitleBar`, `MenuBar`, `ToolBar` | `#2D2D2D` | `#F3F3F3` | The one band above the windows |
| `Separator`, `Border` | `#3C3C3C` | `#E5E5E5` | Hairlines between regions |
| `Text`, `SecondaryText`, `DisabledText` | `#CCCCCC`, `#A1A7AE`, `#6E6E6E` | `#3B3B3B`, `#656C73`, `#A0A0A0` | Text that acts, text that describes, text that cannot act |
| `Accent` | `#007ACC` | `#007ACC` | Progress and other marks of state |
| `TabActiveText`, `TabUnfocusedText` | `#FFFFFF`, `#C8C8C8` | `#242424`, `#494949` | Current tab in the focused pane and in another pane |
| `TabActiveBorder` | `#6487A7` | `#587F9F` | Selected vertical tabs; high contrast uses its own top edge on every selected tab |
| `Focus` | `#007FD4` | `#0090F1` | Standard keyboard focus frames |
| `ResizeTrack` | `#0084DC` | `#007ACC` | Full active edge of a workbench divider, not the surrounding gutter |
| `QuietFocus` | `#9B9CA2` | `#6F7177` | Keyboard focus on tool buttons, flat commands and Quick Start actions |
| `ListSelection`, `ListSelectionText` | `#373739`, `#FFFFFF` | `#DFE1E4`, `#292929` | Selected list, tree and table rows, including the command palette and tree indentation |
| `ComboBoxSelection` | `#373739` | `#DFE1E4` | The candidate in a combo box popup, with `MenuSelectionText` |
| `MenuSelection` | `#2C2D2E` | `#E8E9EA` | Highlighted menu items |
| `MenuSelectionText` | `#FFFFFF` | `#292929` | Highlighted text in menus and combo box popups |
| `ButtonPrimary`, `ButtonPrimaryHover`, `ButtonPrimaryPressed` | `#1F709B`, `#247BA5`, `#175878` | `#1F709B`, `#1B5F85`, `#144D6F` | The one main button of a window |
| `CheckboxChecked`, `CheckboxCheckedBorder` | `#365873`, `#719AB9` | `#496F8C`, `#496F8C` | An option's state, not an action |
| `ButtonSecondaryText`, `ButtonBorder` | `#E4E4E5`, `#49494B` | `#3B3B3B`, `#C8CED3` | Standalone secondary button label and hairline; no fill at rest |
| `ButtonHover`, `ButtonPressed` | `#39393A`, `#303031` | `#E5E5E7`, `#D8D8DB` | Feedback on a secondary button; a checked command keeps the pressed fill |
| `ToolBarHover`; `ToolButtonChecked`, `ToolButtonCheckedText` | `#394045`; `#45494E`, `#FFFFFF` | `#DDE3E8`; `#D4D4D4`, `#3B3B3B` | A tool button under the pointer; one that is on, pressed or holding its menu open ("Control states") |
| `Input` | `#303031` | `#FFFFFF` | Resting Output command line and progress track |
| `CommandInputActive` | `#363638` | `#FFFFFF` | Focused Output command line and search fields; use `InputBorder` for the edge |
| `ChoiceField` | `#303031` | `#ECEDEF` | Noneditable selectors in forms |
| `TextField` | `#353536` | `#FFFFFF` | Short typing fields and focused multiline editors |
| `EditorRest` | `#303031` | `#F9F9FA` | Unfocused multiline editors |
| `InputBorder`, `FieldHover`, `FieldFocus` | `#414143`, `#515154`, `#6487A7` | `#C4C9CE`, `#A1A5AA`, `#587F9F` | Form edges at rest and under the pointer; bottom rule for keyboard entry |
| `PlaceholderText` | `#A0A6AC` | `#656C73` | A hint in an empty field |
| `ControlDisabled`, `ButtonPrimaryDisabled` | The button gray at 40%; the main button at 40% | The button gray at 40% inside a 4% edge; the accent at 18% | Disabled fields, standalone buttons and primary actions ("Control states") |

The accent, the main button, keyboard focus and selection are four roles;
keep them apart. A new color is a new role with values for all four themes,
read by the style sheet as `${Role}` and by paint code by its name, never as a
literal.

### Type

- The interface is the bundled Noto Sans, with Noto Sans CJK, Noto Sans Arabic
  and Noto Sans Symbols 2 behind it, at the platform's interface size
  (`QFontDatabase::GeneralFont`). Code views, Output and the text typed in
  fields use the bundled JetBrains Mono NL at that same reading size, or the
  face the person chose; fields do not zoom with the code views (`Theme.cpp`,
  `docs/gui.md`).
- No window sets a font size of its own, and no font size is written into the
  code: the desktop decides. Judge a layout at the desktop's size, not at a
  headless platform's smaller default ("Judging a look", "Auditing every
  window").
- Compare regional punctuation and Han glyphs, not just the resolved family.
  Try SC on a TC desktop and the reverse, including a code field. Let the
  chosen regional face supply its own shapes without changing the process
  locale. In appearance tests check resolved pixels as well as points;
  `QTEST_MAIN` forces 96 DPI for fonts even on a different logical screen.
- Use the same reading size for an emphasized title. A focused pane has
  the strongest weight. The filename in the command center and the current
  search direction use a smaller change in weight. Keep the system's
  heavier face when it already provides emphasis.
- Quiet secondary text with color, not with a smaller size: `SecondaryText`,
  and a view's status line from `makeStatusLine()` ("Workbench chrome").

### Sizes

In logical pixels, which Qt scales for the screen.

| What | Size | Where |
| --- | --- | --- |
| Spacing | A 4-pixel scale. Dialogs default to 16 around the content and 8 between groups. A layout that sets its own spacing keeps it, such as 4 within a group of related lines. | `kWorkbenchStyleDialogMargin`, `kWorkbenchStyleDialogSpacing` and `kLoadQuestionDialogMargin` in `Config.h`; "Hierarchy and proportion" |
| Between two panes of controls | 13, with a hairline in the middle | `kPaneGutter` in `ResourceLimits.h` |
| Between panes that are surfaces | A 1-pixel line that the pointer grabs over 5 | `QSplitter::handle` in `theme.qss`; `kDockingSeparatorLineWidth`, `kDockingSeparatorGrabWidth` |
| Binary comparison's command rows | 2 within a group, 12 between groups | `kComparisonCommandSpacing`, `kComparisonCommandGroupSpacing` |
| A view's row of commands | 6 on every side, 12 between groups | `kChooserViewCommandRowMargins`, `kChooserViewCommandGroupSpacing` in `Config.h` |
| A tab page's first row of controls | 6 below the tabs | `kTabPageControlsTop` in `ResourceLimits.h` |
| A list's status line action | A push button's face, text only, padded 1 by 14 so it is the line's height, 6 from the line's end | `QPushButton[statusAction="true"]` in `theme.qss`; `kChooserViewStatusActionInset` in `Config.h`, a trailing space that mirrors right to left |
| Corners | 3 for push buttons, tool buttons, check boxes, group frames and menu highlights; 6 for fields, cards and the command center; none for docks and views | `kWorkbenchStyleControlRadius` and the other radii in `Config.h`; `kTitleBarCenterRadius` |
| Push button | Padding 4 by 14, 4 by 9 on flat commands, 4 by 4 in the inspector and comparison pair strips; a dialog's footer buttons at least 75 wide, a row of equals without icons | `theme.qss` |
| Field | Padding 3 by 4; 8 on all sides for writable multiline dialog fields | `theme.qss` |
| Check box, radio button | A 14-pixel box, 6 from its label | `theme.qss` |
| Keyboard focus frame | 1 pixel with corners of 2; 1 off a push button's face; 2 around a check box's box and label | `kWorkbenchStyleFocusFrameWidth` and its neighbors |
| Title bar | At least 36 high; window controls 36 wide; the command center at least 24 high and 38% of the bar, between 120 and 600 | `kTitleBarHeight` and its neighbors |
| Menu | Inset 4; items padded 8 before, 24 after, 4 above and below; icon 4 in from the start, check mark 16 in the trailing slot; submenu chevron 10; separators 6 in from the sides; shortcut and chevron at 80% until highlighted | `kWorkbenchStyleMenuItemPaddingLeft` and its neighbors; `theme.qss` |
| Workbench and focus toolbars | A 16-pixel glyph on a 24-pixel face with a target at least 28 by 28; a split menu keeps its chevron room | `kWorkbenchStyleSmallIconSize`, `kIconButtonFaceSize`, `kRowToolTarget` |
| Tab | Padding 10 by 5; no horizontal underline | `kWorkbenchStyleTabPadding` |
| List | Items padded 1 above and below, none at the sides; headings padded 3 by 6; dock filters below the list, jump filters above it | `theme.qss`; `kChooserViewFilterMargins` |
| Scroll bar, status bar, progress | 12 wide without arrows, thumb paints 8 at rest and 12 on hover, drag or in high contrast; at least 22 high; a bar 4 high in `Accent` | `theme.qss` |
| Icons | 16, drawn on a 16-pixel grid; Quick Start's line glyphs 24; About's brand mark matches the height of the two build lines | `kWorkbenchStyleSmallIconSize`, `kQuickStartDialogGlyphSize` |
| Qt's file and font dialogs | At least 860 by 540 and 600 by 460 | `kWorkbenchStyleFileDialogSize`, `kWorkbenchStyleFontDialogSize` |

### Rules every window keeps

- One accent: exactly one button in the accent, on the window's main action,
  chosen from evidence. Its look (`showAsMainAction`) is decided apart from
  the key (the default button and Return); a window of tools calls
  `leaveWithoutDefaultButton()` ("Auditing every window", `SKILL.md` 1.7).
- If the mode changes what the user can do, switch the accent even when
  data is pending or invalid. In Export data, text favors Copy and raw bytes
  favor Save as. Neither is a Return shortcut in the range fields. Keep the
  status above the preview in plain text, with a state glyph on its first
  line, and keep the error visible across a change of format. At narrow
  widths, use `QFormLayout::WrapLongRows` with fields that keep their
  size hints. Check the full format in every language: the Russian end
  address label once crowded “file only” out of the field.
- On a version comparison diagram compare long titles against Qt's
  middle elision on the whole name, not a count of letters. Check combining
  marks, a zero-width run and the full tooltip. Profile the page change
  with many labels, not just one visible node.
- For a numeric limit, measure the longest accepted value with text
  insets. A size policy alone can still leave the editor short at a
  wrap boundary. In Version graph resource settings check the opening
  width, the minimum and a width between them. Reject two fields in
  sequence; the caption and accessible error should move to the second.
- Check a read-only preview at rest, after a click and after Tab. In
  Export data, update notes, MCP results and type diagnostics use the
  dialog's `readPanel` face, not a code canvas. Keep the quiet side edges.
  Show the keyboard cue at the bottom, or around the entire panel in high
  contrast. Don't let a viewport cover the cue. In lists check that an
  unselected hovered row and the selection remain visually distinct. A
  diagnostic with no line must clear the previous mark. Don't retint the
  main views.
- Quiet states: a disabled command in a strip dims its icon and label without
  adding a face. Standalone buttons and fields keep a faint plate; a main
  button keeps a faint accent. Commands that cannot apply in the window's
  mode stay away as a group; single commands disable in place
  ("Control states", "Judging a look").
- Every state reads: hover shows on every enabled control and never on a
  disabled one; a keyboard cue marks the focused control without
  overpowering the content; every control the style
  sheet colors has a `:disabled` rule ("Control states").
- Command rows: commands grouped by what they act on, in the order of use, at
  their natural widths, wrapping a group whole; a command at the foot of a
  list spans the list; text commands keep their faces ("Control states",
  "Auditing every window", "Judging a look").
- Seams: no control touches a divider or the next pane, panes of controls
  part with the gutter, the first rows of neighboring panes share a line, and
  two shapes of one gray never meet ("Judging a look", "Fractional display
  scales").
- Lists: headings start at the left, plain, at least as wide as their text,
  and end in an ellipsis; a column starts as wide as its format; item text
  never moves under the pointer ("Lists, fields, and states", "Control
  states", "Auditing every window").
- One drawing per thing: every window takes the application's font, a group
  box frames something or is flat, a form's labels share one column, and a
  line that can outgrow its window wraps ("Auditing every window").
- Hierarchy: what the task needs first gets the line, as a file's name comes
  before its folder and time, and branding stays below starting work
  ("Hierarchy and proportion").
- Menus: every command shows an icon, in menus built in code too; a submenu's
  icon shows what its commands share; a tall menu scrolls in one column
  ("Icon family", "Workbench chrome").
- Icons: Codicons, the icons of Visual Studio Code (CC BY 4.0), on a 16-pixel
  grid; operand formats outlined from JetBrains Mono NL; custom controls, quick
  start glyphs and the logo NeverD's. Each Codicon and outlined glyph takes
  one solid color for its group of commands from the `Icon...` roles of
  `ChromeColors.def`. On Light+ and Dark+, use muted wheat for folders,
  cyan-blue for Save, blue for navigation and views, teal for lists,
  green for edits and apricot for search. Keep removals and warnings
  distinct. Use the stronger inks in high contrast. No violet or lavender
  for workbench commands ("Icon family"). `IconSet.def` records every
  icon, whose it is and its group.
  A command that varies another keeps its icon and marks the difference;
  judge a draft on the dark menu first ("Icon family").
- Crisp lines: straight strokes on whole pixels at 100%, and chrome lines on
  whole device pixels from 125% to 200% (`DevicePixels`,
  `scripts/check_gui_icons.py`; "Crisp lines on the pixel grid").
- Windows: NeverD's own frame and title bar on every desktop, with a dialog's
  title in the middle; a useful first size and a minimum taken from the
  content, and a fixed size only where the task needs fixed geometry
  ("Workbench chrome", "Resizing is part of the design").
- Languages: eleven of them, Arabic right to left, switched while the
  workbench runs. Mirror geometry placed by hand, and set every text again
  when the language changes ("Languages and direction").
- High contrast: outlines where the other themes fill, from border roles that
  are transparent in Dark+ and Light+, and no `if (highContrast)` in paint
  code ("Lists, fields, and states").

## Visual direction

Aim for a calm, precise desktop analysis tool with clear, readable content.
Build refinement through proportion, alignment, typography, and coherent states.

- Use solid neutral surfaces with small differences between adjacent regions.
  Decorative gradients, logo halos, edge fades, and floating-card shadows do
  not belong in the established Quick Start direction. Preserve approved brand
  artwork; a logo's own colors are distinct from effects added around it.
- Keep a clear accent. Making every icon desaturated gray made the screen feel
  lifeless in user review. The accepted direction uses a readable blue shared
  by action glyphs and file outlines, with a modest emphasis for selection.
  Use semantic roles in `ChromeColors.def`, including light and dark values;
  treat the current palette as a reference, not a reason to recolor other views.
- Identify file formats with labels and shapes. ELF, BIN, and other formats
  do not need separate brightly colored tiles. A missing file is still
  actionable. Soften the name, not the status, and keep a replacement
  picker within reach of the selection.
- Distinguish selection, hover, press, and keyboard focus. Use a restrained row
  fill for the default action or selected file. A thin, visible neutral keyboard
  focus outline is appropriate; a persistent bright blue frame is too dominant
  for these small action glyphs. Keep focus reachable and perceivable.

### Standalone Harness backgrounds

In `tools/neverd-harness-gui/ui/Theme.qml`, keep the project sidebar slightly
darker than the main conversation. Apply these two opaque fills only when
`graphite` is true (dark mode with high contrast off, including a dark
system theme).

| Surface | QML color role | Dark | Light and high contrast |
| --- | --- | --- | --- |
| Project sidebar in `ProjectSidebar.qml` | `Theme.projectBackground` | `#151616` | `Theme.navigationSurface` |
| Main conversation and its header in `Conversation.qml` and `Main.qml` | `Theme.conversationBackground` | `#171818` | `Theme.content` |

Keep these fills separate from the shared palette. Changing `Theme.content`,
`Theme.navigationSurface` or `readingPalette()` also changes derived colors.
Leave the settings and details panes, workbench and floating chat on their
existing roles.

For a background-only change, compare the same populated conversation at
the same size and scale. Check the fills in clear areas, then compare text,
line breaks, spacing, colored icons, selection, message bubbles and the
composer against the original. Preserve the system caret blink in both
empty and populated drafts.

## Workbench chrome

- Open recognized VM files in the existing workbench. Keep the function
  filter, member name and source selector on one visual line across panes.
  Show original instructions beside the recovered body. Use the code gutter
  color for method-local PCs; they are not native addresses. Follow only
  reported line mappings. A source file without instructions should say so,
  not look like an empty or still-loading disassembly. Close the function
  list and check that both selectors remain reachable. Verify a mixed JAR,
  a renamed input and a return to the original native desktop.
- Web source, Wasm and .NET CLI files use the same main panes, not another
  viewer. Compare an inline script with its original lines and a managed
  method with its actual instructions. Keep source language distinct from
  the language of a recovered body. Don't fabricate a mapping for a brace.
- Test **G** from each pane. The value must match its gutter: the original
  Web line even in a section, or an actual instruction PC, never a row
  index disguised as a PC. Try a gap, then jump and go back with pane
  synchronization off. Browsing filter candidates should not move the code.
  Follow a citation into another archive member, then go back. Verify the
  member before moving either cursor or consuming history. Try a tabbed
  reader and a floating one; don't reopen unrelated panels. If one side
  has no content, the chat chip should follow the side that does.
  Repeat Return and Escape without taking a screenshot in between. The
  extra event loop used for a capture can mask a lost-focus race. Start
  typing a new filter while a different member is still being read.
- Give the component and function pickers a temporary selection of their
  own. Type a filter, move past the current choice and cancel: neither the
  code nor its navigation history should change. Make identical names
  distinguishable by their actual location. Check the full name with
  keyboard focus and with an input method. Search across functions in one
  member, then back to the first result. An inline Web excerpt is not a
  second occurrence. Keep Find in this pane distinct from document search.
- Keep long-lived tools beside the document, with a single tab title and
  one set of window controls. A drop on Quick Start should open the
  same workbench tab as the command in View, not a separate dialog.
  Shrink the dock first, then its host. Wrap the input row before clipping
  a verb, leave space for the results and avoid nested vertical scrollbars.
  Prefer a quiet glyph and one line of guidance over a second header.
  With an input selected, keep the pickers reachable beside its name.
  Check the empty, busy, populated and stopped states in every theme.
- Let a comparison use the width of the document. Fold setup after
  success, not while the worker might still reject it. Give each side a
  short, unambiguous name. Keep the same row across the two listings,
  including gaps. A selected row still needs to say what changed. Use a
  quiet mark rather than replacing the selection color. Try two lines
  that differ by one digit: mark the difference without changing what
  the user copies. In a narrow dock, stack the inventory and reader
  before squeezing the two listings.
  Keep each file, loader and base address together when swapping sides.
  Test Next and Previous difference across a page boundary, including a
  manual selection during a pending jump. Offer a saved comparison to the
  version graph only while it still represents the displayed result.
  When filtering snapshot differences, compare full values before eliding
  and keep both sides aligned even if the visible name or digest is the same.
  Test the real scroll-area host at a short height. A table with its own
  scrollbar should not set the height of the entire window to its preferred
  row count. Retain the minimum height of wrapped controls. Open a review,
  then another page from it. Use Back twice and check the origin of focus,
  the draft and the selected pair. Open the pairing page, use Find,
  press Return in the search field and back out without changing the pair.
  Open it again from another row. Keep the draft, not a stale chooser.
  Click a visible candidate in both directions; a row number alone does
  not prove a click reaches the function in a mirrored viewport.
  At short heights check the last button as well as the first row.
  File pickers can still be dialogs.
- In a saved version graph, compare the two ends of the selected report,
  not the first two snapshots in the project. Switch source pages, then
  come back from a detail tab. An empty report should clear both sides.
- Translate known structure titles, not the names that came from the
  inspected file. Search by the displayed name, the original title and
  the table ID. All three should reach the same table.
- A restored Object Inspector is a view of the workbench's current target.
  Exercise both orders: restore the dock before the file loads, and create
  the dock when the project layout is restored. Verify actual rows, not just
  the title. Close the target and check for one quiet message, not a second
  file picker. Switch files with the tab hidden and reopen it.
- Match the unit the user sees, copies and edits. In a PE directory row,
  show both address and size. Editing either one must preserve the other,
  including a pending change. Keep the full record behind a named byte
  action. Test a true 64-bit number, an unmapped entry and the certificate
  file offset as well; an eight-byte span alone does not identify a type.
- Check the inline confirmation mark on both light and dark fields. Use
  the theme-colored edit tick, not the white tick of a filled checkbox.
  Test a click as well as Return; neither should reopen the editor.
- In a field table, right-click a row other than the selection. Edit the
  value in that row, not in a separate dialog or workflow. Test Enter,
  Escape, a rejected value, Undo and Save As. Keep read-only rows legible.
  Mark original and changed bytes with minus and plus as well as comparison
  colors. Switch themes with a byte run selected. Check that switching
  targets cannot carry over changes or lose an unsaved value silently.
  Show width and byte order for stored fields, not a wall of identical
  status labels. Distinguish editing an encoded value from following its
  target. Save a new copy, make signature impact explicit per export, and
  compare it to the original without changing the active file.
- After a package assessment, leave a short list beside the selected
  finding. Keep the full JSON one tab away, not as the introduction.
  Give the distinguishing columns the spare space, not the status.
  Check the trailing column once the vertical scrollbar appears, then
  drag a text column and verify that resizing respects the new width.
- Test a folder, one object file, two ordered inputs and a saved report.
  Dropping two versions stages a comparison, not permission to run one.
  Dropping on a specific input should change only that field. Show what
  will happen before accepting a drop; never ask the source to move it.
  Hide, float, redock and reopen a page. Check that its selection survives
  and that Find, Save, Return and Escape still belong to the focused view.
  Quit with an edited tab hidden; cancel the prompt and verify the edits.
  Then quit with the clean tab visible. A dock may forward Close to its
  guest: a dialog that ignores Escape must not veto the host's close.
  Verify a plain folder and a recognized bundle separately. Return from
  a child to the filtered row. A preview should show the next action,
  not a page of disabled controls for evidence that has not been captured.
  Keep a file's name, the preview counts and its confirmation together.
  Maximize the host and check the spacing between the painted lines.
  A label can fill all the spare height with its text stranded in the middle.
  Put stretch outside the group, not between the title and the action.
  Repeat with another file over an existing report; identify which file
  each region describes. Check the bundled launcher over Stop, Export
  and Copy at both ends of the width range. Reflow a default launcher
  rather than shrinking the conversation or moving a user's custom position.
- Find a name, a source line and an instruction in a narrow Harness rail.
  Test a second page: an excerpt is not a verified location. Read the hit,
  return to the same result and check that switching objects clears its
  context. In compact chat, preview and copy without losing the draft.
  Find text in the preview with a chat search already open. Esc should
  dismiss one layer at a time and leave the transcript match intact.
  Check a long member name, wrapped code, keyboard focus, RTL and all themes.
  Check the first visible title against its actual contents rectangle,
  not just its accessible text. Assert the requested test width after the
  host has laid out the panel. Show one range across local and saved pages.
  Scroll the focused field out of sight, then repeat Find. Try a minified
  line longer than one preview page: copy and compare the original text
  across the page boundary, including non-ASCII characters.
  Try a hit on a later page, including a CRLF boundary. Keep line labels
  out of the copied text. Highlight only the actual hit, not a matching
  name in a different member or a stale result from another project.
- Give paired copy and save glyphs the same quiet toolbar ink. Reserve a
  success check for the button that just copied. Keep its width and its
  neighbors fixed. Repeat the copy, wait for its tooltip and icon to reset,
  and try the other pane by keyboard in all five themes.

The workbench keeps IDA's layout, menus, and shortcuts with Visual Studio
Code's Dark+ and Light+ colors. When asked for more refinement, the user wanted
the overall style unchanged, so refine within it instead of restyling it, and
judge each change in the real window.

- Treat the accent as a state color. Selection, keyboard focus, the current
  position, and progress may use it; chrome surfaces may not. A full-width
  accent status bar read as decoration, so the status bar shares the windows'
  surface below a hairline, as in Visual Studio Code's Modern themes
  (`StatusBar`, `StatusBarText`, `StatusBarBorder`).
- Let the chrome read as few surfaces. The menu bar shares the toolbar's
  surface, so the band above the windows reads as one piece. Separate regions
  with 1-pixel hairlines (`Separator`, `StatusBarBorder`) instead of boxes,
  raised panels, or shadows.
- Quiet secondary text with color, not with a smaller size. Status lines,
  legends, and counts that describe rather than act use `SecondaryText`. Build
  a view's status line with `makeStatusLine()` in `ShrinkableRow.h`, so its
  margins and color match the other views.
- Separate the selected page from the focused pane. Idle tabs share the bar;
  `TabHover` and `TabHoverText` sit between idle and current in emphasis.
  The current tab joins its page. Use weight for the focused group's title,
  not an extra line above the controls. Measure the heavier width before
  focus moves. Keep the same close target and both ends of an elided title.
  Compare two single-tab panes in high contrast: the ink and paper match,
  so the letterforms have to show which pane has focus. Keep the top line
  on each selected tab in these themes. Use only the bottom edge on a
  hovered, unselected tab. Keyboard focus is an independent inset frame.
  As you move from title menus to tools to tabs, check for the same cool
  gray hover, not three unrelated accents or a second selected page.
- Measure the close mark against the whole tab button, not the text.
  `WorkbenchStyle` has already inset the button. Use equal padding; a
  second trailing margin moves the paint but not the target. Compare
  rest, hover and press in both directions. The face can change, not
  the center of the cross or the width of the title. Check at least
  3:1 against the inactive tab's hover wash as well as the button face.
- Look at the strip, column headings and page together. In standard themes
  keep `HeaderBackground` between `TabBar` and `TabActive`. A heading is
  closer to the content it describes than the tabs above it. Use the
  same layer for the F5 and bytecode controls with `makeDocumentHeader`.
  In a wide dock with one short title, check the empty stretch beyond
  the last tab. It belongs to the stack, not the tab bar. Match the
  strip there without expanding a tab's hit area.
  Keep the outer status bar quiet: the direction is an active setting,
  the disk is secondary, and any rule separating them must disappear with
  the label during a temporary message.
- Check the menu and toolbar again after narrowing the real window.
  Reserve a full icon face for the extension button. A quiet three-dot
  **More** fits either direction and cannot be confused with Forward.
  Check the actual Qt extension buttons rather than just rendering their SVG.
- A toolbar selector is a choice, not a text field. The representation in
  `CodeView` and the origin and spelling in Local Types use
  `QComboBox::setFrame(false)` for the adjacent buttons' hover and open fills.
  Keep the chevron and keyboard baseline. High contrast retains the
  full outline. Selectors in dialog forms keep their normal field edge.
- Show a control when it helps. A dock tab shows its close button only while it
  is current or hovered, and the hidden button keeps its space so the tabs do
  not shift (`DockTabBar` in `Docking.cpp`). Access-key underlines appear only
  while Alt is held or a menu opened from the keyboard is showing
  (`WorkbenchStyle`), as on Windows and GNOME.
- In a crowded dock, shorten long titles in the middle. Preserve the view
  letter or number and keep short labels at their natural width. Scroll
  before every title collapses. Offer the full title on hover without
  replacing a pane's own tooltip. Check a solitary tab after closing siblings.
  At overflow, measure the two actual scroll targets, not just their icons:
  native minimum widths can overlap in a Fusion bar. Dim the unavailable
  direction and test both ends in mirrored layouts.
- Keep the translated action and its binding intact. For display, use
  `withoutMnemonic` to hide access keys, including suffixes such as `(&F)`,
  while keeping literal ampersands and the menu's ellipsis. Use
  `commandTitle` for a window title or tooltip without the ellipsis.
- For a form row with an access key and several controls, pass a `QLabel`
  to `QFormLayout::addRow` and call `setBuddy` on the label with the input,
  not the Browse button. Qt can infer the buddy for a widget but not for a
  layout. Check both `&Artifact` and `输入文件(&A)` in the rendered form;
  `QLabel::text()` keeps the marker even when it is drawn correctly.
- In the command palette and shortcut help, show “No results” over the
  empty list, not in a dummy row. Clear the filter and check that the
  message disappears and the palette has a current command again.
  Short results free the space below the command palette. Keep the
  field anchored, restore the full row budget on clear and never
  resize the separate Shortcuts window while filtering.
- Every list shows each row's icon in the first column (`itemIcon` in
  `ChooserView.cpp`, else the list's own icon from `Choosers.def`):
  Functions and Names by kind (`functions`,
  `function_library`, `imports` for an import, `function_thunk` for a thunk, `data_item`,
  `string_item`), Segments `segment`,
  Strings and Computed strings `string_item`, Imports `imports`, Exports
  `exports` or `entry` for an entry the loader names. Cross references
  pairs the translated direction with `up` or `down`. Keep `xrefs` for
  equal or missing endpoints: an arrow would guess a direction.
  String references, Search results, Bookmarks and Patched bytes use the
  list's own icon. Type libraries, a window of its own, shows `type_libraries` on each
  library, in its Add dialog too. On 2026-12-02 the user found that
  Segments, Names and Strings looked poor without the icons Functions has,
  then named Type libraries, String references and Computed strings in turn;
  the lists left after those took the same rule.
- Use `rowIcon()` for repeated glyphs in lists, type pickers, jump results
  and waypoints. It shares the command's SVG, not its pixmap cache key.
  Set the Jump anywhere list's icon size explicitly to
  `kWorkbenchStyleSmallIconSize` (16 logical pixels), as in Functions.
  A list view can default to larger icons even with the same SVG. Compare
  two recent addresses and two search rows at 1× and 2×. Change the local
  icon slot, not the shared history glyph, toolbar, or text size.
  Leave the empty preview free of a code gutter. Down should preview the
  first entry without taking the caret out of the expression. Test six
  history rows in high contrast; borders must fit inside the same height.
  Judge the first screen beside Functions: two columns of quiet teal read
  as one. Keep that teal for ordinary function cubes. Use blue for imports
  and cross references, amber for exports, cyan for segments and data, and
  peach for strings. Keep a symbol's hue in Names and jump results. Pick the
  `RowIcon...` group with `NEVERD_ICON_ROW_TONE` in `IconSet.def` only when
  it differs from the command. A command tone also supplies the default
  row family. In standard themes give these strokes more
  contrast than the function cubes and less than names; in high contrast
  use the row group's full tone. Check both resting and selected rows.
  Navigation, search and library row inks double as PE, ELF and DEX/WASM
  badge text. Check `recentFileBadgesStayDistinctOnSelection` on the
  list, hover and selection too. The 3:1 icon check alone misses faded
  text on a light selection; small text needs 4.5:1.
  Use `icon()` for commands, tabs, library functions, thunks and entry
  points. Let `ChooserMetadata` put addresses, segment labels, lengths and
  ordinals behind names in emphasis, without dimming selected text.
- The code views fold the includes and declarations (`PreludeRegion`) and an
  LLVM view's attributes and metadata (`EpilogueRegion`) from the gutter's
  triangle on their first line, as brace blocks fold (`CodeText::rebuildLines`
  marks them; a click goes through `setRegionFolded`). On 2026-12-02 the user
  showed that after opening the declarations by clicking their summary there
  was no way to fold them back with the mouse, and asked for the triangle.
  The collapsed arrow and summary share `CodeFoldMarker`. Keep `CodeFold`
  subtler than the current line and distinct from `CodeLinkedLine`, the
  stronger highlight for other rows linked to the same instruction.
- Computed strings' row of commands is the view's toolbar
  (`computedStringsBar`): Scan all functions first, in the accent
  (`showAsMainAction`), as the command the view is for; the scan's report
  beside it in `SecondaryText` (the `statusLine` property); Conditions… at
  the row's end, faint until a row is chosen, since it describes the chosen
  row. A finished scan's button reads Scan all functions again, faint, until
  the analysis changes, where it had read a faint Continue. The row keeps
  `kChooserViewCommandRowMargins` and `kChooserViewCommandGroupSpacing`. On
  2026-12-02 the user found the colors of Continue and Conditions… ugly and
  the scan's report too close to them, with no room to breathe ("Judging a
  look"). `WorkbenchUnitTests::computedStringsRowStandsApartAndActsWhereItCan`
  holds the spacing and the states. When the report no longer fits
  between the commands, give it the full row underneath instead of
  wrapping it one word per line. Widening the pane restores one row.
- The pseudocode window's Fast toggle (`codeFastMode`, icon `source_fast`, a
  lightning bolt) sits right after the representation selector. Keep the
  F5 row in one muted ink (`IconMode`) at rest. Use shape to tell instruction
  rows (`source_assembly`) from frame slots (`source_stack`). Hover gives
  a hint of the command hue. Only a checked mode or a button holding its
  menu open gets the full accent and the pressed fill. Keep the open padlock
  (`codeLock`) neutral at the row's end, after the stretch.
  Relabel open selectors by item data with signals blocked. Change button
  text and hints together; do not reload the document to translate chrome.
  Fit the group to the translated captions, not the English widths or the
  previous icon-only size. At split widths keep every mode reachable and
  drop peer captions together. If the icons alone still cannot fit, move
  the intact group below the selector; test with the conditional library
  button visible. Recheck narrow → wide, a long locale, RTL, high contrast
  and a non-default checked mode with a selection intact. Check the status
  line and local fold captions too, leaving source and prior logs alone.
  On 2026-12-01
  the user asked for a button in the pseudocode window that starts the
  workbench in fast mode, with its design
  worked out, and then whether the mode belongs in a startup setting or in
  the window: the answer was both and not the open-file dialog. The same
  night, looking at the window, the user found the padlock between Fast and
  Optimization in the way and asked for it at the far right, and decided
  that fast mode starts off, because the fast text's accuracy falls short.
  So each start begins as Options > General's "Start in fast pseudocode"
  says (`settings::FastPseudocode`, off by default,
  `SourceDefaults::startsFast()`), and the toggle's tooltip says the fast
  text is less exact than the full decompilation. The toggle changes the
  mode for the session (`SourceDefaults::fast()`) and is one mode for every
  pseudocode window; it applies to Pseudocode and C and hides for LLVM C and
  the IR views, which have no fast form. While the fast text shows, Optimization
  hides, the status line reads "Fast pseudocode, for reading", and edits
  carry `fast`, which the worker refuses for source edits by name. A function
  the fast route leaves out shows its full decompilation, the status line
  says "Fast pseudocode leaves this function out: <reason>. Showing the full
  decompilation.", and the toggle stays on; a program the route does not read
  disables the toggle with the reason in its tooltip. Choices the user may
  overrule: one mode for all windows, the toggle lasting for the session
  only, and hidden rather than disabled for LLVM C and the IR views.
- Let a toggle's glyph carry its state when the glyph can change. A
  disclosure chevron points where its panel goes, and a padlock closes and
  opens (`lock`, `lock_open`). Such buttons set the `glyphToggle` property,
  which keeps the checked accent fill off them, even while pressed: the user
  found an accent-filled lock in every floating caption too loud. Keep the
  fill for toggles whose glyph stays the same. Beside a label, use a
  12 px disclosure with extra padding rather than a platform's full-size
  arrow. Compare Settings in the comparison dialog with the Pathfinder
  panel headings, open and closed, in both layout directions. Keep the
  icon-only sidebar and paging arrows independent.
- In a floating caption, group Lock and Dock before the window controls.
  Mirror the layout as a unit. Use 16 px marks on 36 px targets, with an
  8 px gap between the groups. A maximized pane needs two distinct actions:
  Dock puts the pane back in the workbench (inward arrow into a split
  window, also in the tab menu); Restore changes only the window size
  (overlapping windows). Keep the window controls neutral.
- Give popups room and a soft shape. Menus have a 4-pixel inset, item
  highlights with a 3-pixel radius, and separators inset from the menu's
  edges; tooltips pad their text. Keep radii small and consistent, and do not
  round docks or views. A combo box's list drops below it and reads as a menu
  (`combobox-popup: 0`, and the styled item delegate `WorkbenchStyle` gives
  every combo box so the style sheet's item rules apply).
- Use `ToolTipBase` and `ToolTipText` for a hint, not a menu's frame or a
  floating window's edge. Keep a small corner radius and draw a one-pixel
  `Border` only in high contrast. In Widgets let `PE_PanelTipLabel` paint
  the fill over transparent corners. In Quick use `ThemedToolTip`; keep the
  caption hint inside the shadow margin, including longer translations.
- Keep a menu icon close to its label: NeverD's 16-pixel icon column uses
  about 8 logical pixels of separation, with text aligned across icon,
  checkable and plain items. Use the workbench's menu metric, not the
  platform's DPI-adjusted small icon size. Check the physical bounds at
  non-default logical DPI as well as at 2×. The icon identifies the command.
  Switching it on must not box, tint, replace or move that icon. Put the
  check mark at the trailing end, after the shortcut and before any
  submenu chevron.
  Reserve the same space while off. Mirror the whole row right to left. Check
  actual renders with shortcuts and submenus in both themes. This follows
  [Fluent's proximity and spacing guidance](https://fluent2.microsoft.design/layout)
  and [VS Code's aligned menu columns](https://github.com/microsoft/vscode/blob/main/src/vs/base/browser/ui/menu/menu.ts),
  while retaining NeverD's desktop density and colored icons.
- A code window's context menu keeps the two jumps, rename, set type,
  comment, bookmark, copy and selection commands directly available. Group
  references, function tools, variables and calls, optimization and display
  by object, not under “More”. Separate Delete function and resets from the
  edits above them. Keep Copy (pages), Copy address (0x) and Copy link
  (chain) distinct. Show number previews together under Number format only on
  a number. Leave out empty groups and commands that belong exclusively to
  disassembly. Reuse the original actions, shortcut labels and toolbar
  icons. A submenu must still act on the pane that opened the popup.
  Check the full menu height on a 720-logical-pixel display, plus keyboard
  entry, Escape and a detached pane. Keep row height and type size intact.
- Keep menus taller than the available screen in one scrolling column.
  `WorkbenchStyle::SH_Menu_Scrollable` enables Qt's top/bottom scrollers,
  wheel input and keyboard navigation on every desktop. Fusion's default
  instead wraps overflow into additional columns. Use the shared style for
  main menus, context menus and submenus; do not split actions manually or
  impose a fixed menu height. Check an actual overflowing popup, including
  arrow interaction, wheel direction and keyboard access to its last item.
- Keep one comment command labelled **Enter comment...**, with `;` and `/`
  as equivalent shortcuts. Do not restore the separate ordinary-comment
  action or its `:` key. Scope these
  keys to analysis views so text fields retain normal punctuation input;
  keep only the primary key `;` in menus. The user rejected the crowded
  `;, /` menu hint. Show both bindings in tooltips, shortcut help and the
  command palette, and check aliases for conflicts. Let Qt render the primary
  menu shortcut; do not append aliases to the action's label.
- Keep code-window generation separate from Tab navigation. Local IDA 9.4
  verification showed that F5 from disassembly creates another pseudocode
  window, even for the same function, while F5 inside pseudocode refreshes
  that window. Tab reuses a code window. In NeverD, preserve the last code
  pane for Tab round trips; use the same generate/refresh rule for MedIR and
  the other representations. Additional documents become tabs and may float
  independently. Resolve the function from the originating code pane when
  it differs from the background disassembly. Check pending jumps, independent
  contents, language choices, detached panes, saved layouts and project close
  across the shared Qt controller, without platform-specific key branches.
- Open a document in the working disassembly's tab group, even behind
  another tab. Preserve a user split or floating window. If the listing
  was closed, reuse a document group, not Functions or Output. Close
  all document tabs and check that the next one recovers the reading
  area without disturbing either tool pane. Keep comparisons side by side.
  Rehearse the actual toolbar action against three desktops: fresh,
  a subview still open below the listing, and the same pane closed
  before saving. A hidden dock can still own a splitter slot. On the
  first explicit request after restore, compare tab groups, not just
  visibility. Switching windows, floating a pane or dragging a tab
  should not silently reset the desktop. Check click, shortcut, repeat,
  close and reopen with Functions and Output in place.
  Code is the side-by-side exception. Save pseudocode below the
  disassembly, once open and once closed. Restart, open a file, then
  try F5, Tab and an IR command separately. Check the top edges and
  heights match, the first document opens to the right, and another
  representation reuses that column. Do not reapply the default to
  panes the user moves in the current workspace.
  Test **Reset desktop** separately. Move both Strings and pseudocode
  below the listing, leave them open, then repeat with both closed.
  Reset twice. Click Strings and press F5 from the listing. Reverse
  that order and try Tab immediately after reset. Send the key to the
  active window: explicitly focusing the listing hides a missing focus
  handoff. Check groups and pane geometry, save, restart and repeat. Closing
  a dock by itself retains a placeholder; resetting a desktop must not.
  Clear only that window's layout, never the whole process, the saved
  workspace catalog or the documents. An ordinary close and reopen must
  still recover a split the user made after reset.
  Give a full-height task inspector a document tab. Split search matches
  below the document only: keep Functions and Output visible, and check
  Jump still lands over the document after a click in the matches.
  Open the task list with no jobs on a short display. A hint belongs
  in the list viewport; a hidden report must not resize the desktop.
  Check that selecting a job replaces the hint with its actual results.
  Opening Pathfinder selects it. Adding a waypoint leaves the source tab
  usable for the next one, including after closing Pathfinder.
- Place a new pane browser over its source, not over the entire workbench.
  Set scope labels first. Fit the browser to the pane without squeezing
  its controls or covering the other column unnecessarily. Measure in
  global logical coordinates before it appears. Keep the frame inside
  the visible workspace where it fits, otherwise use the display's
  available area. Respect explicit positions and compositor placement.
  Widen Functions, select Hex and click back in Functions. Open Jump with
  the listing both behind Hex and closed. It belongs over Hex, not the
  sidebar. Try a split, a detached pane and a negative screen origin.
  Move Find and invoke it again. Check the actual frame, not just its
  parent. Leave the command palette's anchors alone.
- Open the command palette where it was asked for. A click on the title bar's
  command center drops it from the bar's bottom edge, centered under the field
  and at least as wide (`TitleBar::commandPaletteAnchor`), as in Visual Studio
  Code. Its key and menu item keep opening it over the pane its commands act
  on; focus mode, whose caption has no command center, relies on that.
  Without a file, name the action, not the application. Center the lens
  and filename together. Show the action's native shortcut only in spare
  trailing space. Mirror the slot but not the modifier order (try ⇧⌘P
  in Arabic). Rebind the key, clear it and try a long filename. The hint
  must never cause an extra character to disappear.
  Check `CommandCenterHint` on the field and the shortcut on `KeyHint`
  composited over the field, hover and open fills. Use title ink for a
  shortcut, not the quieter lens ink. Tab to the title, press Return,
  then click it with a caret in a pane. A click must leave the pane as
  the command target. A literal `&` in a filename is not an access key.
- Draw every glyph from `IconSet.def`. Arrows are its chevrons; message boxes,
  file dialogs and their tool buttons take its icons through
  `WorkbenchStyle::standardIcon` and `fileIcons()`, not the platform icon
  theme's.
- Check the text on real analysis rows, not just a swatch on the page.
  On the stock palettes keep addresses, byte values, numbers and syntax
  at 4.5:1 on the page, the current row and the linked source row where
  used. Composite translucent fills first. In ordinary themes, use blue
  for operations, plum for control flow, warm gold for names and softer
  greens for notes. Let long rules and repeated addresses recede. Keep
  disassembly, source and both chat renderers in the same syntax family;
  do not borrow an icon color for a keyword.
- Keep categorical colors related. The navigation band's dark colors were
  harmonized in OKLCH: each category keeps its hue while lightness and chroma
  stay within one band. Use a quieter blue for regular functions, which can
  fill almost the entire strip. Center 12 pixels of color in a 24-pixel
  click and drag target.
  Legend swatches are 8-pixel squares with a 2-pixel radius. Test each
  mapped class against the toolbar at 3:1 or better. Fit the six keys as
  complete rows, not five labels and a fragment. Measure with the actual
  font; the same cells govern height, paint and hover. Only elide a key
  wider than a row, and reveal that name on hover. Mirror the legend in
  RTL without reversing address order or giving the keys drag targets.
  Preview a location with ticks in the margins and the matching swatch,
  not a second position arrow. Check both ends of the strip, then scrub
  directly over the current pointer. Its outline and the lower tick should
  both survive. In spare room show the full address at the UI size in the
  code face. Lose the segment before the digits. Never truncate an address
  to fit the legend. In the other direction, trace matching runs in the strip's
  lower gutter on legend hover. Reuse the run rectangles, without dimming
  other classes, changing the cursor, resizing or requesting another map.
- The workbench draws its own title bar, after Visual Studio Code's custom
  title bar (`TitleBar`, `WindowFrame`): the menus sit in a 36-pixel title bar
  on the menu bar's surface, a command center names the open file and opens
  the command palette, and the square window controls take a light wash on
  hover. Keep Close neutral at rest. Let a muted rose wash and a contrasting
  cross signal hover; deepen the wash on press instead of flashing salmon.
  Use WindowCloseHover, WindowClosePressed and WindowCloseText for the main
  frame, dialogs and floating title bars. Do not recolor tab close glyphs.
  In Light+ and Dark+ keep the fill below 2:1 against the title bar and the
  cross at least 4.5:1 against either fill. In high contrast, distinguish the
  face and keep the cross at least 7:1. Use the full 36 × 36 target;
  center a 24 × 24 highlight with a 5-pixel radius, like the neighboring
  icon tools. Keep the window glyph 14 pixels. Don't inset split buttons,
  labelled commands or tab scrollers. A floating caption draws its face
  once, without a toolbar fill under it. Round both edges after mapping
  the face to the device, including the child widget's offset. At 125%
  and 175% an unaligned edge loses a pixel to blending. Check hover,
  press, keyboard focus and leave at integer and fractional scales. The bar dims
  while the window is inactive.
  Dialogs take a title bar of their own, with the title in the middle and only
  the buttons their window flags ask for (`WindowFrame::frameDialogs`). Draw
  the bar's glyphs and the Wayland shadow from `ChromeColors.def` roles
  instead of borrowing the platform's.
- Use the application's frame, menus, controls and shadow on all desktops;
  native APIs still provide movement, resizing and window-state transitions.
  On Windows, NeverD draws its own frameless edges and shadow and disables
  DWM's non-client rendering; verify snapping, resizing, maximize and full
  screen with the native platform plugin. Read the
  [Windows desktop notes](windows.md) for transparent native-handle setup and
  desktop composition checks.
  Cocoa hosts a frameless window, and the platform hook disables its native
  shadow. Each platform's part lives under `app/platform`
  (`WindowFramePlatform.h`). For macOS input and validation details, read
  [macOS Qt rendering and input](macos-qt.md).
- Keep the signature elements. A toolbar with one clear accent per group
  reads better than a row of gray icons or a different hue on every button.
  Use the family's menu and tab color for each accent ("Icon family").
  Compare an enabled toolbar with the same window empty. Disabled controls
  should be dimmer; ordinary actions must not look disabled.

Use Visual Studio Code as a reference for technique, not as a palette to copy
wholesale. The installed build keeps its themes in
`/usr/share/code/resources/app/extensions/theme-defaults/themes/`;
`dark_modern.json` and `2026-dark.json` show how it separates surfaces with
borders, quiets secondary text, and reserves the accent. Give every new color
a role in `ChromeColors.def` or `ThemeColors.def` with light and dark values;
style sheets and paint code read roles, never color literals.

## Lists, fields, and states

Preserve both ends of a segment-qualified address. Test adjacent rows
with the same prefix and different last digits at the default width
and after shrinking the column. Check the rendered cells, not just
the model strings. String references and Pathfinder use the navigation
tone, distinct from the warm string glyph; repeat them at row intensity.

Use `ListSelection` and `ListSelectionText` across subviews, including
Functions and its focus sidebar. A full-width row needs a quieter fill
than selected text (`Highlight`), yet it must stand out beside a hovered
row. Check Exports with a single entry, Names with a nearby hover, and
adjacent selected rows. In a tree the branch gutter must join the row
without a stripe of the text-selection color. Keep the focus outline in
high contrast.

In Local Types, keep paging below the list so that filtering does not
move the first row. Fit the page number to its contents. Hide the group
and omit the redundant range when everything fits on one page. Do not
hide navigation just because a request is in flight. Check the last
page, one match, no matches and clearing the filter. An empty source
preview has no current-line highlight. In a narrow split the edit
commands wrap together rather than cutting off the origin. Keep the
counts in Local Types and Type Libraries readable in the status color.
Try an origin with no matches as well as a name that misses. Neither
means the file has no types. Keep the caret in the filter while arrows
preview rows. Respect manual column widths; automatic ones can grow for
a wider value on the next page.

In a dense command strip, size the ink separately from the target.
`makeRowTool` takes the icon: pass `icon()` for actions such as Add,
Delete and Export, `rowIcon()` for supporting navigation and Copy.
Keep the 14 px glyph in a target at least 28 px square. Start with a 2 px
gap within the group. Compare keys, captions and icon-only commands on
the same baseline, including disabled actions. Do not shrink keys to fit.
Mirror Back with paging; Copy and Export keep distinct accessible names.
In the layout table, leave a character between the longest member and
its type without displacing the type column.

Open Plugin context menus with no contributed commands, then with several.
An empty list needs a short next step and Close, not an editable table
with nothing to restore. Check the command placement and icon controls
again with actual rows. In each locale the placement hint and menu option
should name the actual submenu. Measure the placement choices before
sharing the remaining width. Tab through placement, path and Browse in
both directions with several rows offscreen. The row containing keyboard
focus, not just a moving table selection, must scroll into view. Try a
long invalid icon path in the last offscreen row: after the error takes
its line, the selected text should be in view and the dialog no wider.
Edit a different row, then correct the path and try Restore Defaults.
Only the relevant change clears the message. Compare the draft icon with
the live command after Cancel.

Compare the visible glyphs and the starts of both captions, not just the
left edges of the label and button widgets. In plugin settings the round
reset arrow sits under the error mark. Use the same heading gap for its
text. Let only its hit padding extend into the margin. Check hover, Tab,
Return and a mirrored layout: the ink stays still, Return activates the
focused command and the primary button keeps its accent.

In Object Inspector, show Previous and Next together only for a table
with more than one page. Keep both in place but disabled while paging,
including when going back to page one. Check zero, one, exactly 100
and 101 results, filtering away the selected table and an unavailable
worker. In a narrow dock keep the slice with the filter, and move the
commands below them. Let the structure filter set the initial sidebar
width. Let the field table scroll before its first column shrinks below
the default section width. Show a structure-filter miss under that filter,
not as an actionable table row. Clear it when results return or the input
changes. Size the input options form for a full address in the current
font, not just its shortest translation. Let the three lower reading
tabs stay text-only. Check that all three labels still fit side by side
in a narrow dock with larger German type and mirrored Arabic text.

Keep the range beside the two page buttons. In `ObjectInspectorView`
use `FlowLayout::addLayout` to move related controls together. The
trailing commands can wrap again between the two hex actions and the
pair that opens or extracts the selection. Use the first expanding item
for the space a row has left. Measure wrapped text at that width. Check
both reading directions with all the actions visible, then hide paging
and widen the window. Keep the existing command icons and status color
across all four palettes and System.

In Pathfinder, Insert adds a waypoint or an exclusion depending on which
list has focus. Label these adjacent buttons with their actions rather
than twice with the same key. Keep the native key in both tooltips and
let the command row wrap in narrow docks and long translations.

Unwind information starts with a compact, selectable status. Only a
valid report shows the explanatory text and source sections. Preserve
an explicitly absent source inside a valid report; it is not the same
as a missing report. Keep Refresh and Close available as appropriate,
and do not collapse an open report on refresh. Give longer sources more
of the available height. Check the first line after loading at a large
font in a second script. Tab and scroll through each read-only panel;
resizing must not send the reader back to the top.

Pair `MenuSelection` with `MenuSelectionText` in menus, submenus and
context menus. In the title bar, distinguish menu hover (`MenuBarSelection`)
from an open menu or command center (`TitleBarPressed`). Keep the opener
legible even when the popup dims its window. Close or cancel it and check
the opener again. Don't light the command center for a shortcut over a pane.
In Harness, the project tree's menus and the add-view menu keep their
destination colors while highlighted. Use navigation blue for chat, list
jade for progress, transform sand for memory, the folder role for paths
and library cyan for a handoff to the workbench. Compare the same action in
the sidebar, not just a palette. Leave repeated controls (back, close,
refresh, copy and disclosure arrows) neutral. A draft, successful copy,
pending decision or destructive action can earn color; keep the glyph or
label meaningful without it. In high contrast the selection owns the
foreground. Disabled items, checkmarks and other menus retain their roles.

In the Harness workspace settings rail, keep each section's row icon color
through hover, press and selection in all four themes. Change the plate and
label instead. In graphite, use three neutral steps for reading paper,
navigation and selection, in that order. Use a brighter selected title and
a modest weight change without resizing the row. Reserve saturated color for
semantic marks. Keep the contrast themes' paired foregrounds. Check the
rendered icon, not only the color assigned to its button. Primary and
disabled controls still own their foreground.

Use `Theme.navigationLine` between Harness panes. It is opaque, mixed
against the reading surface so the same split does not brighten above
a different window background. Keep the one-pixel line separate from the
11 px resize target and its short hover grip. Within one surface use
`Theme.sectionLine` for group and footer rules. Leave toolbar marks, table
rows and focus cues distinct. Check both scales (1× and 2×) in light and
dark, and preserve the theme separator in both high-contrast modes.

Align the selected settings row with the search field on both sides. For
these single-line rows, reserve a scrollbar gutter only on overflow; keep
a stable gutter for wrapping text. Resize through the compact breakpoint
in both directions. Check the German title and archive label at minimum
width and the trailing gutter in Arabic.
See [Fluent's icon families](https://fluent2.microsoft.design/iconography)
and [VS Code's icon roles](https://code.visualstudio.com/api/references/theme-color).

Review the opening command sequence as a group. Give patch edits the same
mint as other edits, pause glyphs cyan, code blue and the change list jade.
Use `IconSet.def` tone overrides so menus, shortcut help and the palette
agree without recoloring the folder or every transform.

The command palette is a searchable list, not a menu. Use `Input` and
`CommandInputActive` for search, not the form `TextField`. Its fill
should be lighter than the window in both standard themes. Keep the results
and footer on one window surface. Inset the rounded rows and let them inherit
`ListSelection` from the view style. Leave the leading inset empty, even
on a result with no icon. Use the whole row, not a stripe beside the icon.
In high contrast keep a solid outline for selection and a dashed one for
hover. Filter to one hit, then none: reserve one row, not the
scroll area's default minimum. Keep the search field anchored and center
the empty state without a blank footer. Prefer the name to the key in a
narrow row, but show both on hover if the key won't fit.
The selected shortcut takes the same `ListSelectionText` as its command.
Check both the initial result and the next row after pressing Down
in the list. For unselected shortcuts
use `QPalette::Text`, as on the Shortcuts page. Keep plain descriptions
secondary. Check the ink against `KeyHint` over the actual row: a sample
can pass on the panel but fail on a key in Light. Measure inside
the key, away from the outline and the command label. Keep disabled
states distinct and recheck at fractional scale.

Quick Start's recent files
use `QuickStartSelection`, the same neutral gray in standard themes.
Use `QuickStartSelectionDetail` for the selected folder and date. Blending
the filename toward the selected background can make the path illegible,
especially in high contrast. Check each `RecentFormats.def` label at 4.5:1
against its actual paper on normal, hovered and selected rows. In high
contrast keep the paper clear and use the selection text on a selected row.
Keep New, Go and Previous in their action colors. A quiet change of fill
indicates what Enter will do, independently of the keyboard focus frame.
Fill the existing shortcut key on that target. Moving over a different
action must neither transfer the key treatment nor add a leading bar.
An empty history takes neither a tab stop nor space for file actions. Do
not display a version label without a version. A live language change
updates key badges and relative dates without rebuilding the recent list.
Keep the heading with its count. On a narrow window let Choose file give up
its caption first. Use the same soft gold open folder (`open`,
`RowIconFolder`) here and in the menu. Reserve the muted rose of `IconError`
for the question mark and Missing text, not the whole row. Keep amber for
project badges. High contrast selection keeps its reversed foreground.
Keep the accessible name and tooltip. Reserve the slot when the file exists.
Restore the caption on widening. Right-click a file for its actions and
Clear history. The heading, empty space and Previous offer only Clear
history, never an action on a selection elsewhere. Test the actual event
on each surface with a missing file selected and a present file in the
list. Escape keeps the selection. Confirmation forgets paths and times,
not files or recent jumps. With no entries, offer no menu. Center the
clock and both wrapped labels as a group, measuring the
actual translation. Compare a short Chinese hint to a long German one.

For combo boxes, use `ComboBoxSelection` in both the view palette and the
selected row. Match the neutral list gray between a menu hover and the
pressed tool above it. Keep the menu's text and high contrast outline. Hover LowIR in
the representation popup, press Down without moving the pointer and check
that only MedIR is highlighted. Mouse tracking already moves the selection;
painting hover separately leaves two rows lit. Escape keeps the original value.

A review on 2026-10-25 measured these in captures of the real window; each
looked unfinished to the user once pointed out.

- Reserve row fill for interaction. Use consistent marks in Functions and
  Names. A library gets a distinct icon and name ink; a thunk gets the blue
  import arrow even when both flags are set. Keep addresses, lengths, segments
  and symbol types in `ChooserMetadata` regardless of kind. Check the
  library between two ordinary rows with selection elsewhere, then hover
  and select it. In high contrast, keep the icons distinct by shape.
- Keep item text still. Horizontal padding in a `::item` rule applies only to
  the items the style sheet paints, the hovered and selected ones, so their
  text moved 2 pixels under the pointer. Item rules pad vertically only, and
  Qt's own text margin insets the text. A rule that makes every state drawable
  (a border or background on `::item`) also stops the base style painting
  `Qt::BackgroundRole` for views which need it.
- Where row and column headings meet, continue the header fill and its
  trailing and bottom rules through the select-all button. In narrow lists
  keep the low digits of plain addresses and hex lengths. For a segmented
  address keep the segment as well. Copy still gets the whole value.
- In a filtered chooser, keep a literal hit visible before adding bidi
  isolates. Use the same text area for elision and the hover test, excluding
  the icon and style margins. Mark matches only on the corresponding page,
  not while the previous rows wait for a new query. Never fetch more pages
  to paint a hit. Check narrow names with identical prefixes, a string
  containing markup, a mixed-direction label and high contrast.
- Draw nothing where two scroll bars meet. Fusion's corner panel left an
  L-shaped outline beside every list with both bars;
  `QAbstractScrollArea::corner` is transparent, so the view shows through as
  it does along the bars.
- Separate neighbors of nearly the same tone. A list's quick filter
  (`chooserFilter`) keeps 4 pixels below the list: the horizontal scroll bar's
  slider (`ScrollbarSlider`) and the field (`TextField`) otherwise merged into one
  gray block. The field's edge lines up with the status line's text below.
- Recolor what a theme change cannot reach. Content that stores colors, such
  as the output log's text formats, keeps each part's level or role and colors
  it again on `Theme::changed`; the dark theme's gray log lines all but
  vanished on the light theme's white.
- Follow the desktop when the person chooses it. The System theme
  (`Theme::Choice::System`) takes `QStyleHints::colorScheme()` and follows
  `colorSchemeChanged`, as Visual Studio Code's
  `window.autoDetectColorScheme` does; an unknown scheme keeps the theme shown,
  and a theme chosen by name ignores the desktop. Paint code reads
  `Theme::mode()`, the palette shown, never the choice.
- Keep the high contrast themes Visual Studio Code's. Dark and Light High
  Contrast take their values from its `hc_black.json` and `hc_light.json`
  and from the `hcDark` and `hcLight` defaults of its color registry
  (`registerColor` calls in `workbench.desktop.main.js`, whose defaults refer
  to other colors and transform them). A registry color is `#RRGGBBAA`; Qt
  reads eight digits as `#AARRGGBB`, so convert before writing a `.def` entry.
- Where a high contrast theme outlines what the others fill (a hovered button
  or tool button, a menu or menu bar selection, a list selection, the current
  line, the word under the cursor), give it a border token that is
  transparent in Dark+ and Light+, and have the face or view always paint it;
  a fill or text color it changes gets its own token that repeats the old
  value in Dark+ and Light+ (`ListSelection`, `MenuSelectionText`,
  `ToolButtonChecked`). No `if (highContrast)` in paint code, and the normal
  themes paint as before. Rules that only the high contrast themes need live
  in `theme-high-contrast.qss`, appended to the style sheet in those themes;
  an item that can take an outline keeps a transparent one at rest, and a
  tree row's cells give up the sides they share (`:first`, `:middle`,
  `:last`) so the row takes one outline. A selection that fills with the text
  color needs its own text color (`ListingSelectionText`), and a highlight
  behind syntax colors (`paintHighlight`) outlines rather than fills.
- The System theme switches to the high contrast theme of the desktop's
  brightness when Windows runs a High Contrast theme or macOS has Increase
  Contrast on (`platform::desktopContrast()`), as Visual Studio Code's
  `window.autoDetectHighContrast` does. Qt reports an unknown color scheme and
  a theme change when Windows' High Contrast turns on; on Linux a person
  chooses a high contrast theme by name.
- `AppearanceTests::highContrastThemesReadClearly` holds the high contrast
  themes to WCAG's contrast: text at 7:1, secondary text and syntax at 4.5:1,
  lines and outlines at 3:1, translucent colors composited over their surface.
- Scroll sideways rather than cut content off. A view that paints rows of a
  fixed width, as the hex view does, scrolls horizontally when its pane is
  narrower than a row, keeps the byte the keys reach in view, and maps clicks
  through the offset. In both byte and text columns check one position,
  a range and its moving end. Use contrast between fills before adding a
  frame. Where high contrast or patched cells share a fill, mark just the
  moving end of the range. Keep zero and missing byte labels at least
  4.5:1 against the page. Emphasize the current row address instead of
  tinting another full line.
- In a narrow listing keep the location selectable and literal. Elide
  the painted line, not the underlying address and symbol. Show the full
  value on hover only when clipped. Test angle brackets, copy and a
  return to full width.
- Give Qt's own dialogs the room the workbench's dialogs have. The file dialog
  opens at 860 by 540 with its size, type and date columns fitted to the folder
  shown and the name taking the rest; Qt measures those columns from "128.88
  GB" and "mp3Folder" and elides "10.02 MiB" and "Windows or EFI program". The
  font dialog opens at 600 by 460, where its lists show more than three rows.
  `WorkbenchStyle` applies both as the dialogs show. In the workbench file
  picker, fit the six tools beside the path together (14 px glyphs, adjacent
  28 px targets). Keep the places pane user-resizable. Check the navigation
  and view buttons after changing Qt: the row is owned by Qt.
- In both file pickers, the shape identifies a standard place. Home uses
  `RowIconNavigation`, Desktop and Downloads `RowIconLibrary`, Documents
  `RowIconList`. Use the system paths, not names: a project's own Downloads
  is an ordinary folder. Keep the quieter wheat for actual folders. In
  `lookInCombo` give the closed field to the path; restore the 16 px icons
  on the popup view, not by changing items in Qt's shared model. Verify
  both surfaces. The file name is a direct prompt, not a recessed editor;
  keep the high-contrast focus cue.
- Return in a dialog presses its default button on every platform, also from
  a check box, a radio button, or a combo box that takes no typing
  (`DialogReturnKey`). Qt's GNOME theme otherwise makes Return toggle the box
  or reopen the list, unlike Windows and macOS.

The user kept two choices that a review may question: the load dialog centers
OK and Cancel as IDA does, and the Functions list keeps its horizontal scroll
bar for the columns beyond its pane.

## Control states

A review on 2026-11-09 rendered every common control at rest, under the
pointer, pressed, with keyboard focus, checked and disabled, in both themes.
Each state must read differently from the others, and from both themes at
once: the user called the disabled buttons "lifeless", and found a disabled
combo box that looked enabled. Take each value from a primary source, as the
rules below do, not from taste.

- Let only the main action carry a solid fill at rest. In Plugin manager,
  keep **Import plugin…** in the accent. Pair the other commands with themed
  icons and keep their translated verbs. Use `styleCommandButton` from
  `WorkbenchStyle.h` for a flat push button with a themed icon. Keep the
  button's role, focus policy and menu. In a button box, style individual
  actions such as **Next page**, not the whole footer. If **Close** is
  the main action, keep its solid fill. In Instruction inspector, **Copy**
  and **Copy JSON** are flat commands with a copy icon and translated text.
  The same applies to **Copy** in IR reference and **Refresh** in Unwind
  information. Keep the role and Return behavior of Close. Flat commands
  with captions use a 14 px row glyph. Regular captioned buttons use
  16 px (`PM_ButtonIconSize`). Keep custom artwork at its own size.
  Compare Reset and the plugin manager with Copy. For Copy in a dialog
  button box use the translated verb and a soft borderless fill at rest.
  Keep the stronger edge in high contrast. Check both disabled and
  available states next to Close.
- Give a secondary button its icon and flat style **before** inserting
  it into a `QDialogButtonBox`. The box can measure a text button with
  regular padding, then lose ten pixels on the first theme change. Check
  x87 Reload and model report export both on first show and after a
  System switch. Test Return on Close and keypad Enter on Export: they
  must activate the focused command once, not the default job.
- Reserve selected-row gray for rows. Give the control its role before
  picking a color. In a form the editable combo and spin box take the
  typing surface once, on the outer control. Mark keyboard entry along the
  bottom, without changing the fill. A toolbar's frameless selector is not a
  form field. Check the same controls in the following states:

  | Palette | Typing vs choosing | Main action |
  | --- | --- | --- |
  | Dark+ | Typing on raised graphite, choices between the window and typing tones | Lift on hover, deepen on press |
  | Light+ | White paper for typing, a fine neutral tint for choices | Deepen on hover and again on press |
  | High contrast, dark and light | Black or white canvas; keep the arrow, distinct outlines and a visible focus edge | On black, a white primary outline stands apart from cyan secondary outlines. Change the outline on hover, the face on press. Keep 7:1 for the primary label |
  | System | Reuse the resolved palette, never a fifth set of colors | Switch schemes and contrast while the same form is open |

  Check a real secondary action, not a swatch: ordinary themes need quiet
  neutral feedback distinct from selection, high contrast needs a visible
  target even at rest. Changing a choice must not recolor the Output
  command line, progress track or selected list row.
- In Harness `ChoiceField`, size the closed caption for its chevron but
  size the list for the widest label, two row insets, check, gap, scroll
  track and outer padding. Let it extend beside the trigger, within the
  window, before wrapping. Do not force all choices onto one truncated line.
  Check both Chinese approval choices at 1× and 2×, a long translation,
  Arabic alignment, and keyboard navigation through a long list.
- For a single-file path, reuse `FilePathEdit` as in Binary comparison.
  Like the [JetBrains built-in button](https://plugins.jetbrains.com/docs/intellij/built-in-button.html),
  Browse uses the trailing edge, not another column of repeated buttons.
  Supply a translated purpose; in a table identify the command in each
  button's accessible name. The dialog still owns file type, starting
  directory and cancellation. For Python and for both model inputs,
  keep the file glyph in the field and **Folder…** beside it. Identify
  the target of each repeated picker to assistive technology.
- Verify Tab from the editor, Return and keypad Enter on the icon, and
  Return in the editor separately. Try a long path at minimum width and
  reverse the layout: neither text nor caret may run under the icon.
  A disabled path disables its picker. In a tools window do not let Qt
  transfer the default to the next button when removing Browse.
- Hide an empty result picker, not the inputs that produce the results.
  Check the Lua, Python and JVM windows before the first result, after a
  result arrives and when the input changes. Keep diagnostics visible.
- In Python and Lua, show Copy source and Export source as one group with
  the function or prototype picker. Export report belongs to the whole
  result, even without a source row. Show the Python native command only
  for a native component. Use flat `styleCommandButton` commands, not a
  second primary action. Tab from Copy to Export source must not change
  the default. Keep the high contrast outlines and the themed icons.
  Change selection within one report: text → metadata → original bytes
  → text. Only text can be copied; bytes can still be saved. Check the
  same open window when System changes theme and after clearing the path.
- In Inspect JVM classes and JARs, keep Copy view and Export view
  together. Switch from an inventory with Evidence to an empty tab and
  back. Only the pair disables: Export report is independent of the tab.
  Clear the path: neither the footer nor empty class selectors remain.
- In Model Security Scan, keep Previous and Next in reading order in a
  separate group from the button box. Leave Close in its native role
  with Export report. Check a single page, the last page and a cancelled
  page request. After cancellation Previous can be the only way back.
  Do not let reading a missing JSON key create a report: use
  `QJsonObject::value()` on a mutable report, not `operator[]`.
- Use an unfilled secondary button on the actual surface, as in
  [VS Code Dark Modern](https://github.com/microsoft/vscode/blob/main/extensions/theme-defaults/themes/dark_modern.json).
  Do not tint either its label or the hover fill with the primary color.
  Check at least 4.5:1 label contrast at rest, hovered and pressed.
- Check the commands that appear only after a comparison completes, in the
  version graph's inner tabs and on a second Object Inspector page. Let the
  icon use horizontal padding in dense rows, not the height of the target.
  Keep the comparison groups together, the page count readable and the
  release grid's full-width hit areas. Mirror Previous and Next in RTL.
  At small fonts an icon can set the height of the whole row. Give paired
  actions the same icon metrics, as in the region inspector, and verify
  the gutter to the next pane without changing its spacing.
- `pushButtonFace` in `WorkbenchStyle.cpp` paints the feedback. Keep a flat
  command transparent at rest and when disabled. High contrast retains the
  target outline and uses `ButtonHoverBorder` under the pointer. Use
  `QPushButton[flat="true"]` in `theme.qss` for padding: a state selector
  can change the size hint of unrelated buttons. Check a standalone button
  and a command side by side, not just the row in isolation.
- A standalone button or field that cannot act keeps a faint plate under a
  dimmed label (`ControlDisabled`, `ControlDisabledBorder`, `DisabledText`): the
  button gray at 40%, as Visual Studio Code's `.monaco-button.disabled` fades
  the whole button, with no edge in the dark theme and a 4% edge in the light
  one, whose plate alone lies within a twentieth of the window. The plate
  must be there, and nothing of the control may stand out from its surface by
  more than a quarter: Windows 11 composites to 1.14:1 for the plate and
  1.23:1 for the edge (`ControlFillColorDisabled` inside
  `ControlStrokeColorDefault`, over `#202020`), and Visual Studio Code's
  secondary button at 40% to 1.04:1 and 1.19:1 in Dark+, or to an edge of
  1.13:1 alone in Dark Modern, whose enabled button is an outline too. Two
  earlier looks failed with the user. A full
  `Button` fill behind gray text turned Binary comparison, whose actions wait
  for input, into a wall of dead gray blocks ("lifeless"). An outline alone
  in the full `Border` color was as loud as an enabled button's fill (1.39:1
  beside 1.40:1) around nothing, and the same dialog became a wall of empty
  frames ("a bit ugly"); the note here that it matched Windows 11 was wrong
  for the dark theme, where WinUI keeps its plate. Check boxes and radio
  buttons keep `DisabledBorder`: a small box needs its outline. Combo box and
  spin box chevrons dim with the field (`chevron_*_disabled-<mode>.svg`), and
  a disabled partly checked box matches a disabled checked one.
- Give every control the style sheet colors a `:disabled` rule. An explicit
  `color` or `background` hides the palette's disabled colors, so a disabled
  combo box, such as Binary comparison's SSA representation, looked exactly
  like an enabled one, and labels, group titles, tool buttons, tabs and lists
  kept full-strength text.
- A primary button that cannot act keeps a faint accent, so a dialog's
  default action stays recognizable. The dark theme draws the button at 40%,
  as Visual Studio Code's `.monaco-button.disabled` does
  (`ButtonPrimaryDisabled`, `ButtonPrimaryDisabledText`); in the light theme
  white at 40% vanished into the pale fill (1.3:1), so there the fill is the
  accent at 18% and the label the window text at 55% (2.7:1). The full accent
  behind gray text read as an enabled button that had broken.
- A checked tool button that cannot act keeps that plate in place of its
  fill; a toggle whose glyph shows its state keeps neither.
- A tool button that is on, pressed or holding its menu open fills with a
  neutral gray a step beyond the hover gray (`ToolButtonChecked`: `#45494E`
  under white in Dark+, 1.69:1 on the window beside the hover gray's 1.39:1,
  label 9.1:1; `#D4D4D4` under `#3B3B3B` in Light+, 1.34:1 beside 1.18:1,
  label 7.6:1). On 2026-12-02 the user found the selection blue it had
  (`#04395E`, `#0060C0`, under white) too ugly behind the pseudocode window's
  Fast toggle and under the open Optimization menu, and asked for the best.
  Candidates rendered in the window in both themes: the hover gray matched
  the old selector's fill, so an active Fast read as a second drop-down; a 20%
  accent tint was still blue; `#C8C8C8` in Light+ looked dull. The high
  contrast themes keep Visual Studio Code's `actionBar.toggledBackground`.
  `AppearanceTests::aToolButtonThatIsOnTakesAQuietGray` holds the rule.
- Click a compact folder button, move the pointer away, then Tab to it.
  A mouse click leaves no focus frame. Keyboard focus alone draws a thin
  `QuietFocus` ring on the visible face, including when checked. Keep the
  high-contrast focus colors and the full click target. Do not remove focus
  or change the Tab order to hide a border.
- Do not show commands that cannot apply yet as a block of disabled buttons.
  Hide by mode, disable by selection, as the Windows guidelines put it:
  Binary comparison starts with the two paths, formats, Settings, Compare
  and Reopen. Center the form without changing the saved window geometry.
  Expose cancellation while it can act or is pending. The inventory,
  detail panes, result tools and pair commands appear with a revision, not
  when a path is typed. A failed first load leaves the form; a cancelled
  retry must keep the earlier result. Once visible, commands on a pair
  disable in place. Group a row of commands by what they act on, with
  a wider gap between groups than within one, at their natural widths in a
  `FlowLayout` that wraps a group whole; a grid stretched them to its columns
  and scattered them. For a result footer, give the last item
  `Qt::AlignTrailing` in the flow. It can take a line of its own without
  breaking up the pair at the leading edge. Check the full labels at
  narrow widths in German and the mirrored edges in Arabic. A flow's
  minimum height is one row. For a short, resizable dialog, check
  `totalMinimumHeightForWidth()` with the frame and both rows present:
  the input above can shrink even when the footer itself looks correct.
  Python, Lua, JVM and Model Security Scan share this sizing rule in
  `ReportDialog`. Use its `commandPair` for two buttons that must wrap
  together without taking the default from the main action. With every
  group hidden, the flow's minimum must be zero plus its margins; a
  default-constructed `QSize` starts at (-1, -1).
- Give a window at most one default action, and only while it is the next
  step. Qt makes a dialog's first push button its default and then each
  button the keyboard reaches, so Binary comparison drew Browse in the accent
  and Return in its filter pressed it. Turn `autoDefault` off for a tool
  window's buttons, as Lineage does, and set the default yourself: Compare
  until a comparison exists and none after, when Return in the filter would
  start another (Compare keeps the accent all the same; see Auditing every
  window). Such a window must then answer Return itself. `QDialog`
  presses the first default button among all its descendants, those of an
  open child window included, and a button without `autoDefault` passes the
  key up to it. Binary comparison presses the button that holds focus,
  compares from an input field only where the inputs differ from the
  comparison shown, and otherwise swallows the key. A window with no
  default at all calls `leaveWithoutDefaultButton()`, which does the same
  for it ("Auditing every window" lists the windows that needed it).
- A spin box's arrow dims where its range ends. Qt marks that arrow `:off`,
  from `stepEnabled`, not `:disabled`.
- Hover reveals a secondary button's face (`ButtonHover`); pressing it
  or keeping it checked changes the tone (`ButtonPressed`). A disabled
  control never reacts to the pointer. In a render test, send a mouse move
  over the button as well as setting `WA_UnderMouse`; see
  `AppearanceTests::secondaryButtonsRestOnTheWindow`.
- Use `Focus` around buttons. For short form fields, frameless selectors
  and `readPanel` use a single `FieldFocus` bottom edge on Tab, Backtab
  and shortcut entry. In ordinary themes a click inside the focused
  field or viewport clears the rule; arrows, Home, End and paging bring
  it back. Hover alone must not change the input mode. Check the bottom
  edge at 1× and fractional scales, with at least 3:1 against the input.
  Keep the full focus outline in high contrast. Search fields use their
  lens as a cue. See the command palette and Output below for their
  quieter focus cues.
  `WorkbenchStyle` draws `PE_FrameFocusRect` as that frame: a
  button's face, a check box's or radio button's box with its label, a tab,
  a dock's tab. A push button keeps a line of the surface it stands on between
  the frame and its face, as Visual Studio Code sets its focus border off a
  button, so the frame shows on the primary accent too. That line takes the
  color of the nearest ancestor that paints an opaque background (a style
  sheet's `background` reaches that widget's palette), not the window's: on a
  `Base` panel a window-colored line read as a second, wrong outline.
  Fusion's rectangle tinted a box behind the label, which read as selected
  text in the light theme and vanished in the dark one. Focus the pointer
  gives draws none, as in Fusion (`State_KeyboardFocusChange`). Qt paints a
  tool button whose style sheet gives it a border without calling
  `PE_FrameFocusRect` (`CC_ToolButton` in `qstylesheetstyle.cpp`); a tool
  button takes its frame from `QToolButton:focus` instead. For a file
  picker's child button use `Qt::StrongFocus`: Cocoa may skip a
  `Qt::TabFocus`-only child. Quick start's rows draw their own frame.
- Size a dialog's buttons as a row of equals: at least 75 pixels, the
  standard Windows command button (Fluent 2's buttons start at 64 and 96).
  `QDialogButtonBox QPushButton { min-width: 45px; }` is that width less the
  padding and border. OK was 48 pixels beside a 68 pixel Cancel.
- Start every column a person can resize at least as wide as its heading,
  and end a heading that later runs out of room in an ellipsis. Qt's header
  defaults to `Qt::ElideNone`, so a centered heading lost both ends ("imary
  addre"). `WorkbenchStyle` sets `Qt::ElideRight` on every header and gives
  each horizontal one a `HeadingFitter`, which widens an interactive column
  to its `sectionSizeHint` when the header first shows, when its columns or
  headings change and when the language changes; a person can still narrow
  it. Starting widths written for English cut "Architectural state" in x87
  support and "Analyst disposition" in Offline package review, and a live
  switch to Japanese cut the Functions list's "Segment".
- A button that opens a list shows the chevron a combo box draws, inside its
  own padding (`QPushButton::menu-indicator`), not Fusion's corner triangle,
  which Edit function's Color and Binary comparison's Regions showed.
- Dim a menu item's shortcut and submenu chevron to 80% until the item is
  highlighted, as Visual Studio Code's `menu.ts` dims a keybinding; a disabled
  item's shortcut is already `DisabledText`. A menu the style sheet paints
  draws label and shortcut with one pen (`CE_MenuItem` in
  `qstylesheetstyle.cpp`), so `WorkbenchStyle` paints the items: the `QMenu`
  rule carries `-qt-style-features: background-color`, which lets the base
  style paint over the style sheet's background, and keeps no `QMenu::item`,
  `::icon`, `::indicator` or `::right-arrow` rule, any of which hands the items
  back to the style sheet. The 24-pixel trailing space holds the 16-pixel
  check. A checkable submenu leaves another 10 pixels for its chevron.
  Right to left, the chevron points left;
  the style sheet had fallen back to Fusion's triangle there.

## Judging a look

The user judges NeverD's windows by comfort and names a defect by how it
feels, not by its cause. Each complaint below was traced to a number or a
count; start from these before reaching for taste.

| Complaint | What the window showed | Cause, measured | What settled it |
| --- | --- | --- | --- |
| Lifeless (2026-11-09) | Disabled buttons as full gray blocks | The enabled fill (1.40:1 on the dark window) kept behind a gray label | The fill must fade with the label |
| Unattractive (2026-11-12) | Disabled buttons as hollow outlines | An outline of 1.39:1 around nothing, as loud as an enabled fill; seventeen at once | A faint plate (1.14:1), and commands that cannot apply yet stay away |
| Too far left (2026-11-12) | A pane flush against the combo box beside it | A 6-pixel splitter handle painted whole in the fields' gray | A hairline in a 13-pixel gutter, first rows on one line |
| Jarring (2026-12-02) | Cancel and Retry as flat text beside a rose stop or arrows glyph in every list's status line | The only colored mark in a quiet gray line, on a command with no face; the earlier face had looked fine | The original face, text only, trimmed to the line's height and 6 from its end |
| Ugly colors, no room to breathe (2026-12-02) | Computed strings' Continue and Conditions… face to face, the scan's report against them | The row's layout, nested in the view's stack, inherited its spacing of 0 and had no margins: the faint plate (`#2D2E31`) met the button gray (`#3A3D41`), and both met the tabs and the headings. The loudest button, Conditions…, could not act with nothing chosen, while the scan, the view's purpose, was a faint gray | A row of its own, 6 on every side and 12 between groups: the scan first in the accent, its report beside it as a status line, Conditions… at the end, faint until a row is chosen |

How loud a button that cannot act is, as the contrast of each part against
what lies behind it, composited over each system's own surface (fetched
2026-11-12; `-` is not drawn):

| Dark theme | Plate | Edge | Label |
| --- | --- | --- | --- |
| Windows 11 (WinUI 3) | 1.14 | 1.23 | 3.25 |
| Visual Studio Code, default secondary at 40% | 1.04 | 1.19 | 2.65 |
| Visual Studio Code Dark Modern, secondary at 40% | - | 1.13 | 2.82 |
| Fluent 2 web (a plate darker than the surface) | 1.27 | 1.45 | 2.76 |
| NeverD until 2026-11-12 | - | 1.39 | 3.00 |
| NeverD standalone, disabled | 1.14 | - | 2.64 |
| Former filled button, for scale | 1.40 | 1.39 | 6.80 |

| Light theme | Plate | Edge | Label |
| --- | --- | --- | --- |
| Windows 11 (WinUI 3) | 1.02 | 1.11 | 2.49 |
| Visual Studio Code Light Modern, secondary at 40% | 1.07 | 1.19 | 1.99 |
| Fluent 2 web | 1.14 | 1.32 | 1.65 |
| NeverD until 2026-11-12 | - | 1.14 | 2.36 |
| NeverD standalone, disabled | 1.05 | 1.11 | 2.25 |
| Former filled button, for scale | 1.11 | 1.14 | 9.06 |

- Trace a verdict to its cause before changing a color. Measure the parts of
  what the user points at, and count how many of it the window shows. The
  hollow buttons were a token defect (the outline's strength) and a
  structure defect (seventeen commands waiting) at once, and the earlier
  token-only fix had only traded one verdict for the next.
- Offer the choice as renders of the real window, switched in place: the
  window as it is, the token change alone, and the token change with the
  structure change. The user left the choice to comfort; the regrouped
  window was taken because it opened quietest while its buttons still looked
  like buttons.
- Text alone on the window read as a label. Keep a hairline around a
  text-only command. Where the row now has icons, as in Binary comparison,
  use the flat treatment in “Control states” instead of a row of boxes.
- Let the accent say what the window is for. In Binary comparison it sits on
  Compare, faintly while Compare cannot act yet. Until a comparison exists
  Compare is also the default and Return starts it; afterwards it gives up
  the key, so Return in the filter starts nothing, and keeps the accent. For
  some hours it lost the accent too once a comparison showed; the user's
  rule that every window keeps one (Auditing every window, below) put it
  back.
- Look along every seam. Two shapes of one gray that meet read as one shape:
  the splitter's band and the combo box beside it were both `#3C3C3C`. Leave
  a layout's spacing between a control and any dividing line, and put the
  first rows of two panes on one line so the rows below start level.
- Render at the desktop's own font size. The user's GNOME desktop gives the
  interface about 11 points where Qt's offscreen platform gives 9: the same
  Cancel button is 77 by 31 pixels on their screen and 68 by 27 offscreen,
  and a row that fits offscreen wraps for them. Set the application font's
  point size in the throwaway driver; `QT_FONT_DPI` scales everything, not
  the font.

## Auditing every window

On 2026-11-12, after the rounds on Binary comparison, the user asked for the
rest: look at every other window, one by one, and fix what does not look
right. `SKILL.md` section 1.8 holds the method. This is what it found in
NeverD, where each rule now lives, and what was left alone.

### How the windows were captured

- The interface font is the bundled Noto Sans at the size of the desktop's
  system font (`Theme::apply` reads `QFontDatabase::systemFont`); the
  desktop's own family never shows. The user's desktop reports 11 points, the
  offscreen platform 9, and the code font is the user's saved choice. A
  capture at the offscreen size is roomier than what the user sees, and a
  font set after startup leaves the main window's lists at the old size.
- A throwaway probe took the place of `tests/WidgetsProbe.cpp` at link time
  (no tracked file changes) in a copy of the delivered bundle, so the real
  worker analysed a real program. It opened the main window, every dock,
  every code view, every menu and context menu and each command's window;
  walked each window's tabs; pressed each button that ends in an ellipsis
  and each dock's insert and edit buttons to reach the windows behind them;
  ran a comparison to reach its review windows; repeated the commands from a
  pseudocode line that calls; and built the load questions from the facts
  their tests use. 187 captures a theme, each with its widget tree.
- The executable defined `QFontDatabase::systemFont` itself to report the
  desktop's size, so every widget was built at it. With the caret steady and
  input paths fixed, two runs of an untouched build differed only in the
  status bar's text, Quick start's time and the Windows menu.
- Not reached: Stack variables (the sample has no function with an exact
  stack access; it shares its builder with Change stack pointer), the list
  of a local's occurrences, and what only a plugin or a second instance
  shows.

### What it found, and where the rule lives

A default nobody chose, in fourteen windows. Qt had made each one's first
push button the default; a fifteenth pressed a child window's:

| Window | Default by Qt's choice | What Return did |
|---|---|---|
| MCP connections | Enable sharing | From the server path, shared the session |
| Plugin manager | Import plugin… | From the filter, opened the import chooser |
| Shortcuts | Close | From the filter, closed the list |
| x87 support | Reload | From the filter, fetched the inventory again |
| Unwind information | Refresh | Fetched the report again |
| Offline package review | Preview file… | From the finding filter, opened a file chooser |
| Change stack pointer, Stack variables, Set call type | Reset | From the offset field, discarded the corrections |
| Change review, Analyst review, Validate scalar returns | Refresh review, Refresh history, Check again | From a row, ran the review again |
| Call paths, Region hypotheses | Trace, Inspect primary function | Took the key from the lists |
| Version comparison graph | None of its own | Pressed the default of a list it had opened |

- A window of tools calls `leaveWithoutDefaultButton()` (`DialogReturnKey.h`):
  none of its push buttons takes the default as it shows or as the focus
  moves, Return presses the button that holds the focus and otherwise stays
  with the control it was typed in, and the dialog swallows what is left.
  A field that should act on Return connects its own `returnPressed`, as the
  server row of MCP connections connects.
- A dialog that states one correction builds its buttons with
  `correctionButtons()` in `MainWindow.cpp`: Apply takes the accept role, so
  it follows Cancel and takes Return while it can act; Reset never takes the
  key. In `QDialogButtonBox`'s GNOME layout a button of the Apply role stands
  before Cancel. Removing the standard button and adding it again with the
  accept role keeps its translated text.

The accent stays. The first round of this audit took the default from
those windows and, with it, their only colored button: the plugin manager
showed "Import plugin…" in the gray of every other command. The same day the
user asked that no window be left in a single color, proposed the accent for
the import, and asked which design was better. Every other dialog of the
application has exactly one accent button, About's OK included, and the
plugin manager's own line of help names the import. So:

- `showAsMainAction(button)` (`DialogReturnKey.h`) sets the `mainAction`
  property, which `pushButtonFace` in `WorkbenchStyle.cpp` and the
  `QPushButton[mainAction="true"]` rules of `theme.qss` draw exactly as a
  default button, enabled and faint. The button is not the default, so
  Return presses it from no other control and no parent window can.
  `AppearanceTests::aMainActionWearsTheAccentOfADefault` compares the two
  to the pixel in the four themes. The dark high contrast theme outlines a
  default and a plain button alike, as Visual Studio Code's does.
- Which button, and the evidence for it:

| Window | Main action | Why this one |
|---|---|---|
| Plugin manager | Import plugin… | Its line of help asks for it |
| Version comparison graph | Add comparisons… | Its line of help asks for it |
| MCP connections | Connect | Return in the server row runs it |
| Call paths | Trace | Return in the address runs it |
| Validate scalar returns | Check again | The window's one command |
| Analyst review | Append assessment; Save comparison… while the selected record's page hides the form | The form's accept, faint until the draft is complete; the window's own line of help asks for the save |
| Choose counterpart | Pair functions | The chooser's accept; faint until a row is chosen |
| x87 support, Unwind information, Shortcuts | Close | They only show things, as About does under its OK |
| Binary comparison | Compare | The window's own action; default until a comparison exists, the accent throughout |
| Change review | Inspect function | What is done with the chosen change, as OK with a chooser's row |
| Region hypotheses | Inspect primary function | What is done with the chosen hypothesis |
| Dependency evidence | Trace inputs | Its line of help asks for it ("then trace its inputs or uses"); faint until an operation is chosen |
| Offline package review | Preview file… | The step every review starts with |

- In **Choose counterpart**, use arrows and Page Up/Down in the filter
  without taking the caret. Return can finish a pending search, not
  discard a reviewed row or pair by accident. Clear the old selection
  hint when no results remain. Leave room for a candidate and its neighbor
  below wrapped text. Translate known reasons by step and full message;
  preserve unfamiliar details, including punctuation.
- Five of these were first left without an accent, four of them shown to the
  user as renders of candidates to choose from. The same evening the user
  answered that every window keeps at least one accent button, on its key
  action. Choosing it is the designer's work, not a question to hand back.
- The capture probe writes `main` beside `default` in each window's widget
  tree; the query is "every window with push buttons has exactly one button
  that is either". What stands outside it: the main window, whose panes are
  not windows.
- Kept as chosen: Compile to new binary in Rewrite function, Copy in Export
  data, Next in Find in view, Trace's own Return in the address of Call
  paths, and the accept buttons of questions.
- Offline package review uses the same `leaveWithoutDefaultButton`,
  `showAsMainAction`, `styleCommandButton` and `makeFilterEdit` as other
  tools. Build the dialog in `neverd_gui_app`; keep the model, journal and
  session in `neverd_gui_web`. Do not link that library back to the app or
  copy its palette into the dialog. **Preview file…** owns the accent,
  not Return in the filter.

One thing drawn two ways:

- Column headings. `QTableView` centers its headings and, through
  `highlightSections`, draws them bold while a cell of their column is
  selected; `QTreeView` keeps them left and plain. x87 support's headings
  turned bold with its first row, and Binary comparison, the version graph
  and Offline package review stood centered headings beside lists that
  start theirs at the left. `WorkbenchStyle::polish` now gives every
  horizontal header the left alignment and no highlighting. A model that
  returns an alignment for a heading still decides it.
  A sortable heading can still respond to hover and press. Keep that wash
  distinct from the sorted column's arrow and ink; use a high-contrast
  edge where the two surfaces share a fill. A fixed heading stays still.
  Check `WA_Hover` on `QHeaderView` itself, not just the viewport.
  Keep the 10 px sort chevron 4 px inside its own heading. Reserve the
  matching room at the end of the title, also in RTL. Inspect both a
  right-aligned number column and the divider against a hovered neighbor.
- The interface font. Offline package review set at least 12 points;
  `docs/gui.md` states that every window takes the desktop's size.
- Panes of controls. MCP connections ("History" and "Result" read as two
  tabs), the version comparison graph (its pages' tabs stood on the line)
  and Dependency evidence (the operations' title against the side's list)
  take `kPaneGutter`, the measure Binary comparison's gutter became, and put
  their first rows level. In MCP connections, keep empty hints outside
  selectable response text. Show only the commands for the current tab.
  Correct an invalid argument array and switch transports without leaving
  an old error behind. Check a long tool name in both the selection and
  the open schema; the latter must not follow a later selection. Keep
  tool drafts across language changes, but not an actionable selection
  from a disconnected server. Restore resource rows without another read.
  Disconnect during initialization, then reconnect as soon as the button
  allows it. A cleared catalog does not mean the stdio process has exited.
  Press Return with a valid endpoint, not just malformed arguments: a
  disabled field can pass its key on to a newly focused Disconnect.

Commands and forms:

- A command at the foot of a list spans the list. A lone `QPushButton` added
  to a vertical layout takes the layout's width: "Trace selected function"
  was 835 pixels wide, "Assess selected evidence" 1058, and the version
  graph's four release commands filled two columns. The audit cut them down
  to their labels; reading the before and after, the user found the panes
  empty around the narrowed buttons and preferred the earlier design. They
  are back at the width of their panes, in the version graph and in Offline
  package review alike, and `LineageTests` holds the version graph's.
- A `FlowLayout` inside a tab page reports one row as its minimum height, so
  at the window's minimum size a second row falls below the window in German
  and Russian. The release commands stay in a grid.
- Check a window's own layout tests before removing a margin. The version
  graph's snapshot pane had a 6-pixel margin on both sides, which set its
  list in from the commands above; the margin was there because Qt places
  the first pane of a right-to-left splitter one pixel beyond the splitter's
  edge, which cuts a control at the pane's. One pixel of the splitter's own
  right margin now does that, and `LineageTests::localizedWorkspace` holds
  it in Arabic at 760 pixels.
- In Make array, Make alignment and Enum operand, use a role glyph beside
  the selectable monospace address. Keep the address left-to-right even
  when the form mirrors. Use `QFormLayout` buddies, wrap long rows and keep
  explanations outside the labels. Tab follows the visible rows.
  Make array pairs the requested byte count with the address, using wide
  arithmetic and locale formatting. Wrap the caption and the number as
  one group below the address when necessary. Account for the extra
  height: neither the address nor the spin boxes should lose characters.
  Explain the existing size limit when exceeded and restore the hint and
  OK together when the size fits. Test both inputs, the limit, a larger
  product and a narrow translated form.
- Use a single `QFormLayout` with headings spanning both columns in
  Edit function and General options. Change a lower caption after opening
  the dialog: its field and the name above should still line up. Measure
  a full address in the polished field's code font, with its own insets,
  not the dialog's average character width. At minimum width the segment
  prefix and the last digit must both be visible. Repeat in a mirrored window.
- Give the vertical scrollbar its space in the outer trailing margin of
  General, not in the form. At a fixed width compare both edges of the
  sample before and after overflow, including in a mirrored window.
- Edit function keeps the same columns for editable names and read-only
  facts. A frameless read-only `QLineEdit` shows a known address or size
  on the form surface, selectable and copyable; focus and high contrast
  retain an outline. Use a disabled dash placeholder with the reason for
  an unknown size, not an empty input or a fabricated zero. Put editable
  flags together before unsupported ones. Check a custom swatch that
  matches the form itself; edge contrast must not change the stored hue.
  Disable Default until there is a color to clear.
- Add analysis section: submit one bad value at a time. Check focus, the
  accessible reason and the field's label, then edit a different field.
  Clear the old reason on a relevant change, not on the next keystroke
  anywhere. Untick Define function and check its label and draft. Try a
  real overlap too; an engine rejection isn't a missing field.
- Place the feedback glyph on the first line with `setStatusMessage`.
  Follow a two-line error with a short one without shrinking the dialog.
  Check Arabic as well: the font used to draw the actual letters can be
  taller than the interface font's default metrics.
- `QFormLayout` centers a label on the first lines of a tall field. String
  literals held every encoding's box in one field, and "Encodings:" stood 7
  pixels below "ASCII". Make each box a row.
- A `QGroupBox` keeps the title's room above its frame, 8 pixels, also
  without a title; Edit function's box of flags started that far below the
  first field. It sets the `untitled` property, which `theme.qss` reads. A
  style sheet cannot select `[title=""]`: it treats an empty string property
  as absent.
- A checkable group that shows its fields only while checked is flat, which
  `WorkbenchStyle` draws as the rule beside the title and no sides.
- A label that does not wrap is cut at the dialog's edge once the desktop's
  font makes it longer than the dialog ("…after default p" in Set call
  type); a test at the offscreen font cannot see that, so assert that the
  long line wraps.
- A list column starts as wide as its format (`ChooserFormats.def`), and the
  last column takes what room is left. Cross references gave the type of a
  reference, one letter, the 24 digits of `Text`, and the address after it
  ended in an ellipsis; the type takes `Letter`, 3 digits.
- In **Functions**, fill the spare width with the name until the user
  drags its divider. Keep the first section interactive: Qt's Stretch
  mode removes its resize grip. Drag left and right, sort, narrow the
  dock to the name alone and widen it again. The chosen width should
  return without changing the adjacent column's width. Open the focus
  sidebar after its rows have loaded while hidden. Fitting a heading at
  that point is not a manual resize: the first reveal must still use
  the full viewport, without a trailing gap or a horizontal scrollbar.
- In **Strings**, **String references** and **Computed strings**, the last
  column is the reason to open the list. Fit the other columns around the
  literal, as Functions does around its name. A stretched last section
  alone can put the whole string beyond a split pane's edge. Keep the sort
  column first in priority, then the address; keep Evidence ahead of the
  other context for computed text. When the address goes, let the icon
  move to the text. Show hidden fields on hover as escaped plain text
  from the cached row. Never change the copied row to match the visible
  columns. Center the encoding and its heading, using `ChooserMetadata`
  for the values: a left-aligned C next to a right-aligned hex length
  reads as another digit. Check a short C and a long windows-1252 on the
  same screen, including selection and a right-to-left interface.
- In **Type libraries**, let the name use the spare width but never less
  than its contents. Keep the supporting fields in `SecondaryText` and the
  counts aligned with their headings. At narrow dock widths allow horizontal
  scrolling, not a collapsed name. Test wide → narrow → wide and a refresh.
- **Add a Type Library** must fit all three columns on first show. Polish
  the tree and header, disable last-section stretch and measure the content
  before setting the minimum width including the frame and scrollbar.
  Stretch the name, not the ABI. With and without a resize, compare the
  header's length to the viewport's width for equality. A shorter header
  cuts off the highlight even when every heading fits. Filter to a miss:
  signal it on the zero count, not the whole field. Clear the query and
  check both the previous selection and the normal count color.
- A report of JSON reads in the code font (`Theme::codeFont`), as evidence
  panes do; Validate scalar returns printed it in the interface font.

### Keeping the fixes true on Windows and macOS

The user's condition for the audit: what works here must not break there.

- `gui.yml` runs the appearance suite on real windows on both, at 100% and
  again with `QT_SCALE_FACTOR=1.5`, before the offscreen `ctest`. A check
  that counts pixels in `grab()` sees the screen's scale: render into a
  `QImage` whose device pixel ratio the test sets, as
  `splitterHandlesKeepAHairlineInTheirRoom` does.
- Do not compare a widget's picture before and after an event on a real
  window; activation can fall between the two. Take both once it has
  settled (the heading check selects a row, then clears the selection).
- NeverD sets `Qt::AA_DontUseNativeDialogs` in
  `WindowFrame::prepareNativeWindows`. A standalone test without that setup
  should opt into Qt widgets too, or a native chooser may block the run.
- A test that presses a key in a dialog opened over the workbench waits for
  `dialog->isActiveWindow()`, not for `activeModalWidget()` or `isVisible()`.
  Return in a code view is "Jump to operand" (`Actions.def`), and a key sent
  before the dialog is active is taken by that shortcut: the stack
  correction test failed 2 runs in 25 on one busy processor and none in 40
  once it waited. Run a new test a few dozen times pinned to a processor
  that a spinning process shares (`taskset`) before trusting it to a hosted
  runner.
- Qt appoints a dialog's default in platform-independent code, but the keys
  that press a focused button come from the platform theme: GNOME's includes
  Return, Windows' and macOS' do not. `leaveWithoutDefaultButton()` presses
  the focused button itself, so all three behave alike.
- Change stack pointer measures its height before it shows and measures
  again once shown, growing if a platform's frame or font left its wrapped
  text less room.
- The suites that need a real engine (comparison, lineage, source types,
  web review) are not built by `gui.yml` on any platform. Link them by hand
  against a qualified bundle's worker before changing their windows, and
  say in the report that only Linux ran them.
- Before a change reaches `dev`, push it to a throwaway `ci/` branch and run
  `gui.yml` on that ref; runs on `dev` are cancelled by the next push.
  Compare each platform's failures with the last run before the change,
  per job, and count a cancelled job as no verdict.

### Touching controls, measured (2026-12-02)

After the user found Computed strings' buttons ugly and its report too close
to them, the same question went to every other window: a survey captured the
panes, views and every command's windows at 11 points with their widget
dumps, and a measurement listed faces within a pixel of each other or of tabs,
headings and bare hairlines. What it found and how each was settled:

| Window | What touched | Settled by |
| --- | --- | --- |
| Every list's status line | Cancel and Retry, a push button's face, stood in the corner against the filter above and made the line 6 pixels taller while it showed | The same face, text only, trimmed to the line's height (`statusAction`), 6 from the line's end, where its right edge meets the filter's |
| Binary comparison, sources | The two sources met on a bare hairline, one's Show instruction 1 pixel from the other's anchors; the View row stood on the page's tabs | `kPaneGutter` between the sources; `kTabPageControlsTop` above the row |
| Binary comparison, Regions | Inspect primary function, Inspect secondary function and Call context… stood on the instructions' headings | `kPaneGutter` between spans and instructions |
| Binary comparison, Call paths | Inspect original function stood on the call sites' kind, two grays on one hairline | `kPaneGutter` between functions and call sites |

In Output keep log actions separate from the draft. Copy should act on
the selected text only, confirm at the original button and reset when
the selection changes. Reserve the history counter's width across digit
changes and leave its position available to a screen reader when narrow.

Set aside as designs, not defects: Output's command line spans its pane as
IDA's does, a scrolled form's last field is clipped by its scroll area, and
the pseudocode window's bar keeps the spacing the user settled on 12-01.

### Make existing actions discoverable (2026-12-13)

- Keep Quick Start in its own window at startup and on **File → Quick
  start**. After **Go** or closing a file, leave **NeverD View-A** blank.
  No logo, Open button, drop caption or links in the listing. The toolbar
  and menus already offer the commands. Check the full window at normal
  and narrow widths, then open a file by dropping it onto the listing.
- A list with no **matches** is different: keep the query editable and show
  the empty message outside the model. Return must not activate it.
- Put the quick filter toggle in a filterable dock's status line. Share
  one field with the keyboard path. Leave the trailing slot to Cancel or
  Retry during a read. In **jump dialogs**, keep the field above the table
  instead, without a second toggle. Check the first Down, Page Down and
  continued typing without moving the caret. Esc clears a nonempty field,
  then cancels. Return must wait for the current query. If the list does
  not support filtering, Find must not open a dead field. Keep the no-match
  message in the viewport and a count in the footer. Size Jump to segment
  from its eight sections, not the width of the function list.
- In the command palette and Shortcuts, page through visible results
  without moving the text caret. Up and Down wrap in the palette. Leave
  modified selection keys to the field. Use the search lens to signal focus
  without a bright inner frame. Preserve the focus outline in high contrast.
  Fit keycaps to the font: a single key is at least as wide as it is tall.
  Give each binding its own cap, not each character. Keep the original
  sequence list: a comma can be a key or part of a multi-stroke binding.
  Mirror the group but keep strokes in order within each cap. Search by
  either alternative and narrow the column until the full hint needs hover.
  Also scroll a wide column past the viewport edge: show help when one cap
  is out of view, not when both are visible.
  Keep them non-interactive and distinct from a button. Drop the key before eliding
  a command name in the palette; keep the key column in shortcut help.
  Polish the view before it can cache the first row. Open on whole rows,
  including at large type. Compare the row height before the first query,
  after filtering and after clearing it. Do not resize on filtering.
  Use the selected action's own status tip and a quiet position count.
  Search translated and source names and both native and portable keys.
  Do not change shortcut routing or command ownership. If a search term
  matched only the original command name, show that name in the space
  left after the translation and keycap. Omit the entire alias rather
  than shortening the command. Test a search by key alone and a narrow
  RTL column. In Shortcuts, clear a filter that left a match near the
  end: retain its identity and bring it back into view if necessary.
  Measure shortcuts and scopes before filtering. Reserve the scrollbar's
  space so a single result does not move the key column. Drag each divider,
  then clear the filter. In Qt Widgets a stretched column disables its grip;
  use `TableTextWidths` for action names until the first manual resize.
- Bound the File menu by eliding **display** paths on the left, escaping
  mnemonics after elision and keeping the full path available on hover.
  The original path belongs in action data, never reconstructed from text.
- Audit menus created in code as well as Actions.def. The source toolbar,
  object inspector, comparison, lineage, function colors, Hex View and
  Quick Start menus reuse the same glyphs as the commands they represent.
  A check mark at the trailing edge conveys state without recoloring the icon.

### Seen and left alone

Each of these needs the user's word, a change to every window, or new
strings in eleven languages:

- Single-line controls differ in height by type at 11 points: line edit 30,
  combo box and button 31, spin box 33 pixels. One height would move every
  window in every theme.
- Form labels end in a colon in some dialogs and not in others, and the
  comparison's review windows carry "— NeverD" in their titles where other
  windows do not.
- "1 bytes" in the structure offset picker.
- x87 support's rows are 30 pixels high and the tree lists' 22.
- Region hypotheses' two tables start 6 pixels apart.

The Windows menu follows creation order. Check the Alt+digit targets when
comparing layouts; disk space and recent-file times can legitimately change
between captures.

Keep named pane arrangements in **Windows → Workspace layouts**, separate
from the auto-saved desktop. Leave the main window geometry, maximized state
and existing documents alone. Reading should give space to the listing,
Type editing should focus the filter and Side by side should reuse an
existing code view or show Hex View without starting a new job. Check
Previous layout in both directions, including a pane first created after
the snapshot. Test saving during focus mode and reopening after a restart.

Show the last choice with the menu's trailing check, not a recolored glyph.
Hide rename and delete when there are no saved names. Test long, non-Latin
names with ampersands and slashes: keep the original name for lookup, elide
only the visible label and never turn a name into a file path. On hover,
reveal shortened names in full in the layout, rename and delete menus
without repeating short labels. Show names literally in confirmations.
Name the action on the button and keep Cancel as the default and escape
action for both replacement and deletion.

### Output and the bottom status bar

- Keep the command line one row wide and inset it from the pane. Its fill is
  enough at rest. On focus lift the dark fill, retain white paper in Light+
  and use the quiet `InputBorder`, not a form’s keyboard rule.
  Keep the full outline in high contrast. The terminal and **NeverD**
  open command help; keep the icon and drop its caption in narrow docks.
  **Clear output** belongs at the opposite end. Neither command takes
  focus on click or changes the draft
  or history. When browsing, show position in a trailing gutter outside
  the editable text. Drop the hint before it can widen a narrow dock.
  Check Down past the newest entry and Escape with a backward selection;
  recover the cursor as well as the draft. Outside history keep Escape free.
- Keep ordinary text in the code font, echoed commands in the navigation
  tone and diagnostics in the warning and error tones. Put the triangle or
  cross in a fixed margin, not in the string. A multiline diagnostic keeps
  its color through a theme switch but gets just one marker. In RTL, align
  even Latin lines with the mirrored markers without changing the reading
  order of the text. Check copying, horizontal scrolling and a cleared log.
- Use an actual button for an actionable status like **Update available**.
  Check hover, Tab then Space and a right click that must not activate it.
  Keep the same bar height before and after the item appears.
- Keep the status bar neutral. A small idle dot gives way to the existing
  progress strip; never show both. Pair each glyph and caption in one status
  item so temporary messages hide both. The file summary remains permanent:
  shorten its middle before squeezing other labels, keep its full text
  available, and check that the glyph moves to the leading side in RTL.
  Keep paths out of the bar but show the actual file and volume directory
  on hover. Reopening a file of the same format must update that tooltip.

### Previewing appearance and reading type counts

- In General, keep Appearance, Pseudocode and Opening files distinct with
  small themed icons and headings, not three boxes. Leave one dialog margin
  between groups and the usual spacing within each. Keep the byte count at
  its natural width beside the prefix option, with the number label still
  attached to the spin box. Use the layout's minimum, not just the title
  bar's. Check the longest translations in both directions and shrink both
  dimensions at once: a fully visible label can still sit beside a field
  compressed to half its height.
- Use the same short listing in Colors, General and Code font. Take the
  candidate colors from the workbench's role table, including selection
  text and current-line outlines in high contrast. Resolve System against
  the desktop. Give System a monitor glyph, not a duplicate of the fixed
  theme it resolves to. The other swatches keep their own colors, even when
  selected. Test system appearance changes on the native platform too:
  the offscreen plugin may report an unknown scheme and mask a stale read.
  Never change the application theme, the open file or saved settings to draw
  a preview; commit only on OK. Check Cancel and reopen. On narrow screens,
  preserve the address suffix when the full prefix would crowd out the text.
  Try a byte column both shorter and longer than the longest example:
  mark truncation with `+` and reserve spare columns as the listing does.
  Verify the last spin-box step too, at normal reading size.
- In Colors and General, put the sample above the theme field. While the
  popup is visible, paint the highlighted row's palette in the sample only.
  On Escape or an outside click, show the field's value again, which can
  differ from the application theme. Verify this without relying on a
  change signal: closing the list may not change the index at all.
- Keep native group titles and keyboard associations for short paired
  sections (Analysis and Options, Effects and Sample). Use `optionSection`
  with zero inner layout margins instead of nested frames. Leave checkable
  and untitled groups alone. Inset the selected rows in the three font
  lists so even the high-contrast highlight clears the panel corners.
- Caption the listing in Colors and Code font with its accessible name.
  Preserve the Qt font picker's separate writing-system sample and buttons.
  Leave a gap between the font fields and lists. Measure the change in the
  grid's size hint when adding the preview and gaps; add that height to the
  opening size so the lists keep their rows. Check the narrowest size too:
  the style and the end of each address should still be legible.
  Keep the listing left to right in mirrored dialogs. At large sizes, keep
  the actual font size and show fewer complete rows rather than resizing
  the dialog. Reserve the mnemonic and operands before fitting whole
  bytes or an address suffix. Check the last comma and descenders against
  the current-line edge in both high-contrast themes.
- In Local Types, keep the filtered count, range and skipped imports visible.
  Program-wide sources and the data model belong behind an accessible info
  button. Test it with Space, a page change, a single result, an empty
  filter result and RTL. Neither paging nor disclosure should move the first
  result down or change the selection just to show the statistics.

### Bookmarks and calculator results

- A genuinely empty bookmark list can offer **Mark position**. Use the
  existing action, its icon and its current shortcut, not a second binding
  or a fake table row. When room runs out, keep the message. Hide the
  command as soon as rows arrive; a filter miss is not an empty project.
- A bookmark's address is context, not part of its editable description.
  Keep it visible while typing. On a second visit, select the saved name,
  including literal ampersands or angle brackets. Check both Cancel and
  updating the name without losing a note.
- Let the title identify the calculator. Give the expression a quiet
  surface, not a second calculator icon. A warning still needs its mark.
  Use the same row tool for copying a result or a build number and for
  restoring a name. Check the 14 px glyph and at least 28 px target
  separately; reducing the glyph must not reduce the keyboard target.
- Keep the calculator expression visible and available in full on hover.
  Check both ends after elision: a padded label's automatic indent can
  still crop a digit on the trailing edge at fractional scale.
  Align monospace digits, label each representation and name each copy
  button for that representation. Let the hexadecimal result carry the
  number color and weight, not every copy icon. Press Return on one copy
  button, then another. Only the last should show a temporary check;
  neither should close the result. Copy only the displayed value.
  Feedback must not move the rows. Use plain text for the error, without
  stale values. Test a negative signed result, long expressions, RTL, and
  a detached owner. Run clipboard-writing checks on an isolated display.

### Find and string settings

- In Find in view, pair the scope with the originating tab's glyph, not
  the active tab of another pane. Keep the query label and scope above
  the full-width input. Narrow it with a long translation:
  wrap the scope beside its icon and move whole options to the next row.
  Widen it again without losing the match, focus or keyboard order.
  Keep the result on a line of its own:
  “End of search range” used to clip both the message and Previous. Compare
  empty, typing, waiting, a match, both ends with wrapping off, and a miss.
  Keep the count when showing the boundary. Share one trailing slot for
  the boundary and Clear filters; they cannot be needed together. Use
  the match color for a result and search ink for a boundary or miss,
  not error red. Select backwards in the query and click Next, a checkbox
  or Clear filters mid-edit: the caret, selection and typing focus must
  stay put. Also reach each option with Tab. Leave pane arrows alone.
- Use one magnifier in the Find caption. Use the result line for the count
  or recovery action. Give the query the same raised surface as a command
  field. Emphasize Next, not all three commands. Keep a larger gap between
  neighboring checkboxes than between a check and its text. In a list,
  center a 14 px funnel on a target at least 28 px wide. Check that
  clicking it and using the keyboard focus the same filter.
- Start Find at the input dialog's preferred width, not a fixed minimum.
  Let a long translation set the minimum. On widening, grow the query and
  leave the three options together at the leading edge. Keep Close apart
  from the Previous/Next pair and check Tab order with Clear filters shown.
- **Clear filters** belongs only to a completed miss with case or word
  restrictions. Retry once, preserving the query, the pane and wrap setting.
  Test Return on a focused button separately from Return in the field, and
  switch languages while the search is open. F3 must appear only once.
- Put the unit of Minimum length next to the value. Show the widths of
  `A` and `中` as examples of columns, not promises of which strings match.
  Count encodings and code pages separately; a preferred page already
  selected in the common set is not another page. When no choice remains,
  replace the summary with a reason for the disabled OK, not a second
  dialog. Give the disabled button the same accessible explanation and
  clear both cues together. Check the largest value at minimum width and
  center the first check mark beside a taller Arabic caption.

### Quick Start and About

- Treat the logo as artwork, not a status icon. In About, pair the name
  with the description and align the version and runtime to the opposite
  margin. Let the description wrap without moving the first runtime line.
  Measure the heading and runtime with their spacing and request the
  pixmap at that logical size and the dialog's pixel ratio. Changing
  the size of message-box symbols should have no effect here. Use the same
  `BrandLabel` as Quick Start: change the artwork with the theme and render
  again at the destination monitor's pixel ratio, not the primary screen's.
- In recent files, keep the name and folder closer to each other than to
  the next file. Give the heading more weight than the count. Align the
  startup checkbox with the action icons. Check the empty state too: the
  history icon should look available, not like an inactive command.
  Give **New** green, **Go** blue and **Previous** the apricot
  `QuickStartHistory` ink. Use the same clock in the empty list. Check it
  beside the wheat folder and the rose missing-file status. Keep the
  shortcuts neutral. Hover fades the row, not the mark, and pressing
  should not brighten a dark row.
- Check the Quick Start version against the side pane and the shortcut
  letters against every enabled action state. The keycap has an outline,
  not a fill. Composite the default, hover and pressed colors over the
  side pane first. Require 4.5:1 for the text in all four themes.
- Compare a keyboard outline with the **same selected row** without
  keyboard focus. In high contrast the selection reverses its ink. Inset
  the line into that fill and use the selected text color, not the focus
  color for the surrounding page. In a centered empty hint, break between
  sentences only if that costs no additional line. Do not change the
  accessible text to fit one width or reading direction.
- Quick Start answers one question: how to start. Keep New, Go and
  Previous together and the startup preference alone at the foot. Check
  its indicator against the action glyphs at minimum size, with the version
  visible and in a mirrored window. Leave **Review tools** in **View**:
  next to Recent files it looks like a command on that selection; next to
  the checkbox it looks like another preference. Test Go, Esc and a direct
  folder drop without adding another entry point.
- Polish Quick Start before the desktop places its first native window.
  Check a screen smaller than the minimum dialog at 175% and 200% as
  well as a wide screen. The frame stays single even if the platform
  cannot recenter the window. Minimize and restore without size drift.
- On Quick Start's Return target, use the neutral row face, stronger
  title and filled keycap in the existing slot. The ordinary keys remain
  outlines. Check 4.5:1 for the letter against its actual fill, including
  in high contrast where the action and hover faces can coincide. Sweep
  the pointer across the rows with and without history. Check both text
  directions and leave `QuietFocus` to the keyboard frame.
- A missing path is not a disabled row. Keep the filename and folder legible,
  use the themed question-mark badge and a written **Missing** status, and
  offer **Choose file…** only for that selection. Reserve its header space so
  the list stays put. Count history entries, not files found on disk. Check
  Return, picker cancellation, a path restored since startup and deleting
  the last entry: **New** must take over as the default. Close the dialog
  after cancel and after clearing. Refresh via rowsRemoved for both one
  and all entries: QListWidget also resets its model during destruction.
- At minimum height, shrink the space around the logo before the action
  rows touch the startup checkbox. Mirror the badge, key cap, separator
  and text slots in RTL; keep paths readable left to right.
- Keep the About logo and two build lines free of tool buttons or empty
  confirmation slots. Make both lines selectable. Copy the selection first;
  without one, the dialog's Copy shortcut takes just the two public build
  lines, not the current file, paths or machine name. Check that OK stays
  the default. On a live switch to a taller language the frame
  must fit the wrapped credits, repository link and default OK without
  truncation.

### Single-line command prompts

- Match the lifted command field: 5 px vertical and 8 px horizontal
  padding. In ordinary themes focus lifts the fill behind the caret; retain
  the contrast outline in both high-contrast themes. Check the live
  QInputDialog after Qt has measured the field. Give a standard Cancel
  the same quiet surface as Copy, without treating every reject role
  as Cancel. Keep default actions, keyboard cues and disabled states.
- Use the command glyph with Qt's field label. Put a short example or
  the accepted schemes at the trailing edge in secondary text, not inside
  the editor. In RTL, isolate each literal with `leftToRight()`. Keep the
  hint visible after typing and expose it to assistive technology.
- Search and Jump keep the last entry or clipboard suggestion they already
  offered. Keep the clear button local to the field. Save layout names the
  scope; Rename layout keeps the original name visible and elides only
  its display copy, with the complete plain name available. Align it to
  the trailing edge of the **window**, not of the string: check an English
  name in Arabic and an Arabic name in English.
- Keep the action in place when disabled. Whitespace alone is not an input.
  Renaming needs a different trimmed name, but a repeated search and an
  explicit save under the same name are valid. Keep the replacement
  confirmation. Test Return, Esc and a floating owner. Check the shared
  heading in Rename and Edit comment too.
- Run the floating cases together: an activation from the preceding
  dialog can overtake the next pane's first request on macOS. Use
  `activateTestWindow` after exposure and require active-window and keyboard
  focus checks before dispatch. Do not move this into application code.

### Rename and comment editors

- Compare Edit comment with Declare types and the assessment note, not
  just Rename. In standard themes let the caret and the change from
  `EditorRest` to `TextField` show where typing goes. No dark-theme rim;
  keep the faint Light+ page edge still. In high contrast outline the
  idle page with `InputBorder` and the active one with `FieldFocus`. Check
  all four edges on first show and on keyboard and pointer reentry. Keep
  padding, wrapping and caret position stable. Leave read-only previews
  and short form controls alone.
- Put the editing target beside the field label and keep it visible as the
  draft changes. Use the name tag for Rename and the discussion glyph for
  Edit comment. Show the address actually being edited, not the cursor of
  another pane. A local variable needs no invented address. A source-only
  comment uses the same one-based line number as the source gutter.
- Keep the original name as plain text beside a restore arrow. Elide the
  middle, expose the full name, and reserve the same space in both states.
  Restore changes the field, not the document or its undo history; return
  focus and select the restored name. Test with the keyboard and with a
  floating owner. No name means no restore control.
- Put logical line count and confirmation on opposite ends of the same
  row. Compare a long single line at two widths, a multiline note and an
  empty draft. Return inserts a newline; advertise the platform's modified
  Return only when it accepts the comment. Keep the binding in the editor.
  Check minimum widths with long translations and RTL, including the
  entire shortcut displayed on the button.

### Filtered lists and previews

- In Shortcuts and Plugin manager, compare the same column edges with
  a full list, one match, no matches and the original list restored.
  Reserve scrollbar space without drawing a full-height idle thumb. In
  a mirrored header drag the left edge of a column, not its neighbour.
- In the type chooser, search for `LIST` in `_LIST_ENTRY`. Shape the
  identifier once and mark the matched range with the filter ink.
  Underline it when selected or in high contrast. Changing the font
  weight mid-word can move or truncate the suffix.
- In a report with a filter and a detail pane, let Up, Down and page keys
  browse without leaving the filter. Show matches out of the total while
  narrowing. Clear stale details on no matches; restore a real selection
  when rows return. Losing the provider is not an empty search. Size
  leading columns on first load, then respect a width the reader dragged
  through filtering, reloads and palette changes. Check a long final field
  in a narrow pane and one complete selection outline in high contrast.
- Use `makeFilterEdit` for a dedicated list filter. It shares the command
  center's 12 px lens and 6 px gap. The lens is painted, not a leading
  action: no click interception, tab stop or new shortcut. Mirror the text
  margin on direction changes. Keep the hint beside the lens even when its
  script runs the other way. Clear a Latin query in RTL and watch the
  trailing button fade without crossing the hint. Keep Qt's own button; use the
  clear-list glyph for filters only. Use `PlaceholderText` in every theme.
  Check an empty query, mixed scripts and a long query in a narrow pane.
  A path or expression editor is not a list filter, even if it has a
  clear button.
- Put noninteractive feedback on the viewport with `emptyStateLabel`, not
  in a selectable result. Do not cover a header, move keyboard focus or
  manufacture a default action. In Shortcuts, the command palette and Plugin
  manager, paint a single themed glyph above the empty message only when
  there is room. Shrink to one line: the glyph must disappear before the
  text moves or clips. In a table or tree, drag the splitter all the
  way with the horizontal scroll bar visible. Reserve a line between
  the header and scroll bar even before a filter returns no results;
  check taller fallback fonts. Clear the filter and verify the rows return.
  Give search fields a clear button, including
  comparison, version history and model search. Do not apply it to every
  form field. Clearing the model search must not start a scan.
- **Structure offset** and **Convert to struct `*`** share `TypePickerDialog`.
  Invalidate an old result as soon as the filter changes, before the
  debounce. Guard the default button, Return in the filter and activation
  in the list. With no matches, replace both result panes with one hint
  without taking focus from the filter or resetting the splitter. Clear
  the query and check that the last type is selected by name, its preview
  is back and Apply is usable again. In Arabic, check a partially matched
  identifier such as `_LIST_ENTRY`: paint its runs in one left-to-right
  direction, and keep the signs of offsets and pointer stars on the
  correct side in the evidence table. Check the fit marks over Base,
  Hover and Window. Keep member offsets and padding in the metadata ink.
  In Local types, Structure offset and Set type, switch palettes with a
  result already shown. Store color roles, not resolved brushes. Do not
  rebuild or re-query the tree to recolor it. Check bit offsets and byte
  sizes after zooming the code font. Allow a cell of space so the high
  contrast outline never costs a digit.
- In Plugin manager, the selected item must be visible. With zero results
  forget the current item and hide its details, but remember the stable ID
  for restoration. When nothing is installed, omit the item commands,
  column headings and repeated title glyph. Leave Import and the filter
  available. When a filter finds nothing, keep the headings and disable
  the item commands in place so the field stays put. Removing a saved
  registration uses the list-minus glyph, not a trash can: it leaves the
  files alone. Test installing the first plugin, filtering to zero,
  refreshing the catalog and clearing the filter. Give spare column width
  to the plugin name. In the details, keep saved intent and the current
  activation side by side, then any diagnostic, before a long path or
  registration counts. Keep paths selectable as plain text. Use
  `SecondaryText` for the version, ID and runtime counts, not for the
  activation or diagnostic. Refresh the extra selections, not the
  transcript, when the theme changes.
- Check **Analysis queries** at the height of a bottom dock, not just as a
  full window. Give each query one row. Keep its name ahead of the group
  and kind, with both available on hover and to assistive technology. Drop
  toolbar labels as a group before moving commands into the overflow menu.
  Open the query tab at a narrow width, then restore it to the main
  group. Size navigation from the list and translated command row at
  the actual dock width, not the hidden splitter geometry. Keep half
  the space for results by default. After a manual drag, switch tabs
  and resize the window: the chosen split should win. Start focus in
  the list, not on Import. Keep the command buttons keyboard reachable.
  Zoom with result text selected. The output uses the current code font;
  the empty hint uses the interface font and is announced only while empty.
  Check an imported group, the built-in rows, a long title, Return and RTL.
  Jump addresses keep their space. A shortcut hint yields to the name. Use `SecondaryText`
  for descriptions, not a fixed opacity on the foreground: 60% text on
  white falls to 3.5:1 in Light+ and 4:1 in Light High Contrast.
- Measure the palette's fixed space before resizing the hidden window.
  Filter down to five commands and back to the whole list. Check that
  the fifth row fits, the field stays put and Up wraps to that row.
  Mark literal hits in command names, aliases and Jump names with
  `FilterMatch` (also underline in high contrast), not a change of
  weight or a second selection fill. Mirror key positions, not chords.
  Repeat with the longest label **last**. A uniform list can let that
  label set every row's width, pushing every address out of sight.
  Keep the list as wide as its viewport and offer the uncut title on
  hover as plain text. In a narrow Jump list put addresses on a second
  line. Widen it again; the selected name, full address and preview
  must stay together, without pulling a manual scroll to the selection.
- Distinguish the row under the pointer from the one Return will take.
  Use the same uninterrupted row face in Jump and the command palette,
  including at the leading edge. Keep the high-contrast selection frame.
  Check the interval between edits, not just
  the settled result: clear the gutter with the old preview and show the
  next resolved destination even if the list is still loading.
  Check the count while moving through history with a narrow footer.
  A pending address should not move the buttons. Drag the divider until
  the empty prompt wraps. Its first and last lines should remain visible;
  let the space go again as the pane widens.
- Jump anywhere must preview what Return would use: an explicit selection,
  otherwise the text. A typed address need not match a name. Invalidate old
  responses before the typing delay, including on clear. Check ↓ then ↑,
  both arrival orders of name and preview replies, and a saved jump.
  Use the command lens and padded matches. Keep the blue target on the
  title, use a muted history clock on saved rows and a teal split-view mark
  in the empty pane. Retain the chooser icon size and address priority.
  Give saved expressions the field's code font and shorten the middle,
  not the offset. Test two that differ only at the end. A single click
  or Page Down previews a row and leaves the field ready for more typing.
  A quiet ↓ hint belongs in the empty preview, not on top of a valid result.
  Do not repeat it below a history list. Keep the full key help on the field
  (tooltip and accessible description) and in the footer when history is
  empty. On selection show the recent position / total, not the instructions.
  Clear it when stepping back. Offer **Clear jump history** on a recent
  row or the list's blank space, never on name matches. Escape leaves the
  list intact. Clearing also retires the preview and returns focus to the field.
  A typed filter still shows the search total,
  not the number of rows fetched. Keep the address and count together above
  the button pair when they cannot all share a row.
  A preview reduced to its gutter is not usable. When two list widths
  no longer fit, stack the same panes instead of recreating them. Check
  the address, focus and selected row after widening the dialog again.
  With no history or name matches, hide the unused list and give the
  preview its width. Distinguish an empty history, a miss, and a resolved
  expression without suggestions. Keep the user's divider position when
  the list returns. Keep the input an expression editor, not a list filter.
- Jump and cross-reference lists share a destination in the button row. Use the
  command glyph and a selectable address in the code font, left to right
  even in Arabic. Leave it out until an address is known. In the function,
  name, entry and segment pickers, the address and **Jump** must follow
  the same row. Editing a filter invalidates both before the next results
  arrive. Try Return on the old row during the delay, a miss, clearing the
  filter and navigating by keyboard. Do not give segments a filter.
- In the X window, the title describes the query, not the destination.
  Give spare width to **Location** (name or description), not **Address**
  (digits). Fit translated directions and their arrows. Keep the dividers
  interactive. Do not show a sort arrow on an unsortable list, even after
  a header click. When space runs short, keep the low address digits with
  a leading ellipsis, not a clipped suffix that looks complete. Keep a
  visible target in view without pulling back a reader who has scrolled
  away. Try a manual split. Invalidate the footer on a model reset:
  a cleared current index need not emit `currentChanged`. Distinguish
  **Cancel** on a read from **Close** on the window.
- A local variable has occurrences, not just matching text. In `a = a + 1`,
  mark the exact UTF-16 span the row reveals; never look the name up again
  in a shortened string. Test mixed scripts before the name, both uses on
  one line, a fold, and a floating source pane. Keep the original line for
  selection and tooltips. Use the reader's code typeface at list size: zoom
  the source to its maximum and check both marks still fit. Give line and
  column secondary ink and keep the same hover and high-contrast selection
  edge across the entire row. Pick the last use, shrink the window and
  verify that its row is still visible, without resetting horizontal scroll.
- In Find in view, turn wrapping off and step past a match. The count
  stays on the leading edge, even beside a boundary written in the
  opposite direction. Change language without losing the boundary, selected
  text or accessible feedback. Tab between Previous and Close: the outline
  moves, not the primary accent. Return still activates the focused button.
- Shortcuts keeps every command by default. Combine **Assigned only** with
  the existing key and scope search; use key metadata, not localized words.
  Keep the visible / total count beside Close and the same query when
  switching. Let **Assigned only** wrap before squeezing the filter.
  Give the list-priority note a full row above the count and Close when
  space is tight. Return to one row as space permits. Use the reading
  direction for the trailing group, not a spacer with a fixed width.
  Keep scope in secondary ink and give extra width to the action name.
  Paint a quiet dash for a missing key but keep the localized word
  **Unassigned** in the model, filter and tooltip. Check a narrow window,
  RTL and zero results.

### Type declaration editors

- In Local Types, open the editor with Insert and with a populated declaration.
  Keep C/C++, Rust and Go examples in the placeholder only. The cursor's line
  and column need no new strip: use the space beside the buttons. Fit the
  diagnostics into the editor area. A quiet line tint and an error icon locate
  a problem without a paragraph of red; wrap long messages. Keep the draft
  and language steady during submission. After a change, remove both the
  message and its highlight. A message without a location leaves the caret
  alone.
- In Set type (Y), edit a function, then a parameter. Keep the ordinal and
  location at their natural widths. Leave space for the name and type, and
  distinguish the current parameter by shape and weight, not color alone.
  Check a valid declaration, a typo, a clear, a completion and a function
  without parameters. Retire the previous answer before the typing delay.
  Neither an error nor an empty signature needs a table of old parameters.
  Distinguish a failed initial read from a typo. For the former, hide
  the example and Apply, keep the reason selectable, and focus Close.
  Switch all four palettes with that window open. A diagnostic that kept
  the previous palette's soft red can disappear on the new surface.
- In the type picker, start with room to compare the preview and its
  candidates. Reserve the name and score before the secondary description.
  Measure the minimum from the list font, not a wide monitor. Drag the
  full gutter, reopen and check the saved split. Also test a query with
  no candidates and one without a source. Do not repeat a single failure
  as both the summary and the empty state.
  Put the candidate list, the access table and **Add a Type Library**
  on the same `readPanel` surface as **Set type**. Change to high contrast
  with a row selected and one column manually widened. Make room for
  Access and Member without refitting columns or repeating the search.

### Opening a file and answering load questions

- Keep Places on the surrounding surface with slightly taller rows.
  Test with a place selected, a second hovered and a populated Details
  view. Do not give every column or completion the navigation padding.
- In the Qt file chooser, measure the places column with its actual delegate,
  font and viewport, not a sample string. Widen a narrow initial split just
  enough, bounded like the other file columns. Keep the file list usable.
  Do not shrink a wider sidebar or impose a minimum that prevents dragging.
  Check List, Details, a long favorite, RTL and a large font. Keep file-size,
  type and date text apart with item padding measured by the same delegate.
  Scope this to Places, List and Details; do not enlarge completion rows.
- At a narrow Details split, reserve room for the file icon and a useful
  part of the name. Let Type give up its surplus first and allow scrolling
  before sacrificing the name. Drag the Name header, then expand the window.
  Check that the user's adjustment takes and that metadata can recover.
  Use the row-tool rhythm for the six navigation and view actions: 14-unit
  symbols on contiguous 28-unit targets. Preserve the folder's warm ink;
  a view toggle needs a selected face, not another accent.
- On the loading card, use one file-family mark with the name. Keep both
  the name and the progress step literal (try `<br>`). Measure inside the
  frame, including the glyph and the elapsed time. Check a long extension,
  a short name, a narrow host and a growing clock.
- Check the location and file type labels in a translated Open and Save As
  dialog. Qt catalogs can lag a change to an access key. Supply the exact
  missing Qt keys in the application catalogs; let Qt translations take
  priority and leave custom labels and keyboard buddies intact.
- Put the file name above its quieter parent folder. Elide the lines
  independently, keep the full path on the name, and put the access key on
  **Load as**, never on a string assembled from the path. Check long names,
  a bare file name, a literal ampersand, and right-to-left text.
- In **Load as**, give a static library a single package glyph above
  the file rows. Use the same insets as the file chooser. Preserve the
  member path's distinguishing end and the format when space runs out.
  Keep the complete label available without interpreting markup or
  replacing a disabled row's explanation. A horizontal scrollbar used to
  take half the fifth row. Check the actual viewport height before and
  after End, not the list's height or the unelided width of a row.
  In the processor tree give short codes their own trailing column and
  translated descriptions the remaining width.
  Use the dialog's `readPanel` surface for both lists, not a sunken code
  canvas. Check the fifth row again after changing the reading size.
  Align a header's processor value with the fields that follow it. Let a
  long translated label take its own row before clipping the input example.
- Only reserve a feedback line for formats with live validation. Measure
  an actual translated field caption: a fallback font can be taller than
  the empty label's font. Let longer messages wrap, with the status icon
  beside the first line. Verify the buttons stay put for a single line.
- In **Load as**, distinguish a focused row from an explicit choice.
  A format inferred only from the name must not enable OK on open.
  Mark the first invalid field's label and show a short reason with a
  glyph immediately below the form, before the unrelated option groups.
  Let the label and glyph carry the error color, not a whole paragraph
  of guidance. Keep the full value accessible. Correct it and change formats:
  retire the marker without losing the draft. Test multiline feedback
  next to real checkboxes, not just the height of their group box.
- A processor stated by a header is a fact, not a choice. Use its translated
  tree label and short code in a single summary. Show the full processor list
  and the placement form for **Binary file**. Keep existing values on a round
  trip. Leave the ARM/Thumb field available where it applies. Check a row that
  cannot load, and switch formats by mouse and keyboard on a small screen.
- Use one small leading glyph and a medium-weight question, not a colored
  banner. Align supporting text with the question. Use the symbols, DWARF,
  MAP and PDB glyphs; reserve the warning triangle for a mismatch and keep
  the safe answer as its default. Paths elide in the middle, sample names
  at the end. Give the answers verbs, not Yes and No. Distinguish
  loading a local PDB from downloading one, with the destination host
  and disclosure still visible. Measure the action row after polish: a
  large Japanese font can require a wider prompt. Let explanatory lines
  wrap, not the two actions. Keep the width through a transfer. Reserve
  the count line before the first byte, and compare Cancel's hit area
  before and after the total arrives.
  For MAP, **Skip MAP** still opens the
  input; **Load anyway** uses the mismatched file. Lead with the mismatch
  and align the two build stamps or section placements by owner. A long
  label may wrap in its own column. Shorten a long section name in the
  middle with its full name on hover, never truncate the two numbers.
  Use ordinary body ink for the values and secondary ink for their labels.
  Keep the complete comparison before the example names in speech.
  Keep the symbol table name with the question, outside those samples.
  On either answer, check the accessible description for the complete
  detail and any mismatch. Never leave an empty path line in a PDB
  question when only the file name is available.
  Line up the recorded path and the matching copy in the same code face.
  Preserve the full paths in tooltips and accessible descriptions without
  the direction markers used for display.
  Fit the height after polish. Enlarge and then shrink a warning while
  its question is open: it must fit at both sizes, without an empty strip
  left behind. Check RTL, large text and narrow screens.
  Show the actual dialog at its normal width and reading size first.
  Keep whole-dialog zoom and the one-label stress case separate. Do not
  shrink the warning to hide a wrapping error.
- Switch the theme while the question is visible. Its `IconLabel` should
  match a fresh window. Check the focused button and what Return activates,
  not just the fill. Restyling a button box must not change the answer,
  including when the user has moved focus away from the initial default.
  Let the dialog decide which answer is primary. A non-default Yes, No
  or Close gets the same quiet face as Cancel in ordinary palettes.
  Compare the painted top, bottom and corners with the primary answer at
  1× and 2×. A transparent pen still insets the fill; use zero width.

### Resizable forms and translated actions

- Resize General below the height of its settings. Scroll only the form
  and keep OK and Cancel in view. Preserve the opening width when the
  vertical scrollbar appears. In Declare, narrow to the true resize limit
  and show a diagnostic. The message can take room from the editor, not
  displace the button the user just clicked. Check the final member name.
  Measure the text area after the icon and style insets, not the width of
  the selection. A single message can fit the viewport yet still be elided.
- Let Software Update put build details beside the version pair only
  when both fit. Move the details below as a unit before wrapping them.
  `SingleLineHintLabel` gives a plain wrapping label its natural width
  without setting a hard minimum. Try a short paragraph and a long release.
- Keep plugin task state with its title, the source below, and actions
  beside the result they affect. Reserve the header separately from the
  initial task rows. In Queries, inset the split pair once, not each child:
  the list and the report should end at the same height.
- Test plugin names that differ only at the end. In the context menu
  settings, type half an icon path, then correct it. Reserve the same
  preview slot for the command name in all three states.

- Use `WrappingDialog` when the layout owns the dialog's minimum height
  and a form, explanation or command row can wrap. Measure after Qt
  handles show, resize and layout requests. Compare the total layout
  minimum with the minimum height for the current width. Both include
  the custom frame. Never retain a previous narrow height as the floor
  for a wider window. Keep the extra space in the list or preview.
- Use proximity to assign a status to its result. In Export data the
  smallest gap is between status and preview. Let the panel supply its own
  text inset. Verify the preview description after changing the format
  with an invalid bound, as well as after a successful read. Test a resize
  to the actual minimum. Keep the flexible preview in the outer layout:
  an expanding group can squeeze the wrapped fields above it. Put format
  icons in the menu, not in the closed field. For a text-only label
  clear the icon in the collapsed style option. A zero-size icon alone
  can still clip the start of text in RTL. Compare the closed label with
  a plain item at the same width.
  Resize across the wrap point in both directions. Measure the widest
  translated caption, the column gap and the widest preferred field.
  When that width does not fit, put **all three** fields underneath
  their captions, not just the longest one. Recheck after a language
  change. Widening should restore the two columns and preserve focus.
- Mirror a form with text in the opposite direction. The leading edge of
  its captions belongs to the form, not to the script of the first word.
  Keep the status beside its glyph, even for a Latin diagnostic in RTL.
- In Export data, wait for range validation to finish before trying a
  longer Save caption and immediately dragging to the minimum. A pending
  status update can hide a stale width. Constrain the horizontal layout,
  not the dialog's width or the height of the wrapping form. Check LTR
  and RTL with a long format name. Break each bound separately, then
  reverse them. Changing format should keep the error and the disabled
  commands. Change language mid-read and with a selection in the preview;
  check the same request, selected bytes and scroll position.
- Filter Shortcuts to zero results and keep the count and Close fully inside
  the footer. In the plugin manager check every command row and its
  status. In plugin menu settings check Restore Defaults, Cancel and OK.
  Use the translated button box's natural width rather than adding up
  the style sheet minima. Do not change the default or Return behavior.
- Drag past the reported minimum size. An explicit minimum width on a
  framed dialog can defeat layout constraints, even for a correctly
  measured button box. Keep room for a line of empty feedback below
  a tree header with a horizontal scroll bar visible. Check both an
  empty filter result and a populated list. Also wait for the first
  destination in a location chooser: the address may arrive after the
  initial layout. On a narrow window it belongs above the action row.
- In the plugin manager measure the empty, polished header before loading
  the catalog. Give long names an ellipsis, not a missing column title.
  Try a full build ID in Version. Can you still read Activation? Filter by
  a directory or ID absent from the name and show the matching fragment
  without changing the name or the details. Browse from the field, reduce
  the result to the last row and clear the filter. Keep that row in view.
- At a narrow width, give variable data a scrollbar rather than clipping
  the labels or collapsing the controls. In a function list, reserve the
  name in measured digits. A fixed pixel width is not evidence that an
  address should be hidden. Check the actual headers and copy the same
  row before and after its address column disappears.

### Downloads in a framed window

- Inspect the real frame with its title, not a stock progress dialog whose
  internal geometry may put the status underneath the title bar. Keep the
  destination visible before the first request, elide the middle of long
  paths and retain the full path for assistive technology and hover.
- Use the same surface for consent, transfer and retry. Reserve the track
  when hidden, use a quiet Cancel and keep the stage separate from numbers.
  Only show a percentage when the total is known. At extraction, remove byte
  counters and tell the user whether it can be cancelled or only backgrounded.
  Exercise these states with a local server and real layout passes.
- For updates, checking is not an offer. Do not show empty release notes or
  an inert Download button. A current installation has Close, not Later.
  Try a release written as one paragraph. Measure the wrapped document,
  not the block count. Fit short notes, cap longer ones and keep the actions
  on screen. Align the ink of the leading action with the content while
  retaining the padding for hover and keyboard focus. In high contrast
  align its permanent outline instead, without moving it on hover. In RTL,
  check that the version pair starts at the same edge as the status even
  if the pair contains only numbers and an arrow.
  Fit long commands above the actions and reserve the wider of Copy and
  Copied. Check narrow windows, large text, RTL and reopening after close.

### Confirmation dialogs and their child windows

- Keep a standard `QMessageBox` status glyph on the same 16 logical pixel
  grid as a command. Set `PM_MessageBoxIconSize` once in `WorkbenchStyle`.
  Keep Qt's question, information, warning and error roles and the theme's
  own icons. Center the glyph on the first line, not the paragraph, even
  with large fonts. Do not resize artwork or add a glyph to plain text.
- In Quick Start, compare the window controls on the main window and the
  Clear history question. On macOS a window-modal question can become a
  `Qt::Sheet`. Like a dialog it gets only Close unless it requests more.
  Give the secondary answer the standard Yes role with the action's name.
  Return and Escape both cancel when the question opens.
- Leave a replace or delete question open while switching themes. Compare
  with a fresh dialog in the destination theme: check the entire sentence
  below the title bar, the bottom buttons inside the frame and the default
  answer. On macOS, Qt can restore the bare message margins when rebuilding
  the layout. Keep the title and shadow insets in `WindowFrame`, not QSS.
- Record the focused answer before installing the base style, not just
  before applying the style sheet. Either step can reorder the buttons.
  Try Return with Cancel focused, then after tabbing to the other answer.
  Check the actual click: `QMessageBox::defaultButton()` can still report
  Cancel while another button handles Return.
- In an error dialog, expand and collapse **Show Details**. Let the row fit
  both translated captions, not just the minimum for **OK**. Try German,
  Chinese at a larger font and a right-to-left locale. Never test width by
  counting characters or matching a localized button name.
- In **Options → Font**, **Restore Defaults** changes the preview, not the
  saved choice. Use the flat `refresh` command as in plugin settings.
  Keep `undo` for removing an explicit type in **Set type**.
  Check the minimum window size in both regular and both high contrast
  themes. Cancel must discard the preview; OK must apply it.

## Hierarchy and proportion

Start by identifying the user's task and the order in which information should
be read. Inspect the whole window before adjusting individual colors.

- Give filenames and action titles priority. Quick Start gives the filename a
  full line, then places the folder and last-opened time below it. Metadata
  should not consume the space needed to distinguish two filenames.
- For long binary names, preserve both ends when eliding so suffixes, build
  variants, and extensions remain useful. Provide the full path and time on
  hover. Keep the primary information usable without requiring hover.
- Keep branding subordinate to starting work. Inspect the combined weight of
  the logo, title, tagline, and version; several individually modest elements
  can still dominate as a group. Startup preferences are secondary controls.
- Use the platform's GeneralFont reading size for both interface and code,
  retaining NeverD's bundled faces. Keep user overrides and avoid a
  shared hard-coded point size or a second Retina multiplier. In the verified
  Quick Start, 14 logical pixels for row titles and 12 for supporting text fit
  the task; 16 pixels is not a mandatory minimum for every dense desktop row.
  Evaluate actual readability, contrast, DPI scaling, and larger system fonts.
  Do not force every size onto a mathematical ratio when that damages fit.
- Use a small spacing scale, generally based on 4 logical pixels. Account for
  SVG padding, stroke placement, and optical alignment instead of rounding
  blindly. Align text edges consistently and center icons within their slots.
  Give related title/description pairs less space than separate action groups.

## Icon family

Start with the complete strip at its actual size. Compare an all-neutral
version and the current one with a version that accents only the things
a reader needs to find. Check what stands out first in each. Avoid both
a different hue for each position and a gray row of unrelated commands.

- In the same strip, distinguish going to one function or name from
  opening its list. Keep the cube or tag recognizable and give only
  the jump an arrow. Compare both alpha masks at 16 px.
- Give destinations a stable identity. Blue carries navigation, sea green
  carries Git and collections, and wheat identifies folders. Use the
  quieter row ink for repeated objects. Keep file type marks distinct.
- In a dense workbench strip, keep a few landmarks per group: Open, back
  and forward, Jump, Search, the main views and the run controls. The
  other jumps share a softer navigation blue. Give related searches
  and view tools quieter versions of their destination hues. Reserve
  `IconInline` for utilities. Keep enabled strokes opaque: fading an
  icon means it is disabled. A checked tool gets its command color back;
  hover and press change the face. High contrast keeps the full command
  palette. Set this on the tool, not the shared action: the menu and tab
  keep the original mark. Check both toolbars after an action changes.
  Open File, Edit, Jump, Search and View alongside the strip. Group
  related operations rather than alternating hues. Check the shapes of
  adjacent actions in the same family, especially split and map. Keep
  routine Close and Exit distinct from destructive operations.
  In the object inspector, Edit and Save As stand out from Find, Undo,
  Redo and Options. The inline check still confirms an edit.
- In paired views, let only the side that copied show a check. Copy the
  other side immediately, repeat on that side and change the selection.
  Check the shortcut, accessible name, confirmation and return to idle
  without moving the buttons. Keep file, difference and warning marks
  distinct from routine paging and navigation.
- In standalone Harness, distinguish a **command** from what it operates
  on. Open has neutral ink; an actual project folder has wheat ink.
  Check the command in the caption, Files toolbar and add-view menu
  together. A Git branch keeps its identity; the Git command is quiet.
- Removing an entry is not deleting a file. Use the same 16 px list and
  circled minus (`list_remove`) in Quick Start and in the Harness project
  menu. Keep the teal in Quick Start and the Harness confirmation heading,
  not on a row of routine commands. An unavailable project gets the same
  muted rose as a missing recent file, not a disabled glyph. Only its
  name recedes. Reopen and Refresh both use normal command ink.
- In the project confirmation put the path by the name, not between the
  explanation and the check box. When deletion is chosen, change the list
  mark to the rose bin used for deleting a conversation. Reserve the taller
  explanation and wider translated command so neither the check box nor
  Cancel moves. Dismiss and reopen: simple removal is the default again.
  In high contrast check the two silhouettes without relying on their ink.
- Use `ActionButton.commandInk` for routine actions in standalone Harness,
  including Files, Side chat, New, Rename and Export. Start at
  `Theme.secondary`; brighten to `Theme.text` on hover, press and keyboard
  focus. Checked, disabled and primary faces own their foreground. Don't
  change layout, target size or label color on hover. Use the existing
  fill and focus ring, not a colored outline.
- In standalone Harness the two settings controls use `IconSettings`
  through `Theme.workspaceInk`: the model sliders (also at side-chat
  width) and the gear at the bottom of the project sidebar. Leave the
  model ID, adjacent keyboard, welcome controls and menu items neutral.
  Test enabled, disabled and restored, including both contrast modes.
- In standalone chat, limit inline `/` accents to New, settings, search,
  conversations and context. Keep text, keyboard hints and ordinary
  actions neutral. Preserve the stop and check states. Compare the same
  commands in the main and side composer and in the neutral command
  search. Test keyboard selection with the pointer over a different row.
- Preserve state that matters: an unsent draft, a running task, pending
  approval, Restore versus Refresh, or a red bin versus an ordinary Close.
  Keep the check shape and result ink only while Copy is confirmed. Test
  again after it clears, both under the pointer and with the pointer away.
  Inverted high-contrast rows must use their paired foreground.
- Match menu and slash commands by glyph, not by assigning a separate
  hue to each. Reserve `Theme.workspaceInk` for headings and meaningful
  marks. Carry the glyph into its confirmation sheet: a branching line for
  a branch, a conversation for a new chat and a clock for rewind. A sheet
  title can carry an accent without repeating it in the menu. Use the
  dashboard for effort and sliders for model settings; don't accent the
  chevron that expands advanced fields.
- A conversation rename has the same pencil as its menu item, with
  the quieter context mark below it. For /compact put the title and
  usage in one row. Use the command's label and glyph. Let the title
  drag the sheet, not the passage or choices. Check a narrow host and
  double-click to recenter. Dismiss without starting a summary.
- At 800 × 560 with 28 px German text, check the buttons in /compact
  and /rewind against the host and the sheet. Scroll only the body.
  Show whole lines in the excerpt, then select text and Tab to Keep.
  The selection survives focus transfer, not dismissal. Reopen the same
  message after scrolling both views. Check both offsets and focus.
- Follow a branch from repository setup through history and remotes.
  Keep the branch sea green. Use blue for working changes and a jade
  check for staged ones, with selection carried by the surface. In
  history keep the repeated commit symbols neutral, even under the
  pointer. Use a separate check to distinguish the chosen revision from
  the row currently being browsed. In file history use the same comparison
  symbol on the pinned revision and its footer. A temporary check on the
  copy action must not replace the pin. Give long authors and timestamps
  separate space and keep the ID and pin in one compact group.
- In the workbench, preserve the drawing across toolbar, menu and tab.
  Keep blue views, green edits and warm searches distinct
  at one-pixel strokes. Repeated rows use quieter colors, not a disabled
  alpha. Check an idle toolbar first: unavailable SVGs at 45% still
  have recognizable silhouettes. Compare with enabled commands before
  adjusting the palette. Never recolor an icon to indicate hover.
- State is independent: pair status color with a distinct shape or word.
  Selection changes the surface, not the identity of an enabled symbol.
  Keep a visible keyboard cue and the high-contrast foreground rules.
  Verify the icon on the actual resting, hovered and selected surfaces.

Use `IconLabel` for small, non-interactive command or status glyphs in
dialog headings and footers. Keep the `QIcon` rather than only a rendered
pixmap. Repaint at the label's device pixel ratio when it changes. A
theme change must redraw the current glyph, not reopen the
window or replay the action. For changing status use `setIcon()`.
Check a Jump target and a changed status across all four themes; compare
with a freshly opened window, including System transitions. Leave
artwork, color swatches and already live item delegates alone.

On 2026-12-02 the user found the violet icons (the views' `#7A55C8` with its
lavender tint, beginning with the pseudocode window's braces) ugly, out of
keeping with the Visual Studio Code style and generic, as AI products look,
and asked for every icon of that style to go. The views and the settings,
whose indigo showed a periwinkle tint that read the same way on the dark menu,
took Visual Studio Code's own blue; the union among the type kinds takes the
edit green, apart from struct's blue, enum's orange and typedef's teal. Violet
and lavender stay out of the palette. Candidates compared on both menus: a
teal for the views folded the code views into the lists, so they share the
navigation blue.

On 2026-12-12 the user asked to try Visual Studio Code's icons in place of
NeverD's own. They approved Codicons, the icons of Visual Studio Code, and
found them monotonous in one neutral color: they asked for solid colors,
designed to suit each theme, Dark or Light. The workbench therefore bundles
Codicons (Microsoft, CC BY 4.0) and paints each in one color of its group
under the current theme. The copies are byte for byte upstream's, and
`resources/icons/README.md` names the release and its hashes. The license
ships beside the icons and *About NeverD* credits it, as CC BY 4.0 asks.

Use `Icon...` roles in `ChromeColors.def`. Assign exceptions once with
`NEVERD_ICON_TONE` in `IconSet.def`. On 2026-12-22 the user rejected both
a scatter of bright colors and a strip of gray-white controls. Back and
Forward keep navigation blue. Open, Folder and New Folder share `IconFolder`,
not Save's `IconFile` or the amber of `IconWarning`. Use `RowIconFolder`
in file lists and the places column. Copy and Refresh use edit green.
Zoom and Settings share a quieter steel blue.
Do not assign `IconForeground` to a known command to quiet it. Leave the
neutral fallback for unclassified art. Keep file types distinguishable in
the Harness tree, tabs and pickers. In standard themes an ordinary folder
must not look like a warning. Reserve rose for stopping or removing, not
for the action that starts work.

In the standard themes, lower chroma in OKLCH rather than fading strokes.
Use similar perceived lightness for the colored commands. In a dense list,
keep a repeated symbol a step quieter than the corresponding command without
changing its meaning. Keep language glyphs distinguishable. Check thin stems
on the actual fill, including hover and selection. Minimum contrast for
command icons: 4:1 on Light, 5.8:1 on Dark and 7:1 on
the high contrast themes on windows, toolbars, menus, lists and tabs, and 3.1:1,
4.2:1 and 5.5:1 on hover, selected and checked fills. Judge a change of color on
all four themes in a capture, the dark menu first, not by its hex value.
Keep both repeated and special icons in their own colors on selected rows.
In Light+ check the entry point in Exports and the selected command in the
palette: a white glyph vanishes on the pale selection. Leave plugin art
in its original colors.

Check adjacent destinations together, from the menu or command palette
through the toolbar to the open tabs. Reuse a destination's drawing and
never substitute a different accent for its hue. A supporting tool may
use neutral ink. Use `Representations.def` for the tab when a code view
changes representation. A run of folders for unrelated actions needs
different drawings, not a row of differently colored folders. Keep close
variants together (numeric bases, for example). On a crowded dialog, give
the main sections landmarks and leave the nested tabs and captions quiet.
Check the narrowest translated tab strip for newly hidden choices.

In a dialog caption, center the action glyph and title together. Leave out
the inherited application mark. Drop the glyph before shortening the text;
test a long translation and the mirrored caption. Keep thin strokes
legible when inactive. Use the same hue for a destination in the menu,
tab and dialog. Empty hints belong to the viewport, not the document.
Keep them in the UI font, outside selection and copying. Show a small
matching mark only when there is room.

Use the icon registry. Match the icon family across both columns: stroke
weight, corner treatment, apparent size, and color roles. A shared bounding box
alone does not guarantee equal visual weight.

Quick Start uses line glyphs drawn on a 24-pixel grid, without individual rounded
background tiles, beside outlined file icons. Keep them crisp at normal and
fractional DPI, as the next section describes. Tint only the inside of
the folded page, never the whole row. File labels must fit their outline,
including MACH, NDDB and WASM. In the File menu and file picker, use
`fileIconForName` for matching suffix hints, not Quick Start's format
probe. Use the warm database row glyph for saved projects, not the
  Pack command's color. Keep directories as folders, and unknown suffixes
  as plain files.
Never open a path just to draw a menu or enumerate a directory. Follow
`IconSet.def` for the source of each icon and its palette. Another third-party
icon set comes in only when the user asks for it, with its license, notice and
exact revision recorded as Codicons' are; never copy one merely to imitate an
IDE.

Every menu command shows an icon. `Actions.def` gives the table's commands
theirs and the appearance tests check them, so the gap opens where a window
makes commands of its own: the Plugins menu showed one icon on four entries
until the user asked for the other three. When a menu is built in code, give
each command its icon there and test that menu's own entries the same way.

Choosing a command's icon:

- Start from what the menu is about and mark the difference. Take the Codicon
  whose subject it is, unmodified, and record it in `IconSet.def` as
  `"Codicons: <name>"` with the group whose color it takes. Browse the
  release's `src/icons`, and draw an icon for NeverD only when none fits: a
  single path on the 16-pixel grid, recorded as `"NeverD: <what it shows>"`.
  An outlined operand glyph is `"JetBrains Mono NL: <text>"`. Name whose it is
  first; never call an icon original.
- A command that varies another keeps the subject of its icon and marks the
  difference, so the two stay apart in one menu: a repeat takes the history
  icon of the settings, and one level of a stack its own mark.
- Keep the subject whole and read it small. An icon shrunk under a corner
  badge loses its parts: a puzzle piece under a badge lost its right tab and
  read as a house.
- Choose the mark by what it could be mistaken for. Rows on a piece read as a
  list of plugins, which is the manager, and three bars as a hamburger menu.
- Give a command that is no variation its own motif in the group's color, so
  the entries of one menu stay apart at a glance.
- Compare candidates as Qt draws them: `QSvgRenderer` at 16 pixels in the
  group's colors on all four themes' menu backgrounds, enlarged pixel for
  pixel, beside the icons they will sit with, then at 24 and 32 pixels for 150%
  and 200%. The verdict is a capture of the real menu.
- A pane's tab keeps the icon it had; the request was the menu.

## Crisp lines on the pixel grid

The user reads a blurred thin stroke as a color problem. The Quick Start's blue
line glyphs looked heavy to the user because their 1.4-pixel strokes sat on
whole-pixel coordinates, so each stroke covered two pixels at about 70%; the
New glyph averaged `#4673A2` instead of its `#5DA9F6`. Snapping the strokes
fixed most of it, and a lighter icon blue did the rest. An audit of the whole
icon set then found the same fault in the file dialogs' icons and places pane,
the operand-type and function icons, the partly checked box, and the
navigation band's cursor.

- Draw every straight stroke where it covers whole pixels at the size the
  shape is drawn. A stroke at least 1 and under 2 pixels wide centers on a
  pixel center (`x.5`), a 2-pixel stroke centers on a pixel boundary, and the
  edge of a fill without a stroke lies on a pixel boundary. Curves and
  diagonals antialias anyway.
- Snap at the size Qt draws the asset: `IconSet.def` icons at 16 pixels
  (toolbars, menus, item views, file dialogs), Quick Start glyphs at 24, and
  style-sheet chrome at its subcontrol size (chevrons at 10, menu checks and
  check box marks at 14, toolbar grips at 6 by 16). A whole-number multiple
  keeps a snapped icon crisp, so message box icons, drawn at 32, stay crisp
  even where a 16-pixel source line is not. A size that is no whole multiple
  blurs any grid. Sizes that cannot be snapped, such as the 40-pixel drop
  glyph or a 150% scale, only need to stay no worse.
- Check the command palette beside Functions, then compare the file dialog's
  list, details, places, folder dropdown and filename completions. Fusion
  can give a plain list a 24-pixel icon where a tree uses 16. The workbench
  sets `PM_ListViewIconSize` to `kWorkbenchStyleSmallIconSize` in all four
  themes. Let ordinary lists inherit it. Honor explicit sizes and leave
  icon grids and Quick Start artwork alone. When `iconSize()` is unset, read
  the delegate's `decorationSize` and check the rendered rows. Do not force a
  fixed row height: larger fonts and other scripts still need room.
- A symmetric shape with a 1-pixel line on its axis cannot be both centered and
  crisp. Move it half a pixel off center, or give the axis line 2 pixels, in an
  icon drawn for NeverD. Codicons are kept as Microsoft publishes them, and the
  operand formats are outlines of a font's glyphs, whose stems do not lie on
  the pixel grid: `IconSet.def` records each such icon with
  `NEVERD_ICON_SOFT_LINE` and its reason, instead of the file being edited.
- In paint code, fill axis-aligned lines as whole-pixel `QRect`s, offset
  1-pixel pens by 0.5 in a `QRectF`, and round a computed position before
  drawing a thin line with antialiasing on, as the navigation band rounds its
  cursor. `GraphView` turns antialiasing off from 100% zoom up so node borders
  and edges stay sharp.
- In the dark theme, thin glyphs take a lighter tone than text of the same hue,
  as Visual Studio Code paints colored icons `#75BEFF` and links `#4DAAFC`.
  Judge a thin stroke's color in a capture at 100%, not by its hex value.
- `scripts/check_gui_icons.py` enforces these rules for every icon at its
  viewBox size, and the GUI workflow runs it. It reads the path geometry, so it
  sees inner lines over fills and ignores curves, whose extremes always
  antialias. `NEVERD_ICON_SOFT_LINE` in `IconSet.def` records an exception
  with its reason. To judge a single glyph, compare the share of its drawn
  pixels at full coverage in a capture before and after a change.

### Fractional display scales

Many Windows laptops run at 125%. There Qt places a child widget at a
fraction of a device pixel (a widget at logical x 26 starts at device 32.5)
and clips its painting to its sides rounded to the nearest pixel, half up. A
style sheet border is a 1.25-pixel antialiased rectangle at that fraction, so
it spreads over two pixels at partial strength, with a seam of the surface
between a rounded fill and its border at some offsets. Only the top edge of a
field looked sharp. Chrome boxes and hairlines do not have to look like this.

- Paint chrome boxes and hairlines through `DevicePixels` (`app/DevicePixels.h`):
  `paintDeviceBox` for a fill and border with round corners,
  `fillDeviceLine` for a separator, `paintDeviceSeparator` for a resize
  handle's hairline and highlight, and `DevicePixels::outline` for a pen
  outline such as a focus frame. It rounds each side to the nearest device
  pixel, as Qt rounds a widget's clip, so neighbors share their edges, and it
  draws a line as many whole device pixels as its scaled width holds, at
  least one, as a browser snaps a border. Where each logical pixel already
  covers whole device pixels (100%, 200%), it leaves the painter alone, so the
  output equals the style sheet's pixel for pixel;
  `AppearanceTests::deviceBoxesPaintAsStyleSheetsAtWholeScales` holds it to
  that.
- `WorkbenchStyle` paints the boxes the style sheet used to: fields, push and
  tool buttons, the combo box's list and the cards by object name, just
  before the widget paints (the application event filter's `QEvent::Paint`);
  check boxes, radio buttons and list items' boxes, group frames, menus,
  tooltips, headings, the status bar, splitter handles and menu separators
  through the primitives Qt hands to the base style; tabs whole. Their rules
  keep the box model with `border: 1px solid transparent`, or
  `border: 1px native` where Qt then delegates the box. The colors live in
  `WorkbenchStyle`'s face functions, with the state the style sheet's
  pseudo-states read (`paintedOption` asks the widget for its own option).
- Before moving a rule, read the cascade that applies to it, not the rule
  alone. `QAbstractScrollArea { border: none }` later in `theme.qss` takes the
  outline off text edits, so an editor shows an outline only with focus.
  `border: 1px native` with any `border-radius` becomes no border at all.
  Removing a widget's last `:hover` rule also drops the mouse tracking the
  style sheet turned on for it, which `QPushButton` needs to set its hover
  state, so `WorkbenchStyle::polish` turns it on. A rule that keeps a fill for
  boxes the style does not paint, such as the field rule's radius for
  read-only editors, must stay.
- For workbench docks, splitters and the focus sidebar, light the
  whole resize edge with `ResizeTrack`, from the first pixel to the last.
  Use square ends, not a short thumb that could be read as a scrollbar.
  Check the full window at a T-junction: the inactive line must not
  cut into the active one. Test after the first drag movement as well
  as on press: KDDockWidgets restacks dividers when they move.
  Keep the idle hairline, gutter and hit targets still. The standalone
  Harness sidebar has a separate short grip. On both, test a press at
  the ends, a reversal and a release outside. For Quick Start and
  divider feedback, allow at most 90 ms for a hover fade. Direct
  manipulation, high contrast and reduced motion should not wait for
  the fade.
- Qt passes the splitter, not the handle, as `CE_Splitter`'s widget; a
  default-constructed `QSizeF` is -1 by -1, not empty.
- A splitter between panes that hold controls needs a gutter. The theme's
  handle is a hairline, 1 pixel that Qt lets the pointer grab over 5, which
  suits panes that are surfaces, such as two tables. Binary comparison set a
  6-pixel handle to keep its combo boxes off the next pane, and the style
  filled all of it: a band of the fields' own gray that the "All functions"
  box ran into, with the next pane's title flush against it.
  `WorkbenchStyle` draws a handle's hairline along the middle of its room,
  under a centered, full-length bar during hover and drag, so a wider
  handle is a gutter: a layout's spacing on either side of the line
  (`kPaneGutter`). Across such a gutter, put what the panes show
  first on one row (the details' title on the inventory's filters' row), so
  the rows below start level.
- Verify at 125%, 150% and 175% with
  `AppearanceTests::controlsKeepTheirLinesOnDevicePixels`: render the window
  with `QWidget::render` into a `QImage` whose device pixel ratio is the scale,
  at four logical offsets so the box lands on each quarter pixel, and require
  every pixel on a line across the box to be the surface, the border or the
  fill. Then compare captures at 100% before and after the change pixel for
  pixel; any difference there is a regression or needs a reason.

## Languages and direction

The workbench speaks eleven languages, Arabic right to left, and switches
between them while it runs. A review on 2026-11-09 opened every dialog command
in every language and compared every text of the main window across them.

- Lay out geometry you place by hand left to right, then mirror it with
  `QStyle::visualRect(layoutDirection(), rect(), r)`. The title bar draws its
  own controls, so in Arabic it stayed left to right until `TitleBar::arrange`
  mirrored it: the window controls lead on the left, the icon and the menus
  on the right. In a painter on a right-to-left widget `Qt::AlignLeft` means
  the right edge unless it is combined with `Qt::AlignAbsolute`; that pushed
  the command center's file name out of its box.
- Wrap a path that stands in right-to-left text in `leftToRight()`
  (`BidiText.h`, a left-to-right isolate): a Unix path starts with a neutral
  slash, which otherwise takes the paragraph's direction and moves to the
  path's end, as Quick start's recent folder read "mnt/data/" in Arabic.
- Measure a `QMenuBar` from its items, not from its `sizeHint()`. Right to
  left, it mirrors its items within its current width before measuring them
  (`QMenuBarPrivate::calcActionRects` in Qt 6.8), so a bar sized from its own
  hint got two pixels and hid every menu (`menusWidth` in `TitleBar.cpp`).
- Set again, when the language changes, every text a view writes while it is
  built: labels, tooltips, placeholders, headings, combo box items, tab and
  menu titles. Use `keepTranslated(owner, apply)`, which runs `apply` now and
  on each `QEvent::LanguageChange`, or the view's own `changeEvent`. Without
  it a live switch left the Pathfinder, Local types, Type libraries, Analysis
  queries, MCP connections and plugin panes, and the Plugins menu, in the
  language they started in. A widget another library builds needs the same:
  the docking title bar's buttons and `QTabBar`'s close buttons word their
  tooltips only as they are built.
- Put every translatable string in every catalog, the strings of `.def`
  tables and of libraries that ship no catalog included. The unwind dialog's
  21 strings, kept in `UnwindInfo.def`, were in no catalog, so the dialog was
  English in every language; the docking library's tooltips translate under
  its own contexts, `KDDockWidgets::QtWidgets::TitleBar` and
  `KDDockWidgets::Core::TitleBar`. Qt's own dialogs and key names use the
  `qtbase_<language>.qm` Qt ships. `LanguageSwitchTests` checks a few
  strings of each such source.
- The worker and the screen serve different readers. Translate a known
  refusal at its display site, including disabled menu rows, preview text
  and the output window. An English error arriving as data is invisible
  to `lupdate` without an explicit key. Match the complete message for
  the operation, bind addresses, counts and paths as values and leave
  unfamiliar diagnostics and compiler output alone. Never drive an action
  from the translation. Switch languages with a refusal visible: the
  explanation should change without another request or enabling Apply.
  Check both the worker's output line and the child window's own failure
  callback. A view with its own status label can bypass Output. Keep the
  raw reply available to clients, and test a known message, a longer
  message that starts the same way and an unknown path in the same locale.
- Show support levels and report explanations in the interface language.
  Keep the original value available on hover and searchable alongside the
  translation. Leave profile names, instruction IDs and test paths literal.
  Changing language must not alter the report or its selected dimensions.

## Plugin views and the Agent

NeverD Agent (a standalone Qt Quick window and an in-process workbench chat)
was reviewed against the workbench on 2026-11-14 with real binaries and the
real engine. These rules hold for it and for any view a plugin floats over
the workbench.

- A component's views live as long as what its module keeps below the
  activation's lifetime. The host hides a closing component's views and
  destroys them with the binding, after the module's own objects, never a
  turn of the event loop before: an object that watches its views, as the
  Agent's button follows the workbench's size, would meet a view already
  gone. That gap crashed the workbench when a file opened while its window
  was still taking its size.
- In standalone Harness, dropping an object changes the visible selection
  and its query together. A late format probe must not select the first file
  again. Give each readable inventory row an explicit drill-down action;
  a user should not need to transcribe a member or function number.
- Don't hide compact chat or acknowledge navigation before a different
  archive member has loaded and the exact cited row is visible. On failure
  keep the preview, reading position and draft available. Try another
  document with the same filename, then a return to the first document.
- Offer Quote and Ask separately next to the selected passage. Neither
  selection nor preview sends text to the model. In compact chat use the
  inline shelf, not another window; in standalone use the existing side
  panel. Keep the main caret, draft and scope. Test a duplicate phrase,
  a changed answer version, an unfinished question and Escape. Returning
  to a passage should mark its exact occurrence or show the saved excerpt
  when it cannot be resolved; never highlight a guess.
- Keep an empty follow-up shelf just tall enough for its source, short
  explanation and input. Use a shallow paper layer, quiet explanatory ink
  and one navigation accent on the source, not a dark well or an extra
  full-width button. Reserve a stable split while answers stream. Check
  both high-contrast themes, RTL, wrapped text and keyboard focus.
- Keep cross-chat lookup in the conversation map or the compact inline
  picker. Give each result a readable match reason, not a raw capture.
  Check the empty original session key, repeated references, multiple
  files with an equal address, and Escape. A hover, scope change or query
  must not switch chats. Activate a row explicitly to reveal its question.
- A citation in compact chat opens one read-only shelf above the composer.
  Mark only the clicked link. Keep the excerpt and the draft visible without
  resizing or moving a detached window. Test a second link, Esc, a saved
  conversation and a stale live session. Only explicit, verified navigation
  hands focus to the workbench; reuse the launcher for the return trip.
- **Ask Agent** (询问 Agent) is an action. Keep **NeverD Harness** as
  the product and chat title. Reuse the action name on its first-use
  card, tooltip, accessible label and visibility menu, including the
  recovery hint. Check name and shortcut after hiding and restoring it.
  The workbench launcher has one surface. In the everyday themes mix
  the neutral menu and text roles. Reserve navigation ink for the same
  16-unit Microsoft `comment` as the standalone chat.
  Leave 7 pixels before the label. No blue plate or nested disc. Keep a
  44-pixel or taller target even when the face is slimmer. The docked form
  keeps just the glyph; a progress arc and unread dot must still fit.
- Hover and press change the fill, not the geometry. The open button is a
  checked toggle; let the panel keep the accent. Preserve the keyboard
  focus ring for Tab, not automatic window activation. In high contrast
  keep an explicit edge and the
  `ToolButtonChecked` face. Check normal, hover, open, Tab, dock, reset,
  hide and shortcut access. Inspect the actual mixed Chinese/Latin label
  at desktop and Retina scale.
- Give the compact chat a real window escape, not just a draggable
  overlay clamped to the workbench. Test a full-size card, pull past
  the host edge, move across the desktop, close/reopen, lend the view to
  focus mode, return and reset. Keep the same draft, process and stream.
  Leave the title grabbable between its grip and four quiet commands.
  Check the pointer offset during a slow pull across the reserved
  footer, including a host layout between moves. Snap only on release.
  A temporary host clamp is not a new preferred size. Fit activity and
  long drafts inside the card; never let a reply resize the window or
  squeeze the Stop control.
- Show a submitted message in the same input event, not after disk,
  process or network I/O. Use a quiet local sending state, not simulated
  model output. Reconcile the same row with the receipt, restore a rejected
  draft and keep its original chat identity. Test a delayed local receipt,
  a held model response and an explicit stop separately. Never infer task
  state from the words in the conversation.
- Keep the mount for lifetime, but use a regular frameless window for a
  detached chat. On macOS Qt can skip a `Qt::Tool` when attaching a sheet:
  even with the right widget parent, Cancel can sit behind a blocked chat.
  Don't use always-on-top. Check the native transient parent and hit-test
  Cancel after moving, returning and reopening. Try both a history question
  and a file dialog. Hiding the chat must not leave a modal child behind.
  For a host-provided preview, identify the requesting surface rather than
  trusting keyboard focus while a menu closes.
- Use the question as the title of a compact chat confirmation. Keep a
  real window-modal dialog, but avoid a second workbench frame inside a
  native sheet. Paint an opaque window surface with a single device-pixel
  edge, rounded corners and no shadow gutter. Retain the stronger stroke
  in high contrast. Inspect the straight edges at 1×, 125% and 2×.
  Check Cancel, Esc and the corner close button. Tab should reveal one
  focus ring following the button, not a second square outline underneath.
- Keep New, History, More and Close in the heading. Use a horizontal
  ellipsis for secondary actions. Group reading and export above settings,
  then put detach/return and reset last. Show only one window direction;
  returning to the workbench is not resetting placement. Leave the transfer
  arrow in the composer next to its context. Test opening the menu twice:
  no orphan submenus, stale state or changes to the draft.
- Use the workbench's caption Close on the card and its confirmation
  sheets, embedded or floating. Mark custom caption tools as
  `windowControl` to avoid a second toolbar wash. Only a window's Close
  gets the rose hover and press roles; inline cancel and remove stay
  neutral. A hidden window need not receive Leave. Click Close, reopen
  using Ask Agent and verify the cross is idle both in and out of the
  workbench. Keep New blue. The History clock and More stay neutral.
  Give the model sliders their settings blue, not the label or arrow.
  Keep the button pressed while its menu is visible, not while a request
  is pending.
  Dismiss with Escape and move the pointer off the button. Compare
  keyboard focus, hover and press without relying on a hue change.
  Keep the 36 px Close target; at the shortest height, leave room for a
  round Stop and a scrolling draft while the queue actions are visible.
  Let the workbench draw menu rows so check marks do not replace icons.
- Match the compact chat's commands across History, its row menu, More,
  the model menu and `/`. Use the host's quieter row inks for navigation,
  editing, lookup and archives. Leave routine copy, font, keyboard and
  reset tools neutral. Check a populated menu, not just an empty chat.
  Distinguish search, next and previous chat by shape even without color.
  Align labels across shortcuts and keep the keyboard target visible
  while another row is hovered. Mirror its marker in RTL. Pressing Up
  at the top of an incomplete command must not arm Enter to execute it.
- Check compact commands during loading, in an empty chat, after a
  response and during a run. Show why Rewind is unavailable instead
  of dropping it from search. Keep Goal and Advisor in the panel with
  their own editable fields and explicit confirmation. Escape returns
  to the same draft. Check a long translated goal, a narrow panel and
  both reading directions; actions stay reachable as the form scrolls.
- A push button with a complete local fill, focus stroke and radius can
  set `customButtonFace` to omit the workbench plate below it. Check
  the first-use hint and both prompt scopes. A flat button alone can
  still show the host's smaller corners when checked or in high contrast.
- Keep the model ID editable. Fetch only on explicit disclosure. Search
  IDs and family names without borrowing the message draft. Track the
  highlighted ID as results arrive; keep the trailing check on the staged
  value. Escape closes the list before the editor. Preview compatible
  effort choices before applying the pair, keeping Auto distinct from
  inheritance. Test cancellation, failed refresh, narrow RTL and a detached
  window. Match `/effort` options to the same levels and translated labels.
- Use the same titles, shortcut spellings and rendered Markdown as the
  full chat. Keep history, queue and private settings in their own scope.
  The command picker floats above the composer, which stays put. Hide an
  obstructed welcome message, never half-cover it. Test an empty input,
  selected draft, IME preedit, code block, RTL and a short, narrow panel.
  In both the question and instructions, the first composing syllable
  replaces the hint before any text commits. Cancel brings the hint back;
  accepting a candidate must not submit the question.
- Match a shortcut exactly in native and portable notation. A focused
  chat can own Save for draft exchange, but the host must still own Save
  outside the panel. Make empty-input reading keys discoverable without
  taking caret keys away from a nonempty draft. Check that selected text
  starts Find on the occurrence the reader was looking at.
- In the workbench, show Restore draft beside the current selection only
  while text is set aside. Change it to Swap drafts when typing again.
  Keep the full caption when space permits. Slash completion consumes
  its input, unlike a menu action; never stash a command as its own draft.
  The swap slot stays in memory. A local copy needs an explicit save,
  separate from swap and send. Restore just text and cursor, with context
  off. Append as one undoable edit if there is text in the editor.
- The compact chat belongs to the workbench. On graphite, use its
  `Window` behind messages, with neutral ink steps for the
  composer and questions. Use the native Base on light and both
  high-contrast themes. Compact commands can rise to the text ink on
  interaction. Give the three suggested questions muted type marks;
  keep repeated message tools neutral, with a check for success.
  Reveal the trailing chevron without moving the words. Skip
  fades on keyboard focus, reduced motion and high contrast.
- Standalone `Theme.readingPalette` is the reference for code, links and
  passage selection. Keep both selection colors native in high contrast.
  Check a live theme switch with text selected: preserve the selection
  and draft while refreshing prose, controls, and the opaque card.
- A detour should have a way back. Remember the original text position
  rather than a scrollbar percentage across a log, heading and zoom
  change. Clear the destination on chat switch. Collapse empty execution
  controls and size filtered logs for the rows still visible.
- Preserve the chat's opaque reading surface when it becomes a tool
  window. Don't turn on `WA_TranslucentBackground` as a mounted card
  changes roles: its styled fill can vanish and stay missing on return.
  Grab the card itself and check alpha 255 and the reading surface at the
  title, empty body edges and footer, not just the solid input. Check a
  saved detached launch, resizing, focus mode and docking in each theme.
- New chat is a new conversation, not an empty transcript. Keep unsent
  text with its chat. Editing and searching need local Escape behavior;
  distinguish Save from Send by shape and wording. Test both actions
  against a mock provider and check that edits never call it.
- Distinguish reading saved evidence from opening a live window. Show
  cross-reference rows as selectable text with the address, kind and
  location in a narrow rail. Hover the pair as one row without stealing a
  text drag. Keep the local range and page arrows outside the scroller and
  separate from requests for server pages. Check that *both* arrows stay
  put across a digit change at fractional scale, also in RTL. Test both
  ends and switch to raw data and back with an edited query. A local X
  must not steal the x in 0x or an editor shortcut. Verify the workbench
  destination against the saved record, never an unsent address field.
- In the workbench composer, the selection is not permission to send or
  transfer. Keep transfer distinct from the up arrow. Use the standalone
  model settings dialog; no second connection form. Show only the model
  name and choices the runtime advertises. Label unknown effort as a
  command, not an assertion that Auto is selected. Test the actual next
  request against a local fixture and verify the workspace file did not
  change. A context ring needs actual usage and a readable text equivalent.
- For scoped prompts, use the editor heading as the picker. Leave a sole
  name as text. When there are choices, use a quiet chevron and a searchable
  menu. In Conversation, put the project before the title and use the
  switcher's numbering for duplicate titles. Preview both the inheritance
  chain and the selected destination, not a copy of the parent's text in
  the child. Append by default; make replacement explicit and reset only
  the selected layer. Test cancel and undo, including the switch.
- A prompt target is not a chat visit. Right-click an inactive project
  or its original conversation (empty ID) and enter the same editor
  directly. Neither opening the menu nor saving may switch chats or
  disturb the composer. Change two targets, switch back, and check
  that Save includes both while Cancel discards both. Archive one
  before saving: the other edit must not be partially applied.
- Let a floating entry button take focus by Tab only (`Qt::TabFocus`). A
  click that moved focus onto it made the panel record the button as the
  view to return to, so Escape left the keyboard on the button instead of
  the listing being read.
- Keep floating views off the command line along the foot of the workbench,
  under either bottom corner: mirrored, the command field does not reach the
  right edge, so test the row's width, not its right edge.
- Make a floating panel a window a person places: it moves by its title (a
  six-dot grip says so) and resizes by its edges, as VS Code moves its quick
  input. It opens at the golden section across the workbench, with the smaller
  golden part of the free width (0.382, `2 - std::numbers::phi` in
  `HarnessUiPlugin.cpp`) before it on the side a line starts from: left of the
  middle in a left-to-right language, right of it in Arabic. In a 1000 by 700
  workbench it stands at (168, 30) before the host clamps it. The corner
  beside the entry button read worse than the middle, and on 2026-11-15
  the user asked for the golden section, further left (SKILL.md section
  1.9). Center vertically, then let the workbench keep the card
  clear of its toolbars and command line. It remembers its share of the
  free space when the host resizes. Within 20 logical pixels of rest,
  snap on that axis. First open and double-click reset use 560 by 640
  logical pixels. A smaller host constrains the visible card, never its
  chosen size. Preserve a user's explicit resize. In a small workbench the
  panel may cover the entry button, so it closes by its own button and Escape
  too. It stays open until closed, without a hover preview or a pin, and
  closing gives the keyboard back to the view that had it.
- Known limit of that place: the share is of the whole workbench, while the
  host keeps views inside the dock area, between the toolbars and the
  command line. A panel let go exactly at the dock area's top edge left it
  when the workbench grew from 864 to 1000 pixels high (54 pixels down); a
  panel dragged past an edge, or left where it opens, held its place.
- Take plugin views along into focus mode. Focus mode (F pressed three times
  in an analysis view) floats the disassembly, the pseudocode and the output
  into a maximized workspace over the workbench, and the Ask Agent button and
  the conversation stayed behind it, so the Agent looked gone there. The
  workbench now lends that workspace every plugin view
  (`GuiPluginUiHost::lendViews`): each moves there shown or hidden, at the
  same corner and share, clear of the workspace's command line, and the
  workspace's window takes the plugins' menu shortcuts, such as Ctrl+Alt+I,
  which otherwise belong only to the workbench's menu bar. Leaving focus mode
  returns them before the old layout is restored; a workspace that goes away
  by any other path returns them from its `destroyed()` signal. A view placed
  as a share of its parent places itself again on `QEvent::ParentChange`.
  Treat the workspace's initial code preview as content, not a request to
  activate a window: it can arrive after someone started typing in chat or
  even after the layout was restored. Exercise both cases during a pending
  jump. A maximized window can still have its old size; measure the command
  row and the chat in the same layout pass, not across a resize.
  Known limit: in a right-to-left language the button sits at the bottom-left
  corner, where the focus workspace's Functions sidebar also opens.
- Show a view's mark once. The empty conversation's welcome carries the
  Agent's mark, so the panel's title is the grip and the name alone; a
  second, smaller mark beside the title repeated it a few lines above.
- Explain a new entry once, beside it, in a small card with one button, as
  Fluent teaches a new entry point.
- Keep the introduction centered, with a navigation-colored mark in a
  52 px slot, a heading one step above the title, and a description no
  wider than about 56 average characters. Just above the input, use quiet
  full-width starter rows, not three outlined buttons. Collapse the mark,
  then the description and heading, as space runs out. Keep the questions
  accessible on a short screen.
- Make the composer one surface. Use a small change in fill on focus, a
  faint edge on white and the native focus line in high contrast. Keep
  context above the text and model, reasoning and Send in the footer. One
  chip names the attached context; its cross leaves it out, and a plus
  brings it back. Without a binary, give the full row to an open-file hint,
  hide the starters and transfer arrow, and disable Send. A placeholder
  alone left a disabled Send unexplained once typing hid it.
- Change the theme while the panel is open, not just before startup.
  Check that the title, paper, prompt, conversation, search and execution
  rows change together. Repainting must not reset the selected command,
  text selection, scope or pending system prompt.
- Type prose in the interface font. The workbench's text fields type in the
  code font (`theme.qss`), so a chat prompt sets the interface font in its
  own sheet, as VS Code's chat input uses the interface font. Grow a prompt
  with its lines, two to eight here, and measure the laid-out lines: a
  Chinese line among Latin text is taller than the font's line, and
  `QPlainTextEdit` scrolls unless a pixel is left below its bottom margin.
- To put a text field inside a box of your own, let the field paint the
  box's fill over its whole frame when its paint event arrives. The
  workbench paints a face on editable fields (`fieldFace`) just before
  the field paints, regardless of its style sheet. A transparent viewport
  and scroll bar would show that face inside the chat composer, even the
  second outline in high contrast. Keep one surface and one focus cue.
- Distinguish a chip from the input with one more step of neutral fill.
  Reserve outlines for keyboard focus and high contrast. Use a bookmark
  to set text aside in memory and a disk to save it locally. They are not
  the same action, even if the user has only one active conversation.
- Show code in a plugin view in the workbench's code font
  (`AppearanceContext::codeFont`). Markdown asks for a generic monospace
  family that the workbench process does not resolve, and the workbench's
  own fallbacks for digits and punctuation then mixed two fonts in one code
  line, which read as letter-spaced text. Wrap long code lines in a narrow
  panel instead of scrolling the whole message sideways.
- A Qt Quick window follows the same rules as the workbench's widgets:
  colors from `ChromeColors.def` in all four columns, push and main faces
  outlined in the high contrast themes (their fills equal the window there),
  a modal dim that leaves the frame's shadow band alone, right-to-left by
  `LayoutMirroring` set on the window's root item (dialogs and menus live in
  the overlay, outside any content item), and glyphs that point along the
  reading direction turned around in Arabic.
- Size tabs and choosers to their text, and let a hint give way when it and
  its neighbor do not both fit: German cut a fixed 56-pixel tab and a
  150-pixel scope chooser. Keep line breaks out of the middle of a sentence
  in a source string; English then broke a hint after "research,".
- The Agent and its CLI read the workbench's language and theme from the
  workbench's own settings, and read them again when the Agent window becomes
  active, so a choice made in the workbench is the Agent's too.

### The Harness window

- In **Add analysis context**, give each attachment its own full-width
  target. Keep a long filename legible at both ends. On keyboard focus
  show the basename above its folder, without the translated command in
  the path. Keep the action in the accessible name. Narrow only the
  width. Wrapped labels above it must not push the focus out of view.

- Use Microsoft `chrome-close` on the caption in Widgets and Quick, not two
  intersecting pen strokes. Keep the 16-unit source grid. In Quick size
  all four caption glyphs, including restore, to 14 logical pixels. Center
  them inside the same hit area on both the main and settings windows.
  Use `close` on compact Quick tabs and chips. Leave hover rose and
  resting ink to the caption roles. Do not color every Harness action like a
  workbench command. Use one quiet foreground and a clear selection, with a
  focus outline in high contrast. Name each upstream SVG in `ui/Codicons.js`
  and ship its CC BY notice with standalone packages.
- Measure from the visible edge, excluding the restored window's shadow.
  Keep the project brand, conversation title, tools and both pages' window
  controls on one center line. In Quick start with a 36 px strip, not a
  54 px strip with individually shifted icons. Grow it as a unit for larger
  fonts. A 36 px caption target centers the same 24 px face as Project files.
  Inset the **background**, not the hit area. Keep the resize band outside
  the painted face (6 px at the caption, 8 px elsewhere) in both Widgets and
  Quick. Center the glyph, hover, press and keyboard ring together. Don't
  shrink list rows, chips, Send or Jump to latest.
  Check dragging bare title space, edge resizing, both contrast themes and RTL.
- Fit the compact side panel beside the conversation before floating it.
  Count the divider and the projects pane only while visible. Never use
  the current drag widths to decide whether to dock: docking constrains
  those widths. At 980 px check both Send buttons, then hide and restore
  projects at 900 px and widen the window to check saved widths.
- Keep the projects switch in the same leading corner when its pane folds.
  Hide the divider with the list. Preserve the resized width, disclosure
  state, draft and the opposite pane. Check pointer and keyboard toggling
  from a focused composer. Give the session priority when the full project
  path won't fit, with the full title in a plain-text hover hint.
- Give the toggle the only icon in the project heading. Align the product
  name with the labels below, shorten it to Harness before eliding and never
  add a second title row. Keep the color logo out of the caption. On the
  opposite side, keep Goal a bookmark at every width. Match the other tools
  in hit area and hover face. Keep the localized name, hint, keyboard focus
  and active state; don't let a label appear when the window grows.
- In the main input, use physical Control+Tab and Control+Shift+Tab to cycle
  visible project conversations in sidebar order. Test both directions with
  projects hidden, an archived chat, the original empty session id and
  unsent drafts. Don't take Tab from completion or interrupt composition.
  Restore saved text in both composers without interpreting a final `@`
  as a newly typed context request. Put the caret after a restored draft;
  a repeat notification with the same text must not move it or clear a
  selection.
- Stash and restore are not recall, resend or recovery of a broken reply.
  Give each main and side chat one durable slot. Exchange text verbatim,
  UTF-16 caret and explicit context references as a unit. Verify that a
  second draft trades places with the first, even when only an attachment
  occupies one side. Never overwrite on failure. Test Ctrl/⌘+S in the editor,
  the context menu, the visible Restore/Swap button, restart, emoji and a
  literal trailing @. Keep IME input, queue, model requests and other chats
  out of it. The switcher takes a flag for a main draft, never its contents;
  read the active editor's optimistic state when opening the switcher.
- The current object and the current chat can stay selected together.
  Use the same `Theme.rowSelected` and `Theme.rowSelectedText` pair for
  both. In regular themes keep color on the small glyphs, not on two
  full-width backgrounds. Check the composited fill over the actual
  sidebar. A held row keeps its hover or selected fill. Switch directly on
  selection: animating from a translucent hover to opaque paper can flash
  brighter than either endpoint. Test General → Appearance, press Appearance
  again, then try a project row. Preserve the keyboard focus outline and
  high-contrast edges.
- Keep project files distinct from conversations. Ctrl+P (⌘P on Mac)
  searches a snapshot of listed paths, including expanded folders. Match
  the exact path, not the visible basename. Keep the folder legible next
  to duplicate names and the selected row neutral. Reveal a newly opened
  file in a visible tree without taking focus from the text. Afterward,
  let the reader scroll away. Test a keyboard choice beyond the visible rows.
  Don't repeat identical display names or reserve a check column when
  there is no checked result.
  Wrap long empty-state instructions. A button with an elided caption
  needs the full tooltip even when the hint and caption are identical.
- Give file previews a single heading. Keep Back at the leading edge;
  preserve the filename before the Attach caption. Copy the original
  source but find words in the visible document. Never show speaker
  filters for a file. Esc cancels Find and returns to the previous scroll
  position. Esc again returns to the draft, without attaching or sending.
  Check a long file, a narrow floating files pane, RTL, both high contrast
  themes and a side draft. Do not mirror a directional Codicon twice.
- Color file previews and known reply fences with the same lexical roles.
  Detect from the listed name only in the tree; inspect the prefix of the
  already-opened text in the preview. Keep an explicit, searchable language
  mode beside Copy, collapsing to the code icon before crowding the path.
  Unknown extensions get generic code; offer plain text and return to
  automatic detection on the next file. Never execute a file to classify it.
  Inspect multiline strings and comments, mixed HTML/CSS/script, and Qt
  translation XML versus TypeScript (both use .ts). For a minified run,
  allow character wrapping before layout and until the old document has
  been replaced. Read to the end, copy, switch to a normal file, then close.
  A fast tokenizer does not prove the wrapped Qt Quick view is responsive.
- Number logical lines outside the document. Use laid-out block positions
  for the visible range only. Click a number to select the source, not
  its label or its trailing line break. Shift-click in both directions.
  Check a short file followed by a long one, a wrapped line, a scrolled
  selection, a font or theme change, and literal markup. Switching between
  code languages must not move the reader. Switching between rendered
  Markdown and raw source changes the coordinate system; clear old hits.
- For a single-purpose sheet, use a title close target with the same
  inset hover as the host caption. Avoid a second footer just for Close.
  Keep real choices (Cancel, Save, Discard) grouped at the trailing edge.
  Check the first editable field, not just the focus of the dialog. Test
  Enter between fields and Escape back to the draft. Enter must not
  create a project while the user is still entering the folder.
- Use the same listed paths, line, line:column and range syntax for
  reading and editing. Try a literal filename ending in a colon and
  digits first. Use one-based UTF-16 positions at grapheme boundaries,
  never wrapped rows or displayed Markdown offsets. Check a combined
  character, a very long line, a blank line and a reversed selection.
  Carry the location through the pencil and Quick Open. Resize a rail
  during the jump: reveal the destination again after rewrap, but never
  pull a reader back after a scroll. Preserve the selection during live
  preview. Esc restores both axes. Horizontal scrolling moves text,
  never the gutter. Copy the relative location without bidi controls.
  Attaching an excerpt only updates the draft.
- Keep file, folder and save dialogs inside the Harness window. Use the
  same sheet heading, small actions, quiet selection and themed focus
  outlines as other forms. Show hidden files only on request. Test
  multi-selection, punctuation, long paths, folder creation and decline
  of overwrite. A picker returns a path, not permission to replace data.
  Check nested Esc and Ctrl+L against an editor or a settings sheet.
  Check the picker title with a real drag, not a direct property write.
  Keep it reachable through edge resize, maximize, restore and host resize.
  Share the shell caption controls, including Close's hover and press colors.
  Collapse earlier folders into a menu before shortening the final name.
  Pasting a file path into the address field should reveal its folder and
  name, not accept or write.
  A macOS `.app` is selectable as a unit in the workbench picker only;
  keep ordinary directory traversal in the other pickers.
- On titled forms, use SheetDialog. Position against the overlay, not the
  moving item. Dragging anywhere on the heading, including the glyph,
  should move the sheet, not its owner. Keep Close, field selection and
  the scroll bar out of the drag region. Clamp the whole form when the host
  shrinks, preserve the chosen position on restore and recenter on a title
  double-click or a fresh open. Test both directions and a large font.
- Match the workbench's folder inks in Harness. Use the stronger ink
  for headings and the active project, not the Open command. Folding changes
  the drawing (`folder` to `open`), not the hue. Check collapsed, expanded
  and selected rows on both rails and in the picker. Keep text ink in
  high contrast. Leave draft markers, alerts and Git status alone.
- In Files keep the 14 px glyphs for the editor, Git, search, refresh
  and tree entries. Group the four tools in a zero-spacing row with
  `ActionButton.groupedTool`. Their 28 px wide targets meet and keep
  the full row height. The 24 px hover faces stay 4 px apart. A 34 px
  square plus a 4 px layout gap had left the same glyphs 38 px apart.
  Put breathing room beside the title, not between the tools. Check
  the centers at 332 px and a long title at 312 px, then hover across
  all four. Leave the tree row, tab and caption targets alone.
- Use the same rhythm within the Git and side chat action groups and
  on each side of the path in the Harness picker. Use the same neutral
  actions for both. Mirror the layout and check a larger font without
  widening the strip.
- In the editor accent only the active destination: wheat for Files or
  teal for Git. Leave the other command neutral. On the
  setup page align the project title with the path, without a second
  folder. A click selects the Git tab rather than focusing Trust. Check
  that Ctrl+Shift+G still places visible keyboard focus on Trust even
  immediately after a click. Neither route grants trust.
- Use the bundled Seti file icons in Harness. Pass the original path to
  `Theme.fileGlyph`, not an elided title, a path with a line number or
  a label with a dirty marker. Match names before compound suffixes
  (`README.md`, `sample.spec.ts`), then language and the default file.
  Do not read a file or create a document just to choose its icon.
  Keep Codicons for folders, commands, diffs and Git status. Update the
  Seti assets through `scripts/import_harness_seti.py`, including the
  source revision and notices when upgrading. Where Seti has no match,
  reuse the bundled desktop and single-diff Codicons for QML and patches.
  Verify the reader's canonical language IDs independently of suffixes:
  an extensionless file may have a language only after opening it.
- Tint the file shape, never the name or selection. Check C++ blue,
  Python jade, Markdown violet and JSON sand side by side on both papers.
  Distinguish C from C++ and C#, Java from Kotlin and Swift from Rust.
  Keep configuration gears quieter. A language family is not a new
  button, field or selection color.
  Hover and selection must not wash out the ink. Use row text on both
  high-contrast selections. Check a mixed-case extension, an unknown file,
  a path with a line number, and a long right-to-left row.
- Open manual editing explicitly, not on a preview click. Preserve the
  chat draft, distinguish dirty tabs from the active one, and keep the
  same syntax palette without putting formatting in undo history.
  Guard Back, closing a tab and closing the window. A save conflict
  keeps the editor and its edits available. Test undo after replacing all,
  BOM and line-ending preservation, a changed file and a new-file collision.
  Test tab overflow at large text sizes. Check horizontal clipping of
  glyphs at both edges and cycle through the diff as well as file tabs.
  A lone file sits flush with the canvas. For several tabs, inset one
  neutral face around the active label and close action, like sidebar
  tabs. Keep both targets separate. No raised tab or coloured top rule.
- In an editor close or reload dialog, limit the height, not the number
  of paths. Show up to six rows before scrolling, fewer on a short screen.
  Pair each format glyph and filename with its quieter parent directory.
  Reveal a truncated path on hover and keyboard focus. Use the mirrored
  scrollbar gutter and clip software glyphs at both edges. With duplicate
  names, check the first and last rows using Home and End, the selected
  foreground in high contrast, and the buttons below the list. In the
  tab menu, keep edit, navigation, history and close commands neutral.
- Make right-click and the menu key act on the indicated tab, not
  necessarily the active one. Middle-click uses the ordinary close guard.
  Offer Reopen even after the last tab closes. Remember locations within
  one workspace only; do not cache closed text, discarded new files or
  historical patches. Reread through the usual file checks and clamp
  the old column to a grapheme boundary. Leave the selection empty.
  Use the same scene-coordinate grip in the editor and main window.
  Double-click resets only the active pane. Check Files, Git and Files
  again at a smaller host size, in both layout directions. Narrow the
  rail at large type: keep room for filenames and let Git actions flow
  below the branch rather than squeezing out its name.
- Separate live file locations from closed-file recovery. Record a jump
  only after parsing its target. Use a live document cursor for the
  anchor and focus; keep the viewport, not an undo stack or text copy.
  Test a reverse selection, an insertion above it, horizontal scroll,
  a failed jump, a new branch after Back, closing other tabs and reload.
  If closing a tab already returned to the previous stop, the first
  Back should reach the next distinct location. Respect a reader who
  scrolled the caret off screen.
  A transient diff is not an editable destination. A modal picker, input
  method or history search must not send its keys through to the editor.
- Group Find and Replace on the same leading and trailing edges. Show
  whole-word and selection scope as options, not modes of the entire
  editor. Check several options together next to Replace. Reuse the
  neutral checked face and a brighter glyph, never a blue tint or a
  permanent border. Keep a neutral ring for keyboard focus and respect
  high-contrast edges. Keep both ends of the original selection when a
  match becomes selected. Deleting the last match must not widen the
  search. Check identifier boundaries,
  non-breaking spaces, one undo, closing Find and reopening it.
- Separate saved changes from staged ones. Git is a user action in a
  trusted project, not a side effect of browsing. Show the branch, the
  diff side and the exact staged list before committing. Test a file in
  both lists, refresh after external re-staging, and confirm no automatic
  push. Test moving and duplicating a reverse selection as one undo each.
  Keep line editing scoped to editable text, not Find, an input method
  or a dialog. Test an indented insertion without splitting the line and
  one undo after deleting a reverse selection at the end of the file.
  Stage and unstage the second hunk after a line-count change in the first,
  then inspect the index and working file separately. Never show saved
  gutter marks on unsaved text or treat a staged line as a working line.
  Show a reviewed block beside the saved line on request, not on hover.
  Keep the numbers and diff tints outside the copied patch. Check a mark
  deep in a long block, previous/next across both ends, Esc back to the
  insertion point and Enter into that exact diff. Never fetch or stage
  from a preview. Close it when the anchor scrolls out of view or the
  snapshot ceases to apply.
  A path filter changes the view, not the commit set. Differentiate no
  matches from a clean tree. Check the entire staged list under an empty
  filter result. Escape must close the filter before the editor.
  In split review, align old and new rows on one scroll position. Blank
  spacers are not file lines. Retain the raw patch row on each side and
  stage only from the reviewed patch. Test two unequal runs, CRLF, a
  missing final newline, a combining mark and navigation from a header.
  Tint the changed characters without underlining or obscuring syntax.
  A nonempty selection replaces the block action. Mark both halves of a
  replacement and count them once, even if only one side was selected.
  Select only context or headers and press the shortcut: no index change.
  Recheck the reviewed patch before writing. Inspect raw bytes after both
  directions, including an addition after a missing final newline.
  Keep a commit subject and optional body editable alongside the complete
  staged list. Cancel, reopen and commit: the description must survive
  review, but must not leak into the next commit or another project.
  Include one taller fallback font on just one side. Check the last
  unchanged row stays aligned after a font change and a hunk jump. Close
  the split while a scroll update is pending. Git is separate from
  investigation proposals and AI permissions.
- Let a trusted tree show the existing status snapshot. Keep staged and
  working markers independently actionable on the same path. Do not
  run Git per visible row or while someone just browses a project. Keep
  the filename target separate from both markers. Verify the glyphs
  against Harness's own Codicons role list, not the workbench registry.
- Distinguish a branch log from the literal history of a file. Filter
  before paging. Search a literal subject, body or author across all
  pages, not by mutating the visible list. Keep draft and submitted
  queries distinct. Check punctuation, an empty result, clearing with Esc
  and switching scopes. Retain a visible file pin when a narrower query
  hides it, and reset it when the path or HEAD changes. A single match
  can be the base for a second search. Hold the search field still when
  the list shrinks. Backspacing through an old query is not a submission.
  A comparison goes from the pinned commit to the chosen
  one; never label an arbitrary base as the parent. Test Space on the
  focused delegate (which might otherwise activate it), Enter, copy ID,
  an off-page base, a path containing brackets and returning from the
  diff. Keep keyboard focus distinct from the comparison anchor. Use
  short IDs for display only. Revalidate against a changed HEAD. Check
  an untracked file, a single revision and a last page with one row.
  Offer comparison only when there is a second revision somewhere in
  the history. Start a historical patch at the first hunk rather than
  at a “0 of N” preamble; do not preselect a block for staging in
  working or index diffs. Align Latin subjects to the leading icon in RTL.
  In the split view label the two versions explicitly, even for two hashes.
  Align minus and plus with the line numbers, the two captions with the
  code. Keep the source columns in comparison order in RTL.
- Treat “no local repository” as a starting point, not a red dead end.
  Keep trust explicit. Show the folder, branch and Initialize action before
  explaining the parent option. If the project is inside a checkout, show
  both resolved paths in full. Wrap paths and standalone action captions
  rather than hiding the end at large type. Check that a single line of
  Arabic at 22 px also fits the painted face, not just the hit target.
  Alternate real pointer presses, Return and Space; a synthetic click
  cannot establish pointer focus. Focus Cancel without painting a keyboard
  ring on mouse entry. Check the compact keyboard ring against
  both button fills, including high contrast. Make Escape safe and
  recheck the destination on confirmation. Never silently act on the
  enclosing repository. Test a plain folder, a tracked subfolder, a parent
  that changes during review, an existing checkout and a broken one.
- Clicking a Git row reviews that version. The pencil opens the working
  file, including from Staged. Do not offer it for deleted files. Test
  Enter and Shift+Enter on a filtered path with unsaved edits. Avoid
  claiming the previous-match shortcut while Find in chat is open.
- Put a filename before its quieter parent path. On a narrow rail stack
  the two lines before both become ellipses. Keep the status and actions
  aligned across deletions. Test duplicate names, long paths, large type
  and RTL. Keep the full path in the tooltip and accessible name.
- In the Harness file picker Tab should not select a file. When no row
  is current, light the headings and sort arrow instead of framing the
  entire pane. Keep the explicit frame in high contrast. Check a click,
  arrow movement and Backtab as separate states. Use `Theme.quietFocus`
  for the context review's keyboard edge, not text ink.
- In the Harness file picker, the last folder yields space to the pencil.
  Click it once beside Show hidden files, also in RTL; verify the path field
  actually takes focus. Parent folders must remain reachable. Use a long
  filename to check disclosure from the filter and name field with the
  arrow keys, on hover and after leaving the list. Keep the hint away
  from the row and its headings. Resize with the right rail open and
  check that the rail cannot take the click. Keep the name and its
  quieter parent separate in the replace question. Cancel it and check the
  original selection. Distinguish an empty folder from no filter matches.
  In Open and New project, let the browse action own its folder. Don't
  stamp another on the heading or above empty-list text; reclaim the
  padding in both directions. Save still marks a write. Keep the side
  panel's project name aligned with the tab label and give the copy and
  open actions the same compact strip as the file tools above.
- In the project tree and editor tabs, Tab must reveal an elided filename
  without opening it. Move the pointer off the controls before testing.
  A short keyboard-focused label needs no popup. Hover still gives the
  path. Put the literal basename above its folder only at a matching path
  separator. Keep the original plain text for accessibility; never split
  a revision suffix or a translated Close action. Check focus transfer,
  context menus, Windows paths and both contrast themes.
- A filter owns the keys, not the list. Skip headings and unavailable
  rows. Track the path **and** the side of the index; if that row vanishes,
  do not redirect Enter to its neighbour. Reveal the row on a selection
  change or reflow, not on every scroll. Test a jump past uncreated rows.
- In the editor, preview a line or range by moving the viewport only.
  Preserve an existing selection, even a backwards one. Restore both axes
  on Escape or invalid input. Click into the source during preview: keep
  the clicked position. Recheck the band after resizing with wrap on,
  at large type and in high contrast. Record only confirmed jumps.
- Distinguish files above a diff from blocks within it. Derive a searchable
  block list from the reviewed rows, not a fresh Git command. Skip context
  and missing-newline markers. Label a search hit with the matched side
  and its line number. Pair the small +/− with Before/After so color is
  optional. Jump to the exact row, not the header of the block. In a clean
  working file show a read-only peek. Never project a stale diff on edits.
  Check Escape, no matches, filtered staging and read-only history.
- Keep file arrows in place when an action disappears or the counter
  changes digit count. Stay within the filtered side or the selected
  commit. Keep hunk navigation separate. In a narrow strip, offer a
  searchable list of open tabs; the working file and diff are distinct.
  Dismiss without changing the active page or losing edits. Shrink a
  docked conversation pane into a floating one with the editor open.
  It must not cover the editor. Restore the same pane on return. Quick Open
  may reuse the trusted status snapshot but must not start Git.
- Allow inspection before a commit subject is written. Show the entire
  index even under a filter. Reserve the primary action for committing
  with a nonblank subject; following a file must keep the draft.
- Opening Git, initializing a new repository, committing locally and
  publishing a branch are separate choices. Keep them out of model tools.
  Show the local branch and actual destination before sending. A remote
  picker must not contact a server on open. Differentiate Fetch and Push.
  Test the first publication, a changed remote, a changed HEAD, a teammate
  ahead and an unconfirmed push with disposable repositories. Check history
  pagination, a deleted file, explicit commit ID copy and empty commits.
  In a narrow layout stack the commit and file lists. Repeat Down through
  a page at large font sizes: keep the keyboard cursor visible even before
  activation. Give just the moving row the neutral selection and an
  Enter cue. Leave the check on the inspected commit until activation.
  Reserve the focus outline for high contrast. Enter reads the commit or
  opens its patch without moving the cursor. Never turn a past revision
  into an editable buffer or a stageable hunk. When a fetch shows the
  branch is behind, explain why pushing is unavailable. Never carry that
  state over to another remote or a distinct push URL.
- Keep switching chats distinct from Find in chat and Jump to question.
  Use the small chevron beside the existing title and Ctrl+K (⌘K in
  the main input on macOS); leave bare caption space draggable. Snapshot
  open project and unarchived session titles when the picker opens, not
  messages. Show the project even when two titles match. Activate by the
  project/session pair, never by title or a live sidebar index. Check
  the empty original session ID, a progress update, Escape and both drafts.
  Let /resume prefilter this list. Keep title and project on separate lines;
  hide the date before crowding them. F2 and the pencil edit the same
  snapshotted conversation without activating it. No automatic title may
  overwrite a manual name, even if its request finishes later.
- A pin is a project preference, not an activation, a rename or a new
  timestamp. Keep original IDs (including the empty first ID), display
  numbers and the per-group order. Give pinned chats the existing leading
  glyph slot in the sidebar, not an extra badge. Keep room for approval
  status and for the active-chat check in the switcher. Try a hidden sidebar,
  duplicate titles, a restart and a failed write. Restore pins on unarchive.
- Separate the main input shortcut from the pop-up shortcut. Ctrl+Alt+P
  (⌘⌥P on macOS) acts on the current chat in the first case and the
  highlighted project/session pair in the second. Keep the switcher open
  and the order stable after pinning. When removing a result from Pinned,
  clear a lost highlight; Enter must wait for a new choice. Test both
  a pointer click and key events, including IME composition.
- Count conversations that need approval by project and session, not by
  request. Use one clock color for the count and the waiting rows; let the
  running spinner keep its own color. Hide the count at zero. From the main
  input, Ctrl+Alt+A (⌘⌥A on Mac) and the count open the same filtered list.
  With none waiting, give brief feedback and leave the draft alone. Check
  Enter and Esc separately. Opening a conversation must not grant access.
- Put activity filters in the switcher, not the caption. Count matches in
  the snapshot without fetching messages. An approval takes precedence over
  a running indicator. Tab and Shift+Tab should leave the query intact.
  Allow icons with counts and named hints at larger text sizes. Check the
  search line, focus, hit targets and last result in all four palettes.
  Scroll past the keyboard selection before pinning the bottom result by
  mouse. The viewport must not snap back. Check that offscreen row glyphs
  don't paint over the filters at 2× with large text. In fixed-height
  chat and file pickers, share the list's check for centered glyphs.
  Cull them without changing slots or switching layers on retiring
  delegates. On the Qt software backend, close the window immediately
  after filtering files as well as after switching projects.
- Rewind by saved question ID, not by matching text. Keep repeated questions
  distinct. Preview the cut and revalidate on confirmation. Start a peer
  chat with only earlier public messages and the unsent question; neither
  send nor restore files. Test stale previews, the first turn, side chats
  and restart. Keep quick recall, jump, branch and rewind separate.
- In /advisor, separate saving the advisor ID and automatic consent from
  asking once. Never send on open or save. Let the user see and edit the
  manual text, interrupt the request and copy the answer. Show the actual
  automatic question and result in execution details, not a second chat
  bubble. Check disabled, chat-only, duplicate calls, cancellation and
  switching servers. Keep controls compact in each theme and in RTL.
- Check the smallest window with a saved wide project list and the largest
  interface font. Search must stay on the conversation side of the grip.
  Keep the rate, context meter and send controls together. If the input tools
  and send group no longer fit side by side, move the whole send group to
  the next line, not just its last button. If that still overflows, wrap
  the model and effort together below Add, history and request scope. Test
  an 800 × 560 window, a wide sidebar and 28 px type. Check both composers
  and keep their text and keyboard actions available.
- Anchor the context card to the live meter, not to the scene position
  and height from the previous opening. Pin a long breakdown, shrink
  and widen the window, then reopen with a short one. In both chats and
  both directions, keep the trigger, totals and actions visible. Scroll
  only the details. Test wheel, pointer exit, outside click, a second
  press and Escape. A hover preview must not take the draft's focus.
- Let the meter show context use, not spend. Repeat the link and meter
  glyphs in the sheet headings; accent only the headings. In the source list,
  distinguish provenance from the excerpt with size and contrast, not
  another set of colored icons. Preserve the complete plain-text label.
  Mirror the bar gutter on headers **and** rows. Try a left-to-right
  excerpt in an Arabic window; check the first character with the thumb
  visible, and the start edge of the progress track. A vertical ListView
  can reset delegate x after positioning the first row. For rows measured
  minus the scrollbar, use the shared row offset. Check several mapped
  rectangles, not just the first delegate or a raw x binding.
  In the cost sheet keep captions above equally sized date and rate fields.
  Reflow four fields to two or one before shortening a date. Keep blank
  prices distinct from zero, and the last refreshed total distinct from
  unsaved edits. Use one scrolling surface for fields and receipts, with
  validation and actions still visible. At a short height, Tab back to the
  first field and press End from a footer action. Check the bottom of the
  last wrapped receipt, not just whether its delegate exists.
- In **Quote in a new chat**, pair the title with the same quote glyph
  and ink as the entry point. Use the measured width of the longer
  speaker label. Keep one line per choice and a quiet selected face.
  The list can fold whitespace and omit the service's quote prefixes;
  the read-only preview must retain literal text, including nested quotes
  and blank lines, in transcript order. Check a long reply, a short
  question and an empty selection. Clicking must not move the next
  target. Give both scroll areas a mirrored gutter and test the bottom
  action at reduced height. Opening the preview never creates a draft.
- A dark reading page can look like a hole inside a small sheet. Use
  `Theme.toolPaper` for the nested source list, path picker and read-only
  previews, not the chat, sidebar or general editor. Compare a selected
  row to a hovered neighbor **on that paper**. Use `toolRowSelected`
  to keep the selected row stronger. Recheck live theme changes,
  both contrast modes and the full window outside the sheet.
- In **Tool Center**, use the workbench extension drawing for process
  plugins and the sliders for MCP servers, both in the form heading and
  the list. Keep the source type separate from the ID; truncate only
  the middle of a long ID and reveal it on hover or keyboard focus
  within its grants. Include the full ID in the accessible name of
  each repeated action. Use text alone for the empty list. Give
  neighboring Browse buttons file and list marks,
  with the target label in each accessible name. Check that they open
  the correct pickers without adding a source. Check both contrast
  themes, translated text and the list clip at fractional scale.
  Wrap grants before losing Remove. Start a confirmation on the last
  visible row and press Esc. Both Cancel and the restored Remove must
  be visible when focused. Scroll a checked row under the edge: the tick
  must not appear over the footer. At large type, repeat a click on the
  original Remove position. It must not confirm removal. Add six arguments
  to a short form and type in the last one without scrolling by hand.
  Test rapid additions too: check geometry after layout, not the initial
  zero position. Remove a field by keyboard. Focus the next input, or
  Add after the last row, never another Remove or the top of the form.
- In backup forms, size action groups against the available page or
  footer, not the grid's collapsed width. Check wide → narrow → wide with
  translated labels. Keep Back at the trailing edge. Give a short confirmation
  only the space it needs and a long transfer form one set of insets.
  Exercise the layout with fixture data, without changing client settings.
- Open the access menu towards the settings column. Mirror the anchor,
  not the meaning of a choice. Give the two approval buttons one row
  when their labels fit; otherwise stack both. Test with long paths and
  a narrow side chat. Keep the decision row and the composer controls
  reachable. Show a scroll thumb whenever part of the path or reason
  is below the fold. Never use color alone to indicate permission.
  Keep both one-time actions visible. Split the primary face, not its
  label: clicking the text always allows once. The chevron opens a menu
  with both one-time choices, then a hairline and both explicitly
  project-scoped choices. Do not make a checkbox replace the one-time
  actions. Escape leaves the menu without deciding. A new request must
  dismiss the old menu. Save only for the requesting project and offer a
  route back to asking every time in General. Exercise a stale form, a failed
  write, two same-named projects, the side chat and a restart. While a
  nondefault choice is selected, change language without closing Settings.
  Check the translated label and its value: rebuilding a ComboBox model
  can reset the selected index to zero.
- Put workspace-wide tool access in **Settings → General**, alongside
  object approval, with matching fields and a short description of the
  selected policy. The check marks the pending choice; only Save changes
  the effective grant. Test Cancel, a failed save, a running side chat and
  a paused queue. Keep the request's scope in the composer, with no
  permanent warning color or duplicate permission controls.
  A restricted UI must have a matching tool policy, including discovery,
  dispatch and startup of external providers. Do not call this OS isolation.
- For local reply copying, number completed replies backwards in the focused
  conversation. Never copy a partial stream, an inherited message or the
  draft by accident. Freeze picker choices while it is open and dismiss on
  chat changes. Use the Markdown renderer's blocks, preserving original
  text and indentation; only shorten the displayed preview. Check plain
  copy, the quick-copy chord, invalid ordinals and offscreen code/quotes
  without changing the clipboard outside the isolated test platform.
- Keep the scrollbar in the **trailing dialog margin**, not on top of
  the last field or over a checkbox. For model, goal and function mode
  forms, share
  `FormScrollView`: the 24 px inset includes a 16 px target, with a softer
  6 px thumb at rest. Mirror the target in RTL. Keep it visible only on
  overflow, without shifting either column. Drag the thumb, then move
  keyboard focus beyond both viewport edges. Check the field itself,
  not just its focus flag; actions must remain fixed outside the clip.
  Do not cache the scrolling form in a software layer. At 125–200% the
  controls can paint above their hit targets, leaving a blank or transparent
  strip. Clip only boundary glyphs in `Icon`. Compare the color inside
  the focused field with its mapped window pixel after scrolling
  (`NeverDHarness.ScaledForm`). After Escape, check that the reusable
  form releases its window and can reopen.
- Treat a memory source as a disclosure, not a primary button. Keep
  its chevron, label and keyboard focus together. Reserve the longer
  translated label in both states. If the category would break into a
  stack of letters, give it its own line above the tools. Measure a long
  reference and shared project name inside the rail, not just the panel.
  Check the toggle and first line of the quote after wrapping settles,
  then fold with Space. Only the paper may ease in. Never fade the text,
  delay a click, animate the layout or override reduced motion.
  In a form, let `Icon` clip glyphs at the viewport edge. A second
  software layer can leave a working button blank. Inspect actual ink
  inside Edit and Forget at fractional scaling and 2x, not just hit areas.
  Check two real, untitled manual entries as well as a named fixture.
  Show the body first, not a repeated heading that says the same as the
  manual-entry caption. Keep conflict and supersession labels visible.
  Open Add and Edit, type immediately, then press Escape. The conversation
  draft and the original note must survive.
- In the evidence rail, let the form and article share a viewport.
  Show matching workbench choices when they arrive, without choosing
  one or stealing keyboard focus. Page through the same record with an
  unfinished name. Preserve the draft and keep paging within reach.
  At the largest reading size, measure both translated captions together.
  If necessary, switch both to named tools and restore their captions
  when the panel grows. Do not split a word over three tiny lines.
  If the choices exceed the viewport, bring the first complete path into
  view. Stack the name field and its action before either becomes too
  narrow. Resize both ways with a draft; typing must not shift the button.
- Give research and review the same reference treatment. Compare the
  visible labels, not just the IDs behind them. Disambiguate equal
  prefixes with the tail, then the full ID. Check targets with distinct
  items sharing the same prefix. A long before/after pair reads top to
  bottom; a short pair can share a row. Resize both ways with a live
  selection. Keep review actions and permissions independent of width.
- Honor high contrast and the desktop's reduced motion preference in
  Qt Quick. Skip the interpolation, not the result: complete a wheel
  step, preserve trackpad pixels, stop repeating decoration, and keep
  progress legible without it. Check both keyboard and pointer use.
- Open model settings at the top with advanced controls expanded and
  limit help folded. Use a disclosure and a quiet rule, not a selected
  button face. Align the two column pairs; wrap translated labels above
  the inputs. Show the version only for Messages and the output field
  only for Chat Completions. Switch away from a half-entered version:
  the hidden edit must not change the other protocol's saved profile.
  Show effort beside the model as a quiet choice, not a second model
  form. Use the same levels, translated labels, native server mapping
  and advertised default in both pickers. Keep the first row and the
  composer value to **Default**, using the workbench translation for each
  locale. Put a known server level in the tooltip and accessible description,
  not the label. Default means no explicit effort, not a guessed level.
  In the composer, a direct choice affects this chat only. Separate model
  from effort and distinguish Auto from Follow global. The sheet stages
  changes until Save. Keep connection and credential edits in the global
  form. Check the model actually sent in two chats, a side chat and a queued
  turn after switching. Verify restarts, failed writes and large RTL text.
- In workbench history, right-clicking an inactive chat must not activate
  it. Attach a temporary submenu to that row. Keep the list and check
  visible beside it, let Escape retreat one level and give a normal click
  its original meaning again. Test mouse press and release context events,
  the keyboard menu key and both screen edges. Confirm the named target
  or the full visible set including pinned chats, with Cancel as the
  default. Verify that cancel preserves drafts, clearing leaves one empty
  chat, and other files are unchanged.
  Use a single column of localized names. Reserve a trailing check for
  the selected value, mirrored in RTL. Separate **Default** from explicit
  levels with an inset rule. Fit the longest translation, not a second
  column of protocol names. Put those tokens in `/effort ` completions;
  also accept the full localized name without duplicating the choice.
  Set compact delegate padding explicitly. Verify that the available
  height fits both the label and the check. Inset the trigger's painted
  face, not its hit area. Use one highlight for keyboard or pointer
  preview. Open with the pointer parked over a different level, move
  with the keyboard, then move the mouse. Never change the setting on
  hover or show two highlights.
  Never fold `xhigh` into `max`. Normalize aliases by documented endpoint,
  not by model name. Respect the advertised subset in the form, quick
  menus and local completions. In both composers, **Ctrl+Shift+M** opens
  the quick menu without losing the selected draft text. An invalid level
  stays local. A bare `/effort` focuses the supported reasoning choices.
  Exercise this straight after collapsing the section; settle its grid
  before scrolling to it. Escape must leave the saved value alone.
- In model settings, put the API protocol beside the URL when there is
  room. Keep the context and per-response fields aligned and labelled.
  Selecting or typing a known ID must fill **both** from the CLI's table,
  without a new network requirement. The model maximum is not necessarily
  the request default. Keep server refresh separate from local defaults.
  Show the numbers even in automatic mode; reveal presets on manual edit
  and keep the explanatory paragraph under a disclosure. Never round
  32,000 to 32K. Disable output presets that would leave no input space.
  Test an ID-only list, a lower gateway cap, a late response after switching
  models, offline reopening, restoring defaults and saved manual values.
  Check both contrast themes as well as dark and light, RTL, long labels
  and narrow windows. At 800 × 560, scroll under the fixed footer with
  software rendering: a clipped label must not leave its vector glyph over
  Test connection or Save. Use theme roles, not hard-coded fill colors.
- Keep the exact server ID first in model lists. Add a quieter, searchable
  family name where abbreviations hide the model. Use plain text and elide
  the middle of long IDs so the revision stays visible. Test selecting by
  family with Enter and confirm that the wire ID and protocol do not change.
  Scope ambiguous aliases to the provider. Never strip a speed or version
  suffix to guess a window, or claim a fixed budget for an automatic router.
- A saved ID is not a cached list. Reserve the trailing chevron even before
  the first fetch, including mirrored fields. Keep typing independent of
  opening the picker. Down or a click opens the search immediately; load
  candidates on demand and leave refresh explicit. Keep a query typed during
  loading. Escape must cancel a pending list, not reopen it on a late reply.
  Recheck the selection, manual limits and arrow after a failed request.
  Mark the chosen ID separately from the moving keyboard highlight. Pair
  `MenuSelection` with `MenuSelectionBorder` in contrast themes: the dark
  contrast fill is transparent.
  On a cold fetch with the saved ID second, press Enter without moving.
  The ID must not change. Set the index when the view accepts its rows,
  not before the model reset.
- In model, conversation, command and history results, share the wheel
  input rule with the transcript, not its prose distance. Move several
  rows per detent with overlap. Aim for five rows in the seven-row model
  picker. Share ScrollPane and ScrollList across settings, the project
  tree, details, queues, popups and editors. Start moving on the input
  frame. Use four control or row heights, capped at three quarters of the
  view, except for row-based pickers and short queues. Only pass a new
  outward detent to the outer form when the inner editor is already at
  its limit. Reserve a trailing gutter or use the form margin. Do not
  let the thumb cover text or shrink the hit area when the ink fades.
  In a software-rendered model, goal or advisor form, check that a
  scrolled viewport stays opaque between controls and matches the dialog
  on both contrast themes. Check alpha as well as color: a transparent
  hole can pass for a black background in an image viewer. Check the
  header and footer for stray arrows. At 2× verify that queue, reference
  and budget buttons still show their glyphs; never layer every button
  in a scrolling list. Check nested references against both viewports.
  Stop animation on thumb drag, focus reveal or content resize.
  Accumulate fractional steps toward the
  pending destination, reverse from the visible position and clamp to
  the list. Follow trackpad pixels and momentum directly, with no second
  easing pass. Cancel wheel travel on filtering, key navigation, thumb
  drag and close. Never move the checkmark or commit a result on scroll.
  Test a long list with a tiny pixel hint alongside a full angle step,
  an interrupted glide and both ends. Keep the scrollbar clear of the
  checkmark in mirrored layouts. Use the same quiet edge and text hierarchy
  across pickers, with an explicit high-contrast keyboard outline.
- In the goal form, size the dialog to its contents, leave long progress
  scrollable and keep the actions visible. Name the empty budget **Unlimited**;
  invalid text must never mean unlimited. Keep the round limit positive and
  explain that a round can make several requests. An uncapped goal is still
  a goal: show measured or estimated usage without a zero denominator. Check
  pause, resume, a spent cap and a completed goal followed by a new one.
  Open a goal with a long review in a short window. The objective and
  usage must be visible on entry. Tab to the last action and reopen:
  distinguish the form's scroll position from the nested text editor's.
- The goal strip is a status line, not a progress bar. Read limits from
  the controller: new goals currently have 256 work rounds, saved goals
  may have fewer. A completion claim is not success. Use the quiet review
  glyph and **Reviewing completion** until a verdict arrives; use the check
  only after acceptance. Keep **Pause** reachable, including on the last
  round. Meter the review without incrementing the work round.
- Keep the objective and stop reason to one line each on the strip. Fold
  whitespace there only. Offer a short plain-text preview on hover only
  when clipped, below the strip so the actions remain visible.
  In Details preserve line breaks, plain text and
  mouse/keyboard selection for review notes. Test literal angle brackets,
  right-click Copy and selection contrast on all four surfaces. When several
  requirements cite the same evidence line, show its exact text once with
  the corresponding numbers. Do not repeat a missing requirement as both a
  review note and a next step.
- Name the actual stop: a request failure, output cutoff, invalid verdict,
  missing coverage or unmatched citation is not a negative model judgment.
  For a worker blocker without a review, surface its summary rather than
  the previous review. Put the explanation before long evidence. Renumber a
  list without changing its facts and check the no-evidence streak, then
  change a measured value and check that it clears. A second progress call
  cannot increment the work round or replace its first valid report. Test
  two calls in one response as well as separate requests. If a failed
  request consumes its reservation without a usage receipt, label the
  estimate and keep the original failure in Details, even on the last review.
  Do not repeat the review limit message as a separate error. Offer resume when
  possible; distinguish a new goal from extending a budget. Check the third
  missed round, repeated gap, invalid review, review cap and a saved goal
  without review fields. Inspect narrow and mirrored forms with long notes,
  larger fonts and pinned actions on both ordinary and high contrast pairs.
- Let the editor receive the **initial press** of a selection. A passive
  tap handler covering a scroll view can block that press even with
  `selectByMouse` set. Cover an empty prompt for click-to-focus, then put
  the padding target behind text and input-method preedit. Drag in both
  directions in main and side drafts. Verify the selected substring and
  copy it with an isolated clipboard, not the user's desktop clipboard.
- Keep queued follow-ups in a collapsible strip above their own composer.
  Give each a numbered, single-line preview; preserve line breaks in the
  editor. Keep reorder controls local to hover or keyboard focus. Show
  fewer whole rows in a short window, not a clipped last question.
  Reserve the reorder pair's actual width only when there is more than
  one item. Compare the second label's rectangle while moving from the
  first, using both pointer and Tab. A clipped question can show a short,
  plain-text hint without pausing the queue. Never show it during an edit.
- Reorder and edit by **request ID**, not a visual index. Pause pending
  dispatch before editing, not the answer in progress. Keep the buffer
  outside a recycled row. Test finishing a reply mid-edit, a failed save,
  Escape and a new draft. None should send the queue, replace the captured
  references or change the other chat. Keep Pause and Resume reachable
  while busy and match the composer's send icon and key hint to the actual
  action. In a German side chat, shorten the action to its verb before
  the header can push the row tools out of view. Keep its full hint.
- Keep shortcut lookup read-only and distinct from command search. Open
  it with **Ctrl+/** (**⌘/** on macOS) from either draft, or **/help** in
  an empty composer. Search by translated action, group, native key glyphs
  or portable key text. Combine a localized group with a spaced chord
  (e.g. Reading Ctrl + F). Page through results without moving the
  transcript or the footer.
  Enter must not run an action. Escape returns to the original selection.
  Use one mark per group, not per binding. Keep a literal slash in
  Ctrl+/; separate native alternatives into adjacent keycaps of the same
  height, stacking before a chord breaks. Search by the second shortcut in
  both native and portable form. Mark just the matching cap and strengthen
  its outline in high contrast. A quiet hover fill should guide the eye
  from action to keys without grabbing focus. Check reduced motion,
  high contrast and a large font with a group icon on the viewport edge.
- Align native key hints on the trailing edge of menus. Give action names
  the remaining space and expose clipped text on hover. On macOS distinguish
  Command from physical Control. Test the bindings, not only the key names.
- Use SheetHeading for plain-text dialog titles, with one quiet 16 px
  glyph on the leading edge and up to two lines of text. Use PaneHint once
  for an empty panel, not a header and a second copy of the same message.
  Check populated states, large text and both high-contrast themes. Mirror
  the actual window root in RTL fixtures so overlays inherit direction;
  compare a popup with the packaged app, not just the sidebar.
- Test the function mode sheet at 800 × 560 with a long object name,
  wrapped errors and enough results to exceed the window. Cap the sheet
  within the host. Scroll only the body between title and actions, reveal
  the complete filename on hover, and return to the start on reopening.
  Keep code left to right in mirrored layouts. Distinguish saved, waiting
  and failed states with a small mark and readable text, not a tinted
  paragraph. Never change whether Save is available to improve its look.
- A title beside tools is not a full form field. Use a quiet trigger and
  let its list span the toolbar. Keep both ends of a long session name
  in the trigger and allow a second line in the list. Separate the
  surface from the rail with opaque neutral paper and a darker seam,
  not a bright perimeter, colored underline or blur. Reserve an actual
  check and scrollbar gutter on the trailing side. Browsing changes the
  highlight, never the saved check. Verify pointer, arrows, Esc and a
  deep initial selection in both directions. Test mixed one- and two-line
  rows by holding an arrow key and then reversing it. Press an arrow
  mid-glide with the mouse parked on the list. The row must stay visible
  until actual pointer movement or another key. Keep the system focus
  edge and selected foreground in high contrast. Increase the interface
  font with the same options, then switch languages without changing the
  row count. Check the closed label as well as the open list. A call to
  `FontMetrics.advanceWidth()` alone does not track font changes; bind
  sizing to a notifying metric and allow space before the chevron.
- A slash menu floats **above** the composer, outside its scroll clip. The
  editor keeps focus during inline completion. A leading blank line or
  whitespace does not count as prose. Recognize both / and ／ in the filter,
  without rewriting the underlying draft or matching a slash inside prose.
  Show only actions that belong to that conversation and
  reuse their existing owners. Match stable keys first and translated labels
  too. Test arrows, completion, click, Escape, input-method composition, paths,
  the queue and side chat. Never dispatch a local action as a model request.
  Share the neutral popup selection with prompt history. Keep project
  navigation one surface lower. Keep the slash token brighter than its
  description. Keep ordinary command glyphs neutral. Check Stop and
  the current option separately; don't tint the entire row.
  Use the two chat bubbles for switching chats (/resume and side chat
  history), a single bubble for chat and the history clock for /rewind.
  Keep a matching phrase visible in a clipped description, never a command
  argument. Expose the full label on hover. Anchor each single-line picker
  caption to its font baseline, not the tallest fallback glyph. In Arabic,
  compare a plain word with one containing @ or square brackets; neither
  the description nor the last row should drop below the token.
  Align the tokens across rows. With only one result, leave the spare
  column width for its translated description. Glide the selection only
  for a visible single step. Test immediate Enter, key repeat, wraps and
  reduced motion. In high contrast preserve the paired foreground and outline.
  In both chats select the fourth result using the keyboard and hover
  the third. Keep the selected command distinct from the hover fill. In
  the workbench picker, match the host list's solid selection and dashed
  hover outlines in high contrast; no leading stripe. Scroll past
  the first page, then dismiss and reopen. Verify the glyphs against the
  same actions in the workspace menu, not only against each other.
- Check both sidebar headings at zero, one and several items. The add
  controls align. There is no count badge or numbered tooltip; retain
  the count in the accessible name. A moving command-menu position, such
  as 4 / 22, is useful keyboard feedback and is separate from these totals.
- A popup closing is not always a dismissal. Hold Down through several
  wraps, let the edit menu borrow focus, and cancel an IME preedit. Resume
  at the same command. After Escape or an outside press, a focus round trip
  or a preedit with unchanged text must **not** reopen it. A new slash
  keystroke on a dismissed single slash is different: reopen at the top,
  even if replacing a selection leaves the same text. Test a commit with
  QInputMethodEvent, without a KeyPress, both appending and replacing the
  old slash. Reopen a saved chat containing just the slash and retry.
  Without dismissal keep `//server`, `/tmp/file` and pasted paths literal.
  Check dragging the scrollbar past the last row separately from keys.
- A composer with a draft has a second route: **Search commands** from
  its edit menu or **Ctrl/⌘+Shift+P**. Borrow focus for a separate filter;
  do not swap, clear or submit the draft. Check Tab and arguments, press
  Escape and verify the original selection and focused pane. Reopening
  starts with an empty filter. Put the field against the composer edge:
  six results, one result and no matches must keep the same caret position
  vertically. Skip repeated settings glyphs for effort options. The check
  marks the saved level, not the current keyboard row. Use the same commands
  as the pane's inline picker. Keep **Ctrl/⌘+K** for conversations.
- Separate **typing a filter** from **refreshing results**. A new search
  starts at the first match. A stream tick must not rebuild the list:
  the Harness clients notify running, progress and token usage together.
  Build actions from the composer's boolean running state. When available
  commands really change, resolve the highlighted key in the current list,
  never reuse an old row index or callback. If Stop disappears under the
  keyboard, leave nothing armed until the user navigates or types again.
- Keep arrow and Page Up/Down handling local to the open picker. Arrows
  wrap; pages stop at the ends. Leave focus in the input, preserve IME
  composition and hide an inapplicable send hint. Give slash results whole
  navigation rows above the input. Recalculate room when the anchor moves;
  mapping a point alone does not subscribe to its movement. Reserve the
  trailing Return column so long labels do not change width on every key.
  Separate shortcuts with a hairline and shorten them before they collide
  with the count. Test both contrast outlines, a stationary pointer over
  another row, a two-digit count, a narrow side chat and large RTL text.
- In **/copy**, use the editor's Seti marks for recognized fence languages
  and short extensions. A missing or unknown tag gets the code mark, not
  a file type inferred from the preview. Keep Copy quiet and use the same
  quote ink as the history preview. Move the highlight over the same code
  twice: the language ink stays put except in high contrast. In RTL, align
  the tag with its icon without changing the order of code characters.
  Try Home and End with more blocks than visible rows. In software rendering
  inspect the gap above the composer for stray marks. Clip the glyphs
  crossing the viewport, not every visible row. Keep the Enter hint and
  the history arrow at 14 px; the arrow still needs a 28 px hit target.
- In search pickers and **/copy**, move just the selection fill on
  a single arrow step between adjacent visible rows (90 ms, easing out).
  Never defer the Enter target or move the type. Check key repeat,
  filtering, Home/End, paging, high contrast and reduced motion without
  a glide. Keep selection distinct from the saved choice.
- Keep the model ID in view while searching. Fit whole rows above or
  below the field, including the filter and margins in the calculation.
  When opening upwards, narrow the search to one result and then none:
  the filter should not move. Check Escape, then resize with the list open.
- Try two similar file names and a long conversation or model ID without
  a pointer. If the current label elides and there is space below the
  list, show the clipped text there, not in front of other choices.
  Keep the input and the first row anchored. Test a short window, a wheel
  scroll away from the selection, and zero results. Use plain text, not
  rich text. Show folder names, not a column of repeated `./` at the
  project root. Do not read a file to preview its name.
  Test a hit hidden by normal elision. Keep the original value for
  assistive text, preview and activation. A short name can lend space
  to a path. Tint matching metadata on the active row only. Size the
  slot independently of the excerpt: feeding a Text label's width back
  into its own content can reenter layout when filtering replaces rows.
  Check fractional widths, including Arabic: after inserting an ellipsis,
  shaping can change the width. Quick must not cut through a hit a second
  time. Leave exact fits alone rather than padding every name.
  Refine a query until the saved check disappears, then press Enter.
- In **/copy**, for multi-line or elided code, use spare room above
  the picker for up to three plain, monospaced lines. Keep the list
  rooted at the composer. Copy the original with its indentation, not
  the preview. Do not turn an anchored hint into a pointer-following card.
- Prompt recall searches **this chat** only. Take a snapshot on opening,
  newest first, without duplicates, goals, inherited or pending turns.
  Keep lookup separate from navigation between side conversations. With
  an empty draft, **↑** opens search and **Ctrl/⌘+↑** restores just the
  latest eligible question. With text, preserve native cursor movement.
  Repeat **Ctrl/⌘+R** for older matches; add Shift for newer ones. Check
  Escape, IME, one-step Undo, and switching chats while searching.
- Show the last search term in the preview, even near the end of a long
  question. Fold whitespace only for display. Clicking or pressing Enter
  in recall appends the original plain text without resending, replaying
  attachments or replacing a draft. Fit whole navigation rows as the
  composer moves. Give up timestamps before the jump target in a narrow
  pane. Test the arrow in software rendering at 2×: a clipping layer can
  hide an otherwise visible glyph. Isolate only rows crossing the clip.
  Reserve the trailing arrow and Ctrl/⌘Enter for **Go to question**.
  Resolve the newest matching message by ID, not a stale row number. Click
  the arrow itself and verify that it never triggers the row's insertion.
- Do not turn every answer into a toolbar. After the reader selects a
  passage, offer **Quote**, **Ask in side chat** and **Copy** beside it.
  In a side chat, omit the nested chat action. Share the existing menu
  handlers. A find result, a stream refresh and whitespace alone are not
  requests for actions. Leave the document focused for copying; support
  Tab and Escape. Test a drag in both directions, including release:
  a Qt Quick PointHandler can see the release before TextEdit has finished
  updating its selection. Keep the strip inside its own viewport and off
  the selected lines. If just the last wrapped line would be covered, use
  the space below it when possible. Drop labels before reducing targets,
  and dismiss the strip when the passage scrolls away. Preserve the
  right-click menu.
- A reference needs to be recognizable **before** sending. Put an excerpt,
  its type glyph and a separate remove target on a single chip. Fold
  whitespace only on the chip, never in the captured text. Let long lists
  scroll within two rows. Check two clips with the same title, exact spaces
  and line breaks in the plain-text preview, the original JSON toggle,
  removal by index and the unchanged draft in both chats. Do not render
  captured markup. Quoting or opening a side draft must not submit it.
- In the floating selection strip, distinguish the side chat destination
  from the two local actions. Compare the labeled version with icons alone.
  A saved excerpt carries the same subdued reference mark in the chip and
  preview, not a warning or folder mark; a file keeps its own type. Use
  a reading surface for the saved text, not a dark editable field. Switch
  JSON on and off without changing what is attached. Check main and side.
- A quote is a way back to the source. Carry the message ID and start in
  the displayed text, never offsets into raw Markdown. Keep that metadata
  out of model prompts. Check the exact range before moving; if it changed
  or disappeared, open the saved text rather than finding a similar line.
  Right-click and Shift+F10 still preview it. Sent chips are read-only.
  Test a duplicate phrase, a multiline selection and a reopened chat.
  Let the highlight expire without removing the reader's next selection.
- Separate **Jump to question** from **Add to draft**. The question index
  (Ctrl/⌘+Shift+O in the composer) numbers occurrences and keeps duplicates;
  recall groups identical prompts. Test Enter, pointer, Escape and an unsent
  draft. Keep one return point per pane through successive jumps. Capture
  message, character and viewport offset before leaving. After layout, check
  the same line, not a raw scroll value: a virtual list revises its height
  estimates. Test both directions across the delegate cache and a session
  switch. Back means the departure point, not necessarily the latest reply.
- Use the paired passage-selection roles for conversation text, its editors
  and the reference preview. Test them over code and bubbles. Preserve the
  high-contrast highlight pair and the independent find marker.
- Keep Copy and the pencil directly reachable; use a single themed **Message
  actions** menu per transcript for branching, rewinding a question, reusing
  a reply or visiting its question. Resolve a stable message ID, not a list
  index. Invalidate the target on scroll, reset and chat switch. Test Tab,
  Enter, Escape, a narrow RTL menu and that dismissing either the menu or
  the preview cannot create a branch. Never take over the text selection menu.
- Distinguish **Edit message** from **Add to draft**. Keep the pencil on the
  same compact action row for both speakers. Load the raw Markdown editor
  only for the active message, separate from the composer. Check focus, IME,
  line breaks, cancel, blank input, failed saves and the edited marker in both
  chats at narrow widths across all four themes. Reopen and verify later turns
  and the draft survive; saving must not send. A retained edit changes the
  public pair on the next request, not the execution log or old checkpoints.
- Send the same text as a question and as a live update. Once idle, look
  for the pencil between Copy and **Send from here** on **You · Update** in the
  workbench, and next to Copy on hover or keyboard focus in both standalone
  chats. Save just the update. Check for one edited-update label, not a
  new delivery acknowledgement. On a short message, check the whole label
  immediately after saving (before resizing), then at minimum width with
  long translations. Verify the draft, reply and request count are intact,
  then reopen and read the next context.
  A pending update is not a saved question; do not offer a separate retry.
- **Regenerate answer** and **Send from here** stay in the same chat.
  For a saved question or update, the arrow opens an editor, not a draft
  append or a silent submission. In the compact composer, give the send
  action its normal arrow; keep Save distinct. In the standalone bubble
  show the send label in full, even if the actions need another line.
  Edit a middle update. Inspect the actual request for the earlier inputs
  and the saved selection, but not the old reply, a later correction or
  today's draft. Switch versions after reopening with no model connected.
  When Send is available, Enter sends once, Shift+Enter adds a line, and
  Ctrl+Enter (⌘Enter on macOS) only saves. Don't send on IME confirmation
  or key repeat. Keep failed replies retryable. Use
  theme-aware arrows and a readable current/total next to the answer, not
  a new sidebar item. Only show one version. Keep the paired question
  in view on a switch and restore that version's follow-ups. Check a long
  continuation, a nested retry, pending work, an untouched composer and
  reopening both main and side chats. Switching must not send anything.
- On a project file link, offer **Show in folder** and **Copy file path**
  in the existing text menu without replacing selection or code actions.
  Hit-test the actual destination at the click. Check spaces and non-Latin
  names. Ordinary text, remote, missing, private and out-of-project targets
  get no file actions. Revalidate on activation. Never run the target.
- Edit a message in one rounded bubble, not an outlined field with a
  detached button row. Use the user-bubble surface for either speaker,
  a 20 px radius and an explicit outline in high contrast. Scroll only
  the text. Keep errors on their own wrapping line above the actions.
  Measure **Cancel** and **Save** from the visible faces: 12 px from the
  bottom and trailing edge, 6 px apart. Include the lower hit inset in
  that margin. At default scale a short edit occupies 100 px of height.
- In the editor and model settings, use the smaller interface label size
  on matched buttons. Short faces are 48 × 28 with 10 px corners inside
  36 px high targets. Size both to the longer translation plus padding.
  In narrow editors, stack the pair at the trailing edge before it cuts
  into the gutters. Test both speakers, enlarged text, disabled Save and
  a click in the transparent margin.
  Escape also works from the buttons. Return focus to the message's pencil
  after cancel or success, to the editor on failure.
- The side-chat shortcut should do what the title-bar button does: reveal
  the chat and focus the input. Use its native shortcut label in the hint.
  Test first open, hide, reopen over a narrower window, then repeat. Keep
  both drafts, send nothing and reuse the current side chat.
- For chained reads, compare requested format, submitted answer and visible
  message separately. A file is not a citation. Guide the model at submission
  rather than stripping lines from a checked answer or hiding real caveats.
- Test scroll input over the answer and wide gutters. A notched wheel can
  carry a tiny pixel hint. Scale its angle once by desktop lines and body
  metrics. Preserve fractional steps, trackpad pixels and momentum. A reader
  scrolling up owns the position until reaching the end or choosing the
  return arrow. Test this while the next chunk arrives. Let Page Up/Down
  move by half a view and Home/End reach the edges only in an empty
  draft. Do not steal keys from the IME, picker or a text selection. Give the arrow
  a **New reply** label only for new public reply text, not a status
  change, an edit or an updated count. Clear it on returning to the end.
- For Ctrl/⌘ plus, minus and zero, move prose, code and both drafts together
  while keeping the interface and saved size choices intact. Restore exact
  fractional font sizes on reset. Stop wheel glide before capturing the
  visible line for zoom: its destination is in the old document's coordinates.
  Check the same paragraph after reflow,
  not the same pixel offset: the document can change before the rows
  above it have their new heights. Test a thread longer than the row cache.
- Reopen a history longer than the delegate cache. Check the final
  rendered line, not just atYEnd: a newly created Markdown body can
  already be taller than its layout. Try a distant quote, return to the
  exact line, then find a match in the first message. Do not change
  the view's current index to keep a reply alive during measurement.
- Show the eligible reply actions in both chats at rest. Keep the time and
  question actions contextual. Hover may increase contrast, never move the
  buttons. Check actual opacity with the pointer **outside** the answer;
  a visible item can still paint nothing. Copying partial text does not
  grant permission to edit a live, inherited or otherwise locked message.
- Use `ActionButton.groupedTool` for repeated message and queue controls.
  Place 14 px marks in adjacent 28 px targets. Color Edit in the reply
  strip, not every pencil in a list. Leave copy, quote and overflow
  quiet; a successful copy can change its mark and ink. Align effort
  with the answer even when the toolbar reaches into the margin.
- Treat a reply's folded log, timing and actions as one group at
  the reading edge. Decide from the available column and the controls'
  natural widths, including hidden-by-opacity actions, never the grid's
  own allocated width. Test 760 → 260 → 760 and keep the expanded log
  full width. Drag either rail across that threshold in both directions;
  never base the available width on a timestamp that toggles with the result.
  In a live side chat keep Copy above progress. Dock navigation outside
  the transcript. Verify that an empty host can reveal the first outline.
  Keep the live disclosure next to the status. For code headers,
  measure the actual language and translated count; omit the count before
  it reaches Quote or Copy. Use a quiet count and a navigation accent
  only for an explicit language, not every panel.
- Give a failure one place to speak. Use secondary ink for the folded
  failure count and chevron, attention for an incomplete answer or a failed
  call, and error ink for an actionable failure. Open the failed subset from
  the count. Use only the displayed call data for JSON copies, including
  preview truncation, never the raw event or a replayed tool. Use the shared
  `IconError` role directly for errors in both Widgets and Quick. Do not tint
  it twice or repurpose the analysis, deletion or close-button reds. Keep
  attention distinct from errors and preserve the high-contrast roles.
  Check text, log markers and dialog icons on their real surfaces in all
  themes. Keep the literal status; a color alone is not an explanation.
- In forms, distinguish **no object**, **read failed** and **save refused**.
  Offer an import instead of an empty chooser. Preserve independent actions
  such as project memory. Never offer Save for data that was not loaded;
  preserve editable input on a rejected save. Gate exceptional overrides on
  a report about this object, not its suffix. Keep optional corrections
  separate from temporary inferences. Use the same compact painted face
  for both footer buttons without shrinking their targets. Test translated
  labels, large fonts, RTL and the smallest floating sidebar.
- Keep elapsed time quiet and operable. Show token and cache details on
  request with click or Space. Preserve the existing counts and estimate
  markers. At 260 pixels wide, try an edited, interrupted reply with
  hour-long timing and three actions. Give the notice and expanded details
  their own lines; neither should compete with buttons for horizontal room.
  Check all four themes, including the focused and expanded states.
  Check the outer edge too: in software rendering, a cached vector glyph
  can paint through an empty viewport clip. Isolate only the small glyph
  and scroll it past both ends. Keep the full focus ring inside the inset.
- Keep replies in one selectable document. Scale headings from conversation
  type; leave code size independent. Reflow quote rules and code panels with
  the document. Check adjacent fenced languages, partial streams, table
  cells, original Markdown copy and per-block copy. Color recognized fences
  and inline code using the workbench's token roles. Leave unrecognized
  languages plain. Carry string and comment state across lines and stream
  chunks, never between fences. Test two adjacent fences of the same
  language with separate copy targets and a comment left open in the first.
  Keep selection and copy controls alive through reflow.
  Leave more space above a heading than below it. Scale paragraph spacing
  and cell insets from the reading font and keep list siblings close.
  Keep headings on the page ground. A table gets one quiet header surface,
  shared with code headers, not a separate box per cell. Derive its top and
  dividers from laid-out cell blocks minus cell padding: Qt Quick insets
  cell backgrounds. Check wrapped headings and rules in all four themes and
  RTL. No network-loaded art or HTML in the transcript.

The standalone Agent window was first shaped as the workbench is: a title
band, panes parted by hairlines, corners of 2, 3 and 6, one text size, a
status bar, and an empty state set at the left edge. On 2026-11-15 the user
found that window not good-looking and asked for the design of OpenAI's Codex
desktop application, in NeverD's colors. The workbench's shapes belong to a
dense tool window; a window that holds a conversation takes these instead
(`tools/neverd-harness-gui/ui/Theme.qml`).

- The original Codex desktop reference (version 26.928) used a side list
  275 wide (240 to 520), rows
  30 high with 8 of padding at the sides and corners of 10, a title strip of
  44, a reading column of 768, a composer and message bubbles with corners of
  22, dialogs 12 and menus 16, composer buttons of 28, panel padding of 20,
  text at 12, 13 and 14 pixels with a 28-pixel line on the start page, and
  weights of 400, 500 and 600. Keep the existing Harness glyphs and fonts.
- Use the actual Harness measurements in Theme.qml: a 268 px sidebar
  (232 when narrow), 30 px minimum navigation rows, a 36 px minimum title
  strip and one centered reading column up to 736 logical pixels. Align
  prose, code and both edges of the main input. Use 16 px corners for the
  composer and sent questions, 20 for the larger inline editor. The two
  inputs are flat, not cards with a second dark edge below the border.
- In the Harness caption the text path is the location, not a second
  Open folder action. Keep ordinary titles free of a leading folder and
  remove its spacing from the width calculation, with either sidebar
  state. Only a pinned conversation earns a leading mark when it fits.
  Keep the project name quieter than the conversation. The slash sits
  between independent plain-text labels so mixed scripts don't move it
  to the far end. Drop the prefix before shortening the chat.
  Inset leaf highlights, not the project row. Treat a row's icon and title
  as one hit target; the chevron still folds. Scroll the last draft or
  running glyph out past Settings at 1× and 2× in software rendering.
- Follow [Standalone Harness backgrounds](#standalone-harness-backgrounds)
  for the project rail and main conversation. Keep the workbench's
  `Base`, `Window`, `Text`, `CodeDefault` and `ChatInput` as palette inputs.
  Check the actual four-theme roles in the settings sample and a
  conversation with both sidebars open. A small blue admixture over every
  surface looks like a different theme. Keep the bubble, table header,
  idle fields, inline code background and current row neutral. The sheet
  title uses emphasis ink, `FormLabel` names the field at UI size, and
  smaller secondary text explains it. Do not assign the preview sample
  both the UI point size and its own explicit pixel size.
- Keep `Focus` available to navigation and selection. A saturated ring
  around an entire 736 px prompt competes with the text. Use the same
  `ComposerSurface` for the main and side drafts. Match the perimeter
  to the resting fill in both. A translucent edge over a changing fill
  can still flash. Use the same neutral paper lift and caret on pointer,
  Tab, Backtab and shortcut focus. Do not add an underline or turn one
  edge into a focus strip. Let short fields lift a little more than chat
  drafts so the destination is clear among similar fields. Match `fieldLine`
  to the resting `fieldPaper`, not to the surrounding rail. Compare the
  object picker and query together: the paper must separate from the panel
  without two bright rectangles. Leave the outside edge still on focus.
  Use `NoteField` for form drafts: goal, assignment, memory, advisor and
  queued message. Check selection against the chat's passage colors, not
  the toolkit's default blue. Only local saves opt into modified Return.
  Try a newline, composition, an empty note and a disabled save; editing
  a goal or assignment must not dispatch it. Keep the existing scroll
  gutter and use `InputSurface` for the paper, pickers and search. In both
  high-contrast themes keep a full two-pixel ink outline without moving
  text. Sample opposite edges at actual scale. Check both chats, a
  selection, project name, model picker and settings search. Focus beats
  hover and the disabled state must not look editable.
- In a short form, walk focus both ways at large type. Qt Quick text
  fields and text areas expose focusReason, not Control.visualFocus.
  Reveal the nested editor viewport above the footer, not its whole
  document. Open a configured advisor, Tab back and forth to the model,
  then confirm that a click does not pull the scroll position back.
- Use the workbench icon roles, not hand-picked RGBs. Navigation blue
  marks activity, warm `IconTransform` ink identifies a draft and teal list ink
  marks a result or copy confirmation. Keep
  Save and Send on the same scale, including hover and press. Preserve
  both high-contrast surface/ink pairs and edges. Mirror the menu content
  explicitly: its overlay is not a child of the mirrored transcript.
  Avoid coloring the entire toolbar or making a status depend on hue.
- Part surfaces by their fills, and by lines only where the fills are one.
  The hairlines between the side list, the conversation and the panel are
  gone in the dark and light themes and drawn in the high contrast ones
  (`Theme.paneLine`), where a message bubble and the panel's card are also
  outlined.
- Build the window as two columns, without a band across its top or a bar
  along its foot. The side list runs the window's height and carries the
  application's name on a strip that moves the window. The conversation's
  strip carries the project's name, its commands and the window's controls.
  A status bar that mostly said "Local workspace" is gone: what the
  application reports shows as a note over the conversation for six seconds,
  or for as long as it works.
- Give the side list rows a list's behavior: the whole row answers the pointer
  with a quiet fill, and the open row takes `Theme.rowSelected` rather than
  the selection blue. Keep the disclosure and folder distinct. Show the menu
  on engagement without replacing the row's icon. Use `Theme.navigationInk`
  for the current conversation or selected settings section in regular
  themes. Other rows brighten on interaction without gaining a second
  accent. Keep draft, approval and activity marks distinct. Check both pin
  states and Remove on unavailable projects. Keep overflow, search,
  refresh and disclosure quiet. Primary, disabled and inverted states retain
  their own readable foreground. The same quiet fill marks a toggle and the
  panel's current tab, whose accent underline went. High contrast fills
  nothing with `ToolBarHover`, so there these take `ToolButtonChecked`.
- Paint one quiet selection behind a side tab and its close button, but
  keep separate hit targets. Measure the full strip **without** the overflow
  button. Use the actual buttons’ implicit widths, not a separate font
  measurement. Change the interface size while a short label (e.g. Chat)
  is visible: it must not elide with room to spare. When the strip no
  longer fits, keep the active tab and offer all open
  pages by name. Match short labels without printing a second copy beside
  the full title; keep the number for named documents that need it.
  Keep the active tab's × even for one tab. A separate outward chevron
  hides the pane and keeps its tabs. After closing the last tab return focus
  to the main draft or file. Both the title button and the shortcut must
  offer the view menu, not an untracked Files pane. Reopen a side chat to
  check the draft. Test search, Esc and resizing back. Left and Right follow
  visual order only when a tab has focus. Mirror the floating pane as well
  as its controls.
- In Progress put the selected object's tasks and session-wide work before
  file details. Derive the heading and empty state from the displayed rows,
  not global activity. Elide paths and digests in the middle, expose their
  full text on hover and copy the original values. Check clipboard contents
  and temporary feedback, including a switch to another object.
- In a mirrored TextField, reserve the clear or reveal button's space on
  its physical side. Check both Arabic and a Latin query. Read the field's
  LayoutMirroring.enabled, not an incidental ancestor's mirrored property.
- Preview the proposed reading colors and font sizes in a single sample
  before saving. Use the same palette as the real view, not approximations.
  Open the theme list first and keep the size lists above their fields so
  the sample remains visible. The highlight previews a candidate; the check
  stays with the draft. Keep the form and menu still as the sample changes.
  Use the actual sample colors for fixed theme swatches, and distinguish
  following the workbench from following the desktop by shape.
  Confirm the settings page itself is still legible when previewing its
  opposite. Check large fonts and long translations with the footer visible.
  Size empty tool lists and short forms to their content; let longer forms
  scroll without moving the actions out of reach.
- Give related menus one icon column and mirror both text and insets.
  Keep commands legible when disabled, selected and under keyboard focus.
  Use the existing file accent for file pickers, not the entire row.
- Compare the same words at the same device scale, including selected and
  resting rows. Measure glyphs, weight and row pitch separately. A heavy
  selected label can look larger even if the point size never changes.
  Use regular text on the settings rail and mark selection with its fill;
  retain keyboard focus and high-contrast cues. At the default reading size
  aim for 30 logical pixels per navigation row, 1 between rows and a 32-high
  search field. Grow with font metrics. Do not shrink toolbar hit areas.
- Share the workbench's desktop reading font, script fallback list and
  metrics, not its process. Use native text rendering and check a mixed
  CJK/Latin table at 1× and 2×. Use the desktop size for controls; keep
  a default floor of 14 logical pixels for conversation and both composers.
  Start code one pixel below the default conversation size. Keep all three
  overrides independent and check that the settings
  preview agrees with the rendered text. Preserve fractional desktop sizes.
  Keep ordinary Markdown at regular weight so bold, links, code and headings
  remain distinct. Try a short prompt near a line break in English and CJK.
  If the reasoning support note won't fit beside the summary, start it
  on a new line as a unit. Measure at the note's own size and subtract
  any actions on that row. Return to one line when space permits.
- Scale notes, sheet headings and the welcome title relative to the interface
  (roughly 13, 16 and 22 at a 14 px base). Keep settings actions aligned with
  the form on both wide and narrow windows, including RTL.
- With no projects, present New and Open once, centered in the window.
  Put shortcuts and settings in the caption. A missing project folder is
  not an empty workspace: keep its recovery row accessible. Returning to
  the welcome screen must not toggle or resize the user's sidebar.
- Above those actions, use the official crescent and blade for the current
  background, not the Open glyph. Center the artwork optically: the weight
  is on the right even in Arabic. No plate, halo, extra wordmark or click
  target. Drop the mark before shortening the text or crowding either
  action. It does not belong to the first empty chat inside a project.
- Center the welcome title, supporting sentence and actions in the pane,
  a twelfth of its height above the middle. If the translation fits on one
  line in that column, let it. Limit longer, wrapping copy to 480 logical
  pixels. Check Chinese for a few characters stranded on a line by themselves.
  Show the native New and Open shortcuts on the empty workspace only. Let
  both hints go before wrapping the two actions. Keep the buttons at their
  natural widths, not two long bars. Verify mirrored key placement.
  Test the smallest window with both text sizes at 28 px. The welcome
  copy is interface text, not a chat message. Balance an almost-fitting
  line before leaving a few characters on their own. Give up the upward
  offset first; if the copy must scroll, keep both actions visible and
  the title clear of the window controls. At 200 and 232 px, check the
  sidebar too: shorten New and Open as a pair, retain full tooltips and
  accessible names, and restore the captions when the panel widens.
- Show who spoke by where a message stands. The person's words are in a
  bubble at the trailing edge, as wide as they are within four fifths of the
  column, in `Theme.userBubble` without an outline except in high contrast;
  an answer is plain across the column. A name is written only where it says more (a goal's round, a
  message inherited from the main conversation). The time, Copy and Quote
  show under a message while the pointer or keyboard is on it. A header in
  every bubble (a dot, a name, a time, a button) read as a form.
- Derive neutral surfaces from the reading background and ink. Compare the
  code panel, composer, question and navigation selection **side by side**.
  Keep the answer the first thing to read: quiet metadata and inline code,
  distinct syntax in fences. Don't tint every action or turn a span into a link.
- Use two to eight lines in main chat and two to four in side chat.
  Leave one complete line beside a pending side approval. Measure the
  laid-out draft, not the nominal font size. Include padding, margins
  and any second row of actions once. Group Add context and history
  with adjacent targets. Check an empty draft, a mixed-script draft
  past the cap and a return to empty. Check the top and bottom lines,
  the cursor and the tools when narrowing the rail. Reopen / from the
  same field. Restore or swap a parked draft below its own input. In the main chat, replace the generic save
  hint, not a pending approval. The shortcut reminder gives way first.
  Fit the label to the available pane; never size the pane from this
  reminder. Start at 800 × 560 with a stored draft and German 28 px UI.
  Confirm Send is inside the window and check the QML layout log.
  Scope and model pickers sit flat until hovered. Measure their actual
  rendered captions. Shorten the effort label before hiding a model ID;
  if the row still cannot fit, move the model and effort together with
  Send. Never middle-elide a translated command that already ends in an
  ellipsis. Check widths on both sides of the wrap point.
  Send (both panes) and Save reverse ink and paper. Secondary text actions
  such as Show source and compact Cancel use a neutral fill without an
  outline at rest or on mouse interaction. Keep a visible keyboard ring
  and explicit high-contrast edges. Standalone row tools stay flat until hovered.
  Check the icon on each face, not just its fill. Hover and press progress in the same
  direction; disabled actions must not look like hovered ones. In both
  contrast themes keep dedicated face, outline, check and focus roles.
- Test **Ctrl/⌘F** separately from prompt recall. Find literal text in what
  is read, not Markdown delimiters, raw events, drafts or collapsed history.
  Try repeated hits in prose and fenced code, a tall answer, a virtualized
  row, a streaming append and a narrow side chat. Verify wrap in both
  directions, focus on Escape, the normal selection after a hit, and clearing
  on session change. A search must never send or overwrite the draft.
- Start Find at the **selected occurrence**, not the first equal string.
  Use only a focused message's single-line selection, never a stale selection,
  draft or clipboard. Try a repeated literal such as `a+b` in fenced code.
  Keep a visible line still. If a jump leaves the middle of a reply, reuse
  the existing reading return; at the live end use Jump to latest instead.
  Select the final word of a short reply and open Find in a narrow pane.
  Measure after the bar takes its row, so Jump to latest doesn't cover
  a last line that should still be in view.
- Use a clear action on queries, not on drafts, credentials or output.
  Clearing returns to the same input, not the editor behind the popup.
  Check RTL, IME composition and a width too narrow for the clear glyph.
  In settings, Ctrl/⌘F and ↑/↓ should find and visit matching groups
  without starting a chat search or saving anything.
- Keep the scope of a workspace instruction above the writing surface.
  Put its label and **Restore defaults** inside the surface, apart from
  the page's **Cancel** and **Save**. Hide Restore on an empty draft
  without moving the first line. Restore edits the draft and can be
  undone. Leave the safety note outside the scrolling text. Check that
  visiting a search result keeps focus in search, entering it focuses the
  editor, and larger text still leaves the note and Save reachable.
- Preview a long or multiline question before recall, jump or rewind.
  Reserve the result rows first. Grow the preview away from the draft,
  keep the query and results still when changing rows, and scroll the
  plain text separately. Check the final visible line in Chinese and
  hide the preview when even two lines would crowd the results.
- Keep the query, count and previous/next/close controls on one surface.
  Keep speaker and case options in a compact menu (Alt+↓). Test the same
  words in a question, a reply and code, including a repeated selection.
  Keep the current occurrence when it still matches. Reset the options on
  close or conversation change; never pass a filter to the other pane.
  Keep compact hover faces, full targets and explicit contrast outlines.
  Open both panes' searches together. **Ctrl/⌘G** and its Shift variant
  must follow focus even in a draft. Only the search field takes **↑/↓**.
- Size a menu to its longest command (`ThemedMenu.fit`). At a desktop's 11
  point text a 230-pixel menu cut "Show project files in the sidebar".
- Let a project leave the side list. **Remove project…** stands last in the
  project's menu, after a separator, and its sheet names the project in its
  title, says what the removal keeps (the folder, the conversation and the
  memory in it, and that **Open project…** brings it back), shows the folder,
  and makes **Remove project** primary. Removing by itself deletes
  nothing, so the word is "remove", never "delete". The project that followed
  it opens; with none left the window shows its start page and the right
  panel closes.
- Offer what cannot be undone as a box that is never ticked for the person:
  the same sheet can also delete the Harness records (`.nd-harness`). While the
  box is ticked the sentence above it says what is deleted, what is kept and
  that it cannot be undone, and the button reads **Remove and delete**; the
  box is clear again each time the sheet opens, and is absent where there are
  no records to delete. A check box leads its label, so in a right-to-left
  layout its box stands at the right.
- Keep a listed folder that did not open as a row, in the quiet text color
  with a warning glyph; its tool tip gives the folder and
  the reason, a click tries it again, and its menu removes it. The window
  first answered such a folder with an error sheet at every start and no way
  to take it off the list.
- A row's tool tip leaves when the row is clicked or its menu opens and
  comes back with the pointer, so it never lies over the menu. A tool tip
  wraps at 460 pixels; a path with a reason ran past the window on one line.
- Show every string as plain text. A project's name comes from a file, a
  function's name from a binary and a summary from a model; a Qt Quick label
  left to its default lays such text out as markup when it looks like markup
  and fetches the image it names, so a name could call another machine by
  being displayed. Every `Label` and `Text` states
  `textFormat: Text.PlainText`, which `scripts/check_harness_qml_text.py`
  checks, and the window's engine has no network (`platform/OfflineQml.h`).
  A long title wraps to a second line before it is cut.
- Give a text input the application's own editing menu. From Qt 6.9 Qt Quick
  Controls opens a context menu of its own on a right click in a `TextField`
  or `TextArea`: the style's menu, with Qt's icons and Qt's words, beside
  menus that are the Agent's. Each input names `EditMenu` as its
  `ContextMenu.menu`: Undo, Redo, Cut, Copy, Paste and Select all in the
  themed menu and the Agent's catalogs, with Cut and Copy off for a field
  that hides what is typed. The check for the window's text requires it.
- Check the window with `neverd-harness-gui --capture`, which needs no display, on
  illustrative data in a private home: an empty workspace, a conversation, an
  empty project, a paused goal with queued inputs, each right panel and the
  settings sheet; in the four themes; in Chinese, German and Arabic; and at
  800 by 560 and just under 1100 wide. Hover, menus and sheets need the window
  on a private Xvfb. `--capture` exits with 1 and writes the reason to
  `harness.log` when the workspace cannot start.

#### Streaming a Harness reply

- Measure the first **visible answer** at the workspace, not the first SSE
  packet. Record interim text changes, completion and exact output separately.
  Model reasoning, heartbeat events and tool arguments are not answer text.
  A plain opening can request data, but should not be offered `submit_result`
  as a way to chat. Keep evidence, schema and goal checks on their own paths.
- Show one quiet line for waiting, writing or tool work in both transcripts.
  Match the run ID. Keep a fast tool's name visible between model steps,
  count simultaneous calls by their trace rows and keep logs behind a
  disclosure. Never fetch full records for a folded row. Use themed text
  and a small signal, steady in both high contrast modes. Do not add empty
  execution sections to new text-only replies.
- Date live work from the current matching reply, not from the time its
  delegate was created. Use one clock per visible transcript, no log reads
  and no speculative percentage. When reading above the tail, put elapsed
  time and steps in Jump to latest, not a second sticky bar. A deliberate
  visit to a running reply should leave a way back to the line being read.
  Test the run changing IDs, completion, both panes and a scrolled reader.
- For finished work, show the saved row count and any failure count before
  opening the trace. An old record with no counts must remain usable. First
  expansion keeps the last four rows plus exceptional, ongoing and inspected
  calls in their original order. Make the entire label a disclosure. Follow
  a stable call ID through refreshes. Release the detail and rows on fold.
  Do not load a log just to count it or copy arguments into the summary.
- Offer an outline only when the finished reply spans more than one viewport.
  Index the rendered document on demand. Headings and fences use text
  positions, not a second Markdown parser or first-match string lookup.
  An entry for plain text still needs a way back to the beginning or end.
  When testing a jump after folding a log, measure the departure just
  before choosing the heading. Hidden children can precede the frame
  that updates the list's extent; atYEnd alone does not prove reflow.
  Try duplicate headings, a heading-like code comment, a resize, and a chat
  switch. Returning should recover the original reading line, not a pixel
  offset from the old layout.
- Mix emphasis with ordinary words in a heading and render it repeatedly.
  Collect styles by position before applying them: changing formats during
  a QTextBlock fragment walk can merge runs and invalidate the iterator.
  Treat out-of-range QTextCursor warnings as a failed check even if the
  first screenshot looks right.
- Keep source flush left in a mirrored chat. In `MarkdownDocument` set the
  paragraph direction and absolute alignment on every line of a code frame,
  including punctuation-only lines. Do not add control characters to the
  text. Compare adjacent Arabic prose and a JSON fence containing an Arabic
  string. Check indentation and clipboard text separately.
- Keep code selectable in the reply. One quiet header carries language,
  line count when it fits, and two equal targets for reference and copy.
  Use the same 14 px marks and adjacent 28 px targets as the reply strip.
  Reserve space for the actions that are actually present. Use the panel's
  padding once, without an extra bottom margin below the last source line.
  Align language to the code frame's own padding; omit decorative glyphs
  that repeat the language label. Check for stray icons in the RTL sidebar
  with the first fence scrolled out of sight.
  Quoting uses the exact range without selecting it or sending a message.
  Keep actions on the trailing side in RTL. In a software-rendered transcript,
  isolate only glyphs at a clip boundary: a permanent layer can hide a
  visible icon at 2×. Check the normal, hovered and copied states in all
  four palettes.
- Render the first chunk without a second debounce timer. Extend only
  literal tails in place. Split a keyword across updates inside an open
  fence and check its color, selection and current copy target. Reparse
  structural edits and the final answer with Qt. Check CJK, RTL, theme and
  font changes, and the transition from code to a table.
- Follow small line wraps only at the live edge. A wheel notch, precision
  gesture or scrollbar drag must interrupt motion immediately. Send more
  text while paused and check that the same line stays put. Resume with
  **Jump to latest** or a deliberate scroll to the end.

## Resizing is part of the design

Content-heavy dialogs should support ordinary desktop resizing unless the task
requires fixed geometry. Set a useful initial size and a content-based minimum
instead of locking the whole dialog with `setFixedSize`.

- Resize from the window's edges and Qt's resize grip. A frameless Linux
  window resizes from every edge and corner, starting four pixels inside its
  visible edge, and under Wayland from its shadow band too. On Windows, check
  edge and corner gestures on the custom frame under the native desktop. Let
  additional width expose more content and additional height expose more rows.
  Stable navigation or action panes can retain their width while the content
  pane expands.
- Check height separately. At 640 × 480 in Offline package review, expand
  the registry in archive mode. A visible combo box once had only two
  pixels for its face; the registry fields had none. Keep full-height
  fields and enough table for the header and a row. Scroll the body and
  let command rows wrap at natural widths. Leave the review file commands,
  Stop and the status outside that scroll area. Repeat right to left and
  with a long translation; grow the window again and check that the
  scrollbar leaves when it is no longer needed.
- Hide the archive action and member together for a loose manifest; keep
  Container in reach. The details and disposition belong to a report,
  not to a filter match. At the default size, check the populated state:
  the table and details share the available height so both the current
  finding and its disposition fit. Try a filter before the rows arrive.
  Select the first visible model index on reset, not a position picked
  from a header that may still be laying out right to left. Filtering out
  the last row clears the details and shows **No results** over the
  viewport, never as a model row.
  Keep the splitter and disposition in place. Verify Clear and Return,
  including the high contrast and System themes.
- Check where extra width actually goes. In Binary comparison, inspect the
  two instruction columns at the same time. Expand them together, not the
  last address, and let a reader override the split by dragging a heading.
  Try a wide-to-narrow resize as well as a narrow start: a stretched column
  can retain its old width once the other columns alone exceed the viewport.
  Keep localized headings readable and scroll rather than hiding data.
  Use one comparison symbol and title in the window header. Align the
  input hint with the form instead of repeating the caption. Give the
  package review and recovery windows their own menu marks too. Label both
  graphs and keep Fit with the other flat commands.
  At minimum size, wrap command groups before wrapping individual commands.
  Keep the inventory still while scrolling the detail pane. Check both
  source columns down to the last control: a six-line editor can still
  have a status line or spin box painted over it. Test their actual bounds
  after switching tabs, narrowing the splitter and enlarging the font.
- Carry that row rhythm into comparison subwindows. Put the extra
  width into the note or paired text, not the last short status. Check
  both a heading drag and a resize. Use distinct tab symbols, not a
  colored decoration on every cell. A selected record should copy as
  one plain document. Keep the title, literal body and quieter metadata
  separate during formatting: try %1, %2, blank lines and literal tags
  in the body, select text and switch themes. Test both empty history and
  a filter miss. Clear with the mouse and keyboard; keep other filters,
  scope and any draft. A clear affordance is not a command to reset all.
  Hover the same area that a click selects. For a whole row, cross
  a column boundary without a flicker. Keep the selected fill and
  high-contrast outline intact. When a new filter invalidates a detail
  tab, return to the list and clear the old detail before results arrive.
- In IR reference, use navigation ink on the categories. Give operations
  the code font, not a column of syntax color. Shrink the window with the
  selected entry at the bottom, then repeat after scrolling away from it.
  Only the first case should follow the selection. Share the explanation
  style with Instruction inspector: the family belongs beside the title,
  in body type. In a small split view check the first sentence below the
  table, not just the heading. Keep the splitter draggable.
- For function graphs, keep the current frame and overview marker quieter
  than the route. Check the highlighted path, then click it: the selected
  path is a distinct stroke. Compare both strokes and the current frame
  with the canvas at 3:1 or better. Retain the high contrast palette and
  leave branch semantics alone.
- In Version comparison graph, give the snapshot labels and branches room
  beside the count and the function names room beside the address and totals.
  Share extra space between the names, not a trailing count. Reserve
  space for UTC dates. Keep the middle of similar release names visible
  before scrolling horizontally. Respect a width the reader has dragged.
  Test both paging directions before and after a layout direction change.
  In the release editor, verify that the translated Choose command and a
  typical snapshot name fit together at a larger font. Reserve space from
  font metrics, not from the longest label in the project. For a very long
  name, keep the full label in the tooltip and accessible name.
  Fit two snapshots with a visible line between them. Fit three at normal
  text size when the viewport allows it. Match the short ID to the table.
  Highlight the current report line and the current snapshot separately;
  a selection must not change zoom. Recheck on a theme change, including
  both high contrast themes. Diagram placement never implies chronology.
  Keep the paging controls out of a pane until it has a query. An empty
  result, a pending request and a failed page all still have a query. Keep
  the row count and retry action in place in those states. In
  `LineagePageView`, share one row between a short range and the page
  controls. In a narrow pane or under a long diagnostic, move the controls
  down together. Keep the message in plain text and let it wrap. Check the
  narrow snapshot pane and the wider function pane in the same window.
  After switching to Releases, check both the selected row and every
  visible button against its ancestors in the same `QTRY_VERIFY2`. The row
  can fit before Qt adjusts the outer window. Run without screenshots too:
  a wait before a grab can hide an early geometry check.
- Wrap plugin registration and selection commands as two tasks before
  breaking either group. Size a changing verb from **both** translated
  button hints. Browse enabled, disabled and no-match rows at a wrap
  threshold; compare the next button and the query, not just the text.
- Finish the heading explicitly in a selectable transcript. An optional
  version or author may be empty; inserting an empty run does **not** set
  the cursor's format for the next paragraph. Check the body font of an
  ID-only record as well as a full record. Set panel padding once, without
  a second document inset, and preserve selection on theme changes.
- Use the themed confirmation mark on dialog surfaces, not the white tick
  designed for filled checkboxes. Check both the title and the footer in
  high-contrast light after switching an open window from dark.
- Plugin manager puts the transcript beside its list when the splitter has
  a full manager width to itself. At smaller sizes they stack. Turn the same
  splitter so selecting text survives the change. Drag the handle, filter
  to no results, resize and clear the filter. After the pending Qt layout,
  check the actual widths of both panes, not just their visibility. Unlike
  a command's optional English alias, a plugin's ID or path may be the only
  evidence of a match. Check the painted excerpt, not just its data role,
  with the hit near the end of a long filename.
- Remember a user's chosen size where useful. Bound restored dimensions to
  the available screen, and save normal geometry when closing a maximized
  window. Avoid persisting a size that makes controls unreachable.
- Check the minimum, initial, and enlarged sizes. Text may elide; controls,
  shortcut hints, and hit targets must remain usable. Drag overlays, empty
  states, and keyboard focus must track the resized viewport.

## Verify rendered behavior

Use the real Qt implementation, fonts, and theme. A browser mockup or source
diff does not establish the appearance of a Qt widget.

1. Build the affected GUI targets and inspect real captures in all four palettes at
   100% and a fractional scale such as 125% or 150%. At 100%, thin lines and
   icon strokes must cover whole pixels, and at a fractional scale chrome
   borders and hairlines must still take whole device pixels (see "Crisp lines
   on the pixel grid").
   Check long names, empty content, disabled actions, selection, hover, and
   keyboard focus as relevant.
2. For resizing changes, exercise a mouse gesture, content expansion, minimum
   size, and reopening. Use isolated settings so previews and tests do not
   replace the user's preferences or recent-file history.
3. Inspect actual text and widget geometry. Integer font-metric rounding can
   cause a needless ellipsis; verify the final date or shortcut rather than
   assuming its measured width fits. Scrollbars may already be polished before
   an object name is assigned; repolish a scoped widget if its QSS rule does
   not take effect, and confirm the result in pixels.
4. Use existing theme/icon checks and focused interaction regressions. Add a
   test for observable behavior such as drag resizing, not for a preferred
   color literal or a screenshot's exact pixel arrangement.
5. Compare before and after under one layout. Capture both builds from copies
   of `NeverD.conf` and `desktop.json` in an isolated configuration directory,
   because the user's live layout changes between runs, and wait until slow
   regions such as the navigation band have painted.
6. Test window-manager behavior, such as edge resizing, maximizing, full
   screen, and dialog attachment, under a real compositor. On Linux, keep the
   desktop session's `XDG_CURRENT_DESKTOP` and `XDG_SESSION_TYPE`: Xvfb has no
   window manager, and without those variables Qt picks a different window
   decoration and the GNOME-specific code stays off. On Windows, use the
   native desktop checks in the [Windows desktop notes](windows.md).
7. Review without touching the user's desktop in a private headless GNOME
   Shell (`gnome-shell --headless --unsafe-mode --wayland` on its own D-Bus
   session, as `tools/neverd-gui/tests/run_wayland_docking.py` starts it),
   capturing through `org.gnome.Shell.Screenshot` and sending input through
   Clutter virtual devices from `org.gnome.Shell.Eval`. Measure a suspected
   shift in pixels, such as the first column of a hovered row's text against
   its neighbors', instead of judging it by eye.
8. Check control states in a state gallery: a throwaway `main` linked against
   the build's `libneverd_gui_app.a` that calls `Theme::instance().apply()`
   and grabs each control offscreen at rest, under the pointer
   (`QTest::mouseMove`), pressed, with keyboard focus
   (`Qt::WA_KeyboardFocusChange` on the window, then
   `setFocus(Qt::TabFocusReason)`), checked and disabled, in both themes.
   The headless shell never paints `:hover`; a private `Xvfb` display does,
   under a real pointer (`QT_QPA_PLATFORM=xcb`, `xdotool mousemove`, `xwd
   -root`), and never touches the user's desktop. A `QDialog` keeps a single
   `:default` button, so host the controls in a plain `QWidget`. Measure
   contrast from the rendered pixels, and compare before and after from the
   same gallery. The offscreen screen is 800 by 600, which narrows a
   `QMessageBox` (its width limit is the screen's width less 480 pixels);
   judge message boxes in the real session.
9. Survey languages with a throwaway replacement for
   `tests/WidgetsProbe.cpp`, linked into a private copy of `neverd-gui` and
   started with `--widgets-test` offscreen on a full-size screen
   (`QT_QPA_PLATFORM=offscreen:configfile=<json>` with a `screens` entry of
   1920 by 1080). For each language, call `applyLanguage`, trigger every
   dialog command, and for each window flag a label narrower than its
   `minimumSizeHint`, a button narrower than its `sizeHint`, a heading
   narrower than its `sectionSizeHint`, and a visible menu bar or toolbar
   extension button; save a capture. Log every text as well, the main
   window's hidden panes and menus included: a text equal to English in every
   other language is either missing from the catalogs or written once and
   never set again, and the catalogs tell which.

10. Render a dialog in the states that matter with a throwaway driver linked
    against the build's `libneverd_gui_app.a`: construct the real dialog,
    drive it through its states (as it opens, with its inputs chosen, with
    its results and a selection), and grab each in both themes. Give it the
    worker of a qualified bundle and private `XDG_*` directories, and private
    copies of its input files, since comparing writes sidecars beside them.
    Set the application font to the desktop's size first (see "Judging a
    look"). A dialog that sets `Qt::WA_DeleteOnClose` must not be closed
    from a stack-allocated object. To show the build before a change from
    the same build directory, link the driver with objects compiled from the
    old sources ahead of the archive.
11. To see every window, link a probe in place of `tests/WidgetsProbe.cpp`
    that walks the commands, docks, menus and the buttons that open further
    windows, and saves each window's picture and widget tree ("Auditing
    every window"). Run it in a copy of a qualified bundle, on a private copy
    of a real program, with private `XDG_*` directories; it reaches the
    probe through `--analysis-test`. Have the executable report the
    desktop's font size from the start, keep a frozen copy of the build and
    its sources so the baseline can be captured again after the probe gains
    a part, and compare before with after per window: first the widget
    trees, then the pixels. Never start two runs at once on one input
    directory, and stop a run by its process id.
12. Put Pseudocode beside another dock. Move focus between their contents
    without changing either page. In Light+ and Dark+ the stronger title
    must follow focus without a stripe or a shift of the close button.
    In both high contrast themes each current tab keeps its top edge.
    Hover the representation selector, open it, dismiss with Escape and
    reach it by Tab. Check the chevron, hover and open fills, and focus
    outline against the adjacent tools. Compare with a framed dialog combo.
    An idle selector grabbed alone has transparent edge and fill in ordinary
    themes; grab the whole toolbar to judge it on its actual background.
    Run `dockTabTitleFollowsPaneFocus` and
    `codeSelectorReadsAsAToolRatherThanAField` in `neverd-gui-appearance-tests`
    at 100%, 125%, 150%, 175% and 200%.

When reporting an audit, connect each finding to its consequence and proposed
change: for example, a timestamp beside the filename hides a build suffix, so
move metadata below it. Separate observable defects from aesthetic judgment.
Show the actual result and state what was verified. Avoid promising objectively
perfect aesthetics or using decorative effects as a substitute for hierarchy.

## When the Qt version changes

A new Qt changes what the workbench shows and how it answers input without a
line of ours changing. The move from Qt 6.8.3 to 6.12 changed seven things a
person would notice; none of them failed a test before it was looked for.

Compare the two versions before trusting either:

1. Build the same source against the old Qt and the new one. A second
   worktree with the version floors lowered serves for the old side; it is
   never committed.
2. Capture every window with both builds: the audit probe of "Auditing every
   window" and `NEVERD_APPEARANCE_CAPTURES`. Run each build twice first to
   learn what differs between two runs of one build (times, free disk space,
   temporary paths), and compare pixel data, colors apart from alpha: a
   capture can gain an alpha channel and still show the same colors.
3. Read the differences by window, sizes first. A dialog that changed width
   is a finding; a column one pixel wide where a caret stands is not.
4. Run the GUI test programs inside a real compositor with both builds, and
   drive the application there with real pointer and key events. A test that
   opens a popup without an input event fails on the newer Qt under Wayland
   for its own reason, and a wheel's notch arrives differently than a test
   builds it.
5. Read Qt's own changes where this application leans on it: the style sheet
   style, the common and Fusion styles for every metric and element the
   workbench style overrides or sets to nothing, and the platform plugin's
   input and window code. A metric set to nothing is a place where Qt's
   default stood in, and the default can go.
6. Prove each cause in Qt's source and each fix by a test that fails with the
   fix taken out.

What 6.8.3 to 6.12 changed, and where the answer lives:

| What a person saw | Why | Where it is answered |
|---|---|---|
| A black band where a window's shadow fades | A Wayland surface keeps the pixel format its native window was made with, and loses its alpha channel unless that was asked first | `WindowFrame::attach` makes the native window again |
| A tab's close button against the tab's edge | The common style stopped keeping four pixels beside a tab's buttons when `PM_TabBarTabHSpace` is none | `WorkbenchStyle::subElementRect`, `kWorkbenchStyleTabButtonInset` |
| A spin box 18 pixels wider, its number against the frame | The style sheet adds the buttons' width to the box itself, and 6.12.0 places the editor from the box's edge | `theme.qss` keeps no padding for the buttons; `insetSpinBoxText` |
| No frame on a table's current cell or a tree's current row | The style sheet names itself as the proxy while the base style draws an item, so the frame meets the sheet's `outline: none` | `WorkbenchStyle::drawControl` frames the item itself |
| Find in view too narrow for its own text | `show()` on an open dialog no longer fits it again, and a width set on a dialog for its title takes the layout's minimum off it | `FindInViewDialog::search` fits the dialog once it has named its view |
| The listing and pseudocode scroll half a line a notch | A wheel's notch on Wayland also carries the compositor's distance as pixels | `WheelInput::measuresPixels`; a notch is as many lines as Qt's lists scroll rows |
| A foreign menu in the Agent's text inputs | Qt Quick Controls give every text input a context menu | `EditMenu.qml` |

Left as Qt now draws them, each a pixel or a few: check boxes and radio
buttons one pixel smaller (Fusion no longer etches disabled text), a caret in
the text's own color, a push button's menu chevron three pixels further in, a
tab's icon painted through its engine, and Qt's own color and font dialogs.

A dialog that fills itself in after it opens fits itself then, with its
layout brought up to date first (`layout()->activate()`, then
`adjustSize()`): a second `show()` does nothing from Qt 6.11. Widening every
framed dialog whenever its layout asks was tried and dropped: a dialog would
then jump wider with each longer status text and never come back.

## References and implementation

- [NN/g: visual design principles](https://www.nngroup.com/articles/principles-visual-design/)
  — scale, hierarchy, balance, contrast, and grouping.
- [Fluent 2: layout](https://fluent2.microsoft.design/layout)
  — spacing, optical alignment, and responsive content allocation.
- [Microsoft: alignment, margins, and padding](https://learn.microsoft.com/en-us/windows/apps/develop/ui/alignment-margin-padding)
  — fluid layout with deliberate minimum sizes and consistent gutters.
- [Microsoft: icon design](https://learn.microsoft.com/en-us/visualstudio/extensibility/ux-guidelines/images-and-icons-for-visual-studio#style-details)
  — simple metaphors and consistent visual weight across a family.
- [Qt: QDialog resize grip](https://doc.qt.io/qt-6/qdialog.html#sizeGripEnabled-prop).
- [Visual Studio Code: theme color reference](https://code.visualstudio.com/api/references/theme-color)
  — the roles behind its surfaces, borders, and state colors.
- Visual Studio Code's own sources for its states:
  [button.css](https://github.com/microsoft/vscode/blob/main/src/vs/base/browser/ui/button/button.css)
  (a disabled button at 40%),
  [menu.ts](https://github.com/microsoft/vscode/blob/main/src/vs/base/browser/ui/menu/menu.ts)
  (the secondary treatment of shortcuts), and the
  [Dark Modern](https://github.com/microsoft/vscode/blob/main/extensions/theme-defaults/themes/dark_modern.json)
  and [Light Modern](https://github.com/microsoft/vscode/blob/main/extensions/theme-defaults/themes/light_modern.json)
  button colors.
- [Windows guidelines: dialog boxes](https://learn.microsoft.com/en-us/windows/win32/uxguide/win-dialog-box#disabling-or-removing-controls-vs-giving-error-messages)
  (remove a control users do not expect to apply, disable one whose state
  changes often) and
  [command buttons](https://learn.microsoft.com/en-us/windows/win32/uxguide/ctrl-command-buttons)
  (the default button, at most two widths in a window).
- [Visual Studio Code: views](https://code.visualstudio.com/api/ux-guidelines/views)
  — buttons only for primary actions, and few of them.
- [WinUI theme resources](https://github.com/microsoft/microsoft-ui-xaml/tree/main/controls/dev/CommonStyles)
  — `Common_themeresources_any.xaml` and the Button, TextBox, ComboBox,
  CheckBox and ToggleButton resources give Windows 11's disabled fill,
  stroke and text for each control.
- [Fluent 2 button styles](https://github.com/microsoft/fluentui/blob/master/packages/react-components/react-button/library/src/components/Button/useButtonStyles.styles.ts)
  — sizes, minimum widths and state tokens.
- Qt 6.8 behavior the rules above rely on, in `qstylesheetstyle.cpp`
  (`pseudoClass()` sets `:hover` only for enabled widgets; `CE_MenuItem`
  draws a shortcut with its label's pen; `CC_ToolButton` paints a bordered
  tool button without a focus rectangle), `qmessagebox.cpp` (a message box
  is at most the screen's width less 480 pixels), `qheaderview.cpp`
  (headers default to `Qt::ElideNone`), `qfusionstyle.cpp`
  (`PE_FrameFocusRect` draws only with `State_KeyboardFocusChange`),
  `qmenubar.cpp` (`calcActionRects` mirrors each item within the bar's
  current width, which `sizeHint()` then measures) and
  `qoffscreenintegration.cpp` (the `configfile` platform option and its
  `screens` array).
- [CSS Color 4: OKLab and OKLCH](https://www.w3.org/TR/css-color-4/#ok-lab)
  — a perceptual space for related categorical colors.
- Local examples: [QuickStartDialog.cpp](../../../../tools/neverd-gui/app/QuickStartDialog.cpp),
  [ChromeColors.def](../../../../tools/neverd-gui/app/ChromeColors.def),
  [ThemeColors.def](../../../../tools/neverd-gui/app/ThemeColors.def),
  [theme.qss](../../../../tools/neverd-gui/resources/theme.qss),
  [IconSet.def](../../../../tools/neverd-gui/app/IconSet.def),
  [Docking.cpp](../../../../tools/neverd-gui/app/Docking.cpp),
  [WorkbenchStyle.cpp](../../../../tools/neverd-gui/app/WorkbenchStyle.cpp), and
  [GUI testing guidance](../../../../docs/testing.md#gui-function-lists-and-navigation).

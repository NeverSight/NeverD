# Installation source

- Repository: https://github.com/TheQtCompanyRnD/agent-skills
- Upstream path: `skills/qt-ui-design`
- Commit: `71d6c10da78b9a764468ae11c86ab3bc4ca4921f`
- Installed: 2026-09-09
- Method: Codex skill-installer, Git sparse checkout

The upstream skill files were originally installed without modification. NeverD
now adds a desktop design profile in `references/neverd-desktop.md` and Windows
native-frame notes in `references/windows.md`, and routes to them from
`SKILL.md`. The Windows notes were added on 2026-10-26 from NeverD PR #1805.
Section 1.6 of `SKILL.md` and the crispness item in its
audit checklist are also NeverD additions, drawn from an audit of NeverD's
icons. The states item in the same checklist is a NeverD addition drawn from a
review of NeverD's control states on 2026-11-09; the profile's "Control
states" section holds its rules. The languages item beside it comes from the
same day's survey of every dialog in every bundled language, and the
profile's "Languages and direction" section holds its rules. Section 1.7 of
`SKILL.md` and the disabled-look, command-load, Return-key and seams items in
that checklist are NeverD additions from the review of Binary comparison on
2026-11-12, measured against the sources of Windows 11's, Fluent 2's and
Visual Studio Code's control states; the profile's "Control states" and
"Judging a look" sections hold NeverD's values and the user's verdicts.
Section 1.8 and the every-window, default-at-open and one-drawing items come
from the audit of every NeverD window on the same day; the profile's
"Auditing every window" section holds what it found, what it left, what
keeps its fixes and their checks true on Windows and macOS, and the user's
correction that every window keeps one accent, which section 1.7 now states
as a look apart from the Return key. The profile's "Style at a glance"
section, added on 2026-11-14, gathers NeverD's color roles, type and sizes
and the rules every window keeps on one page, each pointing to the section
that holds its reasons. Its "Plugin views and the Agent" section, also
added on 2026-11-14, records the floating entry point, movable panels, code
fonts in plugin views and the rules a Qt Quick window shares with the
workbench. The
upstream copyright, license, and general guidance are retained. This
file records installation provenance and those local additions. The local
`references/macos-qt.md` guide records Cocoa menu defaults, precision input,
platform font sizes, docking style inheritance, Retina capture sampling and
native validation constraints reproduced in NeverD; `SKILL.md` routes macOS
work to it.

Section 1.9 of `SKILL.md` and the floating-panels and conversations items
in its audit checklist are NeverD additions from the review of the NeverD
Agent's workbench conversation on 2026-11-14 and 2026-11-15: where a
floating panel opens, how it goes with the person into focus mode, and the
conversation laid out as Visual Studio Code's chat view. The section's last
rule and the conversation-windows item came on 2026-11-15 from reshaping the
Agent's own window after OpenAI's Codex desktop application: the shapes of a
window that holds a conversation, with the product's own colors. The profile's
"The Harness window" section records NeverD's values. The rule on lists
the application keeps, the rule on text the application did not write, and
their two checklist items came the same day from adding project removal to
that window and from finding that a project's name could make it fetch an
image.

The profile's "When the Qt version changes" section and the first rule of
"Plugin views and the Agent" came on 2026-11-16 from comparing the workbench
built against Qt 6.8.3 and Qt 6.12, window by window and under a real
compositor, after the move to 6.12 took a window's shadow.

Section 1.10 of `SKILL.md` and the modes item in its audit checklist are
NeverD additions from the pseudocode window's Fast toggle on 2026-12-01: a
mode that makes a view another way is a toggle beside the view's selector,
one for every window, and says what made the content, why an item fell back
and why an input cannot have it. The profile's "Workbench chrome" section
records NeverD's values for that toggle. The rule that a control holding a view, such as a padlock, stands at the
end of the view's row, and that a less exact mode starts off, came the same
night from the user's look at that window. The rule in section 1.7 that every region that folds folds back from
the same gutter marker as the code's blocks, and its checklist item, came on
2026-12-02 from the declarations of the pseudocode window, which opened on a
click and had no way back with the mouse. The rule in section 1.7 that a tool button that is on, pressed or holding
its menu open takes a neutral gray a step beyond the hover gray, and its
checklist item, came on 2026-12-02 from the user's look at the pseudocode
window's Fast toggle and Optimization menu in the selection blue. The rule in section 1.7 that every list of the program's objects shows
each row's icon in its first column, and its checklist item, came on
2026-12-02 from the user's look at Segments, Names and Strings beside
Functions. The rule that no icon accent is violet or lavender, and the extension of
row icons to every list, came the same day from the user's looks at the
pseudocode tab's braces and at the remaining lists. The rules in section 1.7
that a row of commands inside a view is that view's toolbar and keeps
margins and spacing of its own, and their checklist item, came the same day
from the user's look at Computed strings' row, whose buttons met face to
face. The rules in section 1.7 on a tab page that opens with controls and on
a status line's action, the measurement of touching controls in section 1.8
and its checklist item came the same day, when the user asked for every
other window with the same fault. The status line rule first said to make the
action a flat button with an icon; the user found the icon jarring and the
old face fine, so it now keeps the face, trimmed to the line's height.

On 2026-12-12 the NeverD window review added the empty-filter check in
section 1.8 and the desktop profile's guidance on dialog controls and
translated commands. The review of Pseudocode's tab and selector together
led to the split-view guidance in section 1.7, its checklist item and the
profile's rendering checks for pane focus and toolbar choices.

On 2026-12-16 the Harness review added the caption, command menu and
transcript checks to "The Harness window" in the desktop profile. The
glyphs are Microsoft Codicons 0.0.36; see THIRD_PARTY_NOTICES.md. The Qt
implementation is local, informed by the public command pickers in Codex
and Grok Build and the Markdown view in VS Code.

The next pass added prompt recall, wheel and trackpad checks, selection
during streamed Markdown and smaller caption ink. The workbench launcher
shares the Microsoft comment Codicon with the Harness and no longer puts
two button faces around it. Check both regular and high-contrast states.

The Harness title strip review separated the painted button face from
the pointer target. Check the toolbar and both sets of caption controls
using the local implementation and the existing Microsoft glyphs.

The subsequent Widgets review carried that geometry across the main frame,
dialogs and docks. Check both toolkit implementations of tooltips against
the same workbench colors, including the outline in both contrast themes.

The Harness typography review compared the same navigation labels in
the supplied Codex screenshot and a native Retina capture. The desktop
profile records the resulting type and spacing checks. No external fonts,
stylesheets or images were added.

The model settings review compared the supplied Codex settings layout with
Harness at the same scale. The desktop profile now covers automatic token
budgets, manual overrides and narrower gateways. The catalog provenance and
license are in THIRD_PARTY_NOTICES.md. The follow-up model picker review
used the names returned by Morph and its published route specifications.
Only local text labels and existing palette roles were used.

The Harness streaming guidance comes from NeverD's workspace and Qt tests:
compare public text with a checked tool result, append code while selected,
and interrupt automatic scrolling in both chat views. No external UI code
or artwork was added.

The inline editing checks use NeverD's main and side conversations, workspace
persistence tests and the existing Microsoft Codicons edit path from the
workbench. No additional icon pack or network assets are required.

The Harness color and conversation-find review compared the supplied Codex
screenshot and the public [appearance](https://learn.chatgpt.com/docs/reference/settings)
and [shortcut](https://learn.chatgpt.com/docs/reference/commands) references.
The palette uses NeverD's chrome and listing roles. The interaction uses Qt
text selection and the existing local Codicons; no external assets were added.

The reading-size controls and side-chat shortcut follow the
[Codex shortcut reference](https://learn.chatgpt.com/docs/reference/commands).
The edit bubble follows the proportions in a user-supplied Codex screenshot.
Its actions keep NeverD's local edit behavior: Save does not send a message.
Question navigation, live-edge labels and expandable usage were designed and
checked against NeverD's own Qt conversation views. They reuse existing
Codicons and theme roles; no third-party code or assets were imported.

The passage actions and draft reference previews are local Harness designs.
The comparison used the [desktop commands](https://learn.chatgpt.com/docs/app/commands)
for side chat and find. The strip reuses NeverD's existing context-menu
actions and bundled Codicons. No external assets or source were added.

The return-to-reading control, per-question index, quote anchors and reply
spacing are local Harness refinements. They use the existing Qt renderer,
theme roles and bundled Codicons without new third-party code or artwork.

The 1.53 composer checks reflect the Qt progress-notification and resize
regressions in NeverD. [Codex's command picker](https://github.com/openai/codex/blob/main/codex-rs/tui/src/bottom_pane/command_popup.rs)
was a behavior reference for retaining a choice across refreshes. The Qt
implementation uses NeverD's own components, theme roles and existing icons.

The 1.54 Find checks use the [Codex shortcut list](https://learn.chatgpt.com/docs/reference/commands)
as a reference for Find, Next and Previous. Starting at the selected
occurrence, independent pane navigation and returning to the reading line
are local Harness decisions. No external code or assets were imported.

The 1.55 selection and picker checks come from NeverD's own Qt Quick
regressions for the main and side composers. No external code or assets
were added.

The 1.56 follow-up checks use [Codex's queuing guidance](https://learn.chatgpt.com/docs/prompting)
as a reference for editing and rearranging pending messages. The pause,
resume and captured-context behavior belongs to Harness. No external code
or assets were used.

The 1.57 caption review compares user-supplied Codex and Harness screenshots.
The Quick layout, project toggle and checks are local work; no code or assets
were taken from Codex.

The 1.58 caption review uses the user's screenshots and local Qt renders
of the one-line and two-line alternatives. [Codex keyboard shortcuts](https://learn.chatgpt.com/docs/reference/commands)
informed the previous/next chat gesture. Project scope, draft handling and
the shared caption geometry are local decisions. No code or assets were imported.

The 1.59 review uses the user's saved-model and goal screenshots and local
Qt renders. Compare [DeepSeek Harness](https://github.com/deepseek-ai/deepseek-harness/blob/master/packages/goal/goal/README.md),
[Claude Code](https://code.claude.com/docs/en/goal),
[Codex](https://learn.chatgpt.com/docs/config-file/config-reference) and
[Grok Build](https://github.com/xai-org/grok-build/blob/main/crates/codegen/xai-grok-pager/docs/user-guide/04-slash-commands.md#goal)
for the distinction between goal continuation and token budgets. The 20-round
default at that revision was a local choice, not a shared standard. No external code or assets
were imported.

The 1.60 review compares [Codex chat commands](https://learn.chatgpt.com/docs/reference/commands)
with the existing Harness sidebar and conversation shortcuts. The caption
chevron, Ctrl+K binding, title-only project search and wheel distances are
local design decisions tested with Quick input events and four themes.
No external code or assets were imported.


The 1.61 review uses the same public references as 1.59, plus local
Harness runs with scripted model replies. The 256-round default, three
automatic review attempts, evidence quotations and stall indicators describe
NeverD's own policy, not a reproduction of another client's design. No
external code or assets were imported.

The 1.62 review uses isolated NeverD goal runs with the configured Morph
model and reproducible local fixtures. Compact stop reasons, selectable
review text and the checks for renumbered evidence are NeverD additions.
No external code or assets were imported.

The 1.63 review compares [Codex commands](https://learn.chatgpt.com/docs/developer-commands?surface=cli)
and [Claude Code commands](https://code.claude.com/docs/en/commands) with
NeverD's existing Markdown view. The tool-mode control uses the user's
composer reference and NeverD's own capability and approval rules. See
[Codex permissions](https://learn.chatgpt.com/docs/agent-approvals-security)
and [Claude Code sandboxing](https://code.claude.com/docs/en/sandboxing)
for the distinction between a tool policy and process isolation. No external
code or assets were imported.

The 1.64 model-form review compares [Codex model selection](https://learn.chatgpt.com/docs/developer-commands?surface=cli)
and [Claude Code effort controls](https://code.claude.com/docs/en/model-config).
NeverD keeps effort changes in its existing save/cancel form. See also
[Qt Quick ScrollBar](https://doc.qt.io/qt-6/qml-qtquick-controls-scrollbar.html)
for positioning an attached bar independently of the scrolling content.
No external code or assets were imported.

The 1.65 conversation review compares [Codex commands](https://learn.chatgpt.com/docs/developer-commands?surface=cli)
and [Claude Code commands](https://code.claude.com/docs/en/commands).
[Grok Build rewind](https://github.com/xai-org/grok-build/blob/2bdd1d6a6369de0e8c68132ea4539e9abd9e14a8/crates/codegen/xai-grok-pager/src/app/dispatch/rewind.rs)
informed the question picker and confirmation; NeverD keeps the source
as a separate chat. Compare the opt-in advisor in the
[Claude Code changelog](https://code.claude.com/docs/en/changelog) and
[Pi advisor extension](https://github.com/philipbrembeck/pi-advisor).
The isolated one-shot request, tool limits and scrolling distances are
NeverD choices. No external code or assets were imported.

The 1.66 pass compares [Codex model and effort selection](https://learn.chatgpt.com/docs/codex/cli),
[Codex rename keys](https://learn.chatgpt.com/docs/reference/commands),
[Claude Code effort settings](https://code.claude.com/docs/en/model-config)
and [page navigation](https://code.claude.com/docs/en/keybindings).
NeverD shares the saved profile across both composers, stages tool access
in General and reserves the draft's editing keys. Wheel timing and nested
scroll handoff are local Qt choices. No external code or assets were imported.

The 1.67 review compares the [Codex effort shortcut](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code effort commands](https://code.claude.com/docs/en/model-config).
Protocol references: [OpenAI](https://developers.openai.com/api/reference/resources/chat/subresources/completions/methods/create),
[Anthropic](https://platform.claude.com/docs/en/build-with-claude/effort)
and [DeepSeek's native effort aliases](https://api-docs.deepseek.com/guides/thinking_mode/).
The explicit slash retry, local argument picker and focus behavior are
NeverD decisions. No external code or assets were imported.

The 1.68 review compared the [Codex effort shortcut](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code effort controls](https://code.claude.com/docs/en/model-config#adjust-effort-level).
The single-column menu, translated command arguments and pointer handoff
are NeverD choices. See Qt's [HoverHandler](https://doc.qt.io/qt-6/qml-qtquick-hoverhandler.html).
No external code or assets were imported.

The 1.69 review compared [Codex prompt recall](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code's classic reverse search](https://code.claude.com/docs/en/interactive-mode#reverse-search-with-ctrl-r).
NeverD keeps ↑ for its picker, limits recall to the active chat and never
sends a result on selection. No external code or assets were imported.

The 1.70 review compared [Codex conversation search](https://learn.chatgpt.com/docs/reference/commands)
with the [Claude Code transcript viewer](https://code.claude.com/docs/en/interactive-mode#transcript-viewer)
and [copy command](https://code.claude.com/docs/en/commands). The per-reply
outline, compact trace policy and direct block references are
NeverD choices. The list glyph reuses the repository's Microsoft Codicons
list-unordered path from tools/neverd-gui/resources/icons/view_list.svg.
No external implementation was imported.

The 1.71 review compared [Codex chat shortcuts](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code desktop session organization](https://code.claude.com/docs/en/desktop#organize-and-find-sessions).
The project-scoped pin state and snapshot filters belong to NeverD. The pin
and activity paths reuse pin.svg and sync.svg in tools/neverd-gui/resources/icons
from the same Microsoft Codicons set already credited in the Harness
notices. No external implementation was imported.

The 1.72 review compared [Codex chat navigation](https://learn.chatgpt.com/docs/reference/commands),
[Claude Code prompt stashing](https://code.claude.com/docs/en/interactive-mode)
and [background tasks](https://code.claude.com/docs/en/desktop#watch-background-tasks).
The [VS Code color reference](https://code.visualstudio.com/api/references/theme-color)
informed the use of distinct state roles. NeverD uses its own ChromeColors
and existing Codicons. Persistent draft exchange and the return marker
are local designs; no new assets or implementation were imported.

The 1.73 review used [Fluent 2 proximity and spacing](https://fluent2.microsoft.design/layout)
and [type hierarchy](https://fluent2.microsoft.design/typography),
[VS Code view actions](https://code.visualstudio.com/api/ux-guidelines/views)
and [Linear's sidebar and border review](https://linear.app/now/behind-the-latest-design-refresh).
These are design references only. The measured column, tool wrapping and
draft footer came from local Qt captures. No outside code or assets were added.

The 1.74 review compared the [Codex command menu](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code slash filtering](https://code.claude.com/docs/en/commands).
Qt's [input method events](https://doc.qt.io/qt-6/qinputmethodevent.html)
and [TextEdit editing signal](https://doc.qt.io/qt-6/qml-qtquick-textedit.html#textEdited-signal)
informed the separate commit and preedit checks. The Harness keeps its
existing conversation shortcut and local actions. No code or assets copied.

The 1.75 review compared [Codex MCP status](https://developers.openai.com/codex/mcp/)
with [Claude Code setup diagnostics](https://code.claude.com/docs/en/troubleshooting).
[VS Code color roles](https://code.visualstudio.com/api/references/theme-color)
informed the distinction between navigation, counts and error messages.
The presentation and contextual checks are local to Harness. No outside
code or assets were added.

The 1.76 review compared [Codex shortcut discovery](https://developers.openai.com/codex/app/commands/)
and [Claude Code slash commands](https://code.claude.com/docs/en/commands).
The read-only guide and layout are local to Harness. The keyboard glyph
reuses the Microsoft Codicon already shipped in
tools/neverd-gui/resources/icons/keyboard.svg. No new dependency was added.

The 1.77 review compared [Codex find and chat switching](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code history preview](https://code.claude.com/docs/en/interactive-mode#reverse-search-with-ctrlr).
The QML interactions and sidebar colors are local to Harness. Search reuses
the Microsoft Codicons in tools/neverd-gui/resources/icons/filter.svg and
tools/neverd-gui/resources/icons/output_clear.svg. No new dependency was added.

The 1.78 review compared the [Codex attention shortcut](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code tab navigation](https://code.claude.com/docs/en/interactive-mode).
The approval filter, side tab picker and appearance sample are local to
Harness. They reuse the existing theme roles and Microsoft Codicons; no
external code, assets or dependencies were added.

The 1.79 review compared [Codex file search](https://learn.chatgpt.com/docs/reference/commands)
and [Claude Code's return after canceling search](https://code.claude.com/docs/en/fullscreen#search-and-review-the-conversation).
Harness uses its existing file list, picker, Markdown renderer and Codicons.
No external code, assets or dependencies were added.

The 1.80 review compared [VS Code language modes](https://code.visualstudio.com/docs/languages/overview)
and the [syntax highlighting guide](https://code.visualstudio.com/api/language-extensions/syntax-highlight-guide).
Harness uses native Qt text ranges, NeverD's own vocabulary and theme roles.
No external grammar, extension, icon, code or dependency was added.

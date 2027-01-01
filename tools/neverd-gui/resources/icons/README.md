# Bundled workbench icons

The SVG icons of the workbench: toolbars, menus, lists, dialogs and the quick
start. `app/IconSet.def` is the record of the set: every icon, the group of
commands whose color it takes, and where it comes from.

| Part | Files | Source | License |
| --- | --- | --- | --- |
| Codicons | 148 icons, 130 different drawings | [`@vscode/codicons`](https://github.com/microsoft/vscode-codicons) 0.0.36, unmodified | CC BY 4.0, © Microsoft Corporation |
| Operand formats | 8 `operand_*` icons | glyph outlines of JetBrains Mono NL | SIL OFL 1.1, with the font in `../fonts` |
| Control chrome, quick start glyphs | 30 files: `check*`, `radio_dot`, `chevron_*`, `grip_*`, `menu_check-*`, `close_small`, `start_*` | NeverD | AGPL-3.0-only |
| Window and list commands | `dock_back`, `list_remove` | NeverD | AGPL-3.0-only |
| Document commands | `copy_text`, `copied`, `save_text` | NeverD | AGPL-3.0-only |
| Pseudocode modes | `source_assembly`, `source_stack` | NeverD | AGPL-3.0-only |
| Window icon | `app`, from `docs/assets` | NeverD (the logo) | AGPL-3.0-only |

## Codicons

[Codicons](https://github.com/microsoft/vscode-codicons) are the icons of
Visual Studio Code. They are licensed under the
[Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/)
license, whose text is `Codicons-LICENSE.txt` here. It ships with the workbench:
embedded in the executable, in `licenses/icons` beside it and in installed
packages. *About NeverD* credits Codicons and links the license, as the license
asks.

| | |
| --- | --- |
| Package | [`@vscode/codicons` 0.0.36](https://www.npmjs.com/package/@vscode/codicons/v/0.0.36), license `CC-BY-4.0`, author Microsoft Corporation |
| Source revision | [microsoft/vscode-codicons@05f8886984a3](https://github.com/microsoft/vscode-codicons/commit/05f8886984a3f6ffa44e283928fae0e3c4cbe6c4), the `gitHead` the registry records for 0.0.36 |
| Tarball | `https://registry.npmjs.org/@vscode/codicons/-/codicons-0.0.36.tgz`, SHA-256 `ac89ee6ce0608cc3791ad62d0b9b7a4ffb50a37258d8b7de239002c0d0e22fb6` |
| License text | `Codicons-LICENSE.txt` is the `LICENSE` of the package, SHA-256 `d6239afa918961b465b07bf7411cbe34ff6685854f58553db7966f4881a0211f` as published, without its byte-order mark and with LF line endings, as the repository keeps its text files. `tail -c +4 LICENSE \| tr -d '\r' \| cmp - Codicons-LICENSE.txt` shows no other difference. |

Each file is the `src/icons/<codicon>.svg` of that package, copied byte for
byte. It is not edited, redrawn or recolored: the file draws in `currentColor`,
and the workbench paints it in the color of its group (below). The record names
the Codicon of each icon, `"Codicons: folder-opened"` for `open.svg`. To check
a copy, unpack the tarball and compare:

```sh
cmp open.svg package/src/icons/folder-opened.svg
```

The licenses of the project do not grant rights to any Microsoft names, logos
or trademarks, and neither does CC BY 4.0 (section 2(b)(2)). NeverD is not made
or endorsed by Microsoft.

To take a newer release, copy the files of its package again, update this
table, `Codicons-LICENSE.txt` and `THIRD_PARTY_NOTICES.md`, and review which
icons changed.

## Colors

An icon that draws in `currentColor` takes the color of its group under the
current theme: the `Icon<Group>` roles of `app/ChromeColors.def`, which the
icon engine (`app/Icons.cpp`) applies. A group is a kind of command (file and
pseudocode transformations, navigation, search, views, lists and windows, edit,
analysis, library, settings), and each color is one solid color, chosen for the
Dark, Light and the two high-contrast themes. The message box icons take the
color of their severity. `NEVERD_ICON_TONE` assigns another group's color
when the destination or action matters more: Imports is blue in the menu,
toolbar and tab, and a destructive action is red. Thunks use the same drawing as
Imports but have their own name to keep their teal in a list of functions.

In Dark+ and Light+, Open and Save share the file blue, Back and Forward
keep navigation blue, Copy and Refresh use edit green and Zoom uses the
settings blue. Search is apricot and lists are teal. Keep each family
recognizable without giving every action a different color. Only unavailable
commands dim; `IconForeground` is the fallback for an unknown role. Both
high-contrast themes keep their own palette.

`rowIcon()` uses the matching `RowIcon<Group>` role unless the record
specifies a `NEVERD_ICON_ROW_TONE`. Repeated rows are quieter than commands
in standard themes. Selection changes the background, not the icon color.

A plugin's own icons (`iconFromFile`) keep the colors they were drawn in.

NeverD's `jump_function` and `jump_name` pair a rising arrow with a small
cube or tag. Only the jump commands carry the arrow. The Functions and
Names panes keep their unmodified Codicons and share their respective hues
with the jump commands.

In the pseudocode toolbar, `source_assembly` pairs an instruction pointer
with lines of code. The slots of `source_stack` belong to one frame. Use
these instead of the navigation and type icons: the buttons change the
view in place. The row shares one blue-gray ink at rest (`IconMode`).
Hover previews a hint of the command color; a checked mode or an open
Optimization menu gets the full color and a distinct button background.
The open padlock remains neutral.

NeverD's `list_remove` pairs a short list with a circled minus. The teal
mark removes one entry from a list, not a file from disk. The project menu
in Harness uses the same drawing at 16 px. Reserve the bin for deletion.

NeverD's `dock_back` draws a pane and an inward arrow on the 16 px grid.
It uses `currentColor` (the Navigation role) both in the floating title bar
and in the menu. The `NeverD: command:` prefix marks this distinction from
the fixed-color artwork below.

Quick Start paints its own line glyphs in the actions' colors. The control
chrome that the theme style sheets draw (`check`, `check_partial`,
`radio_dot`, chevrons, toolbar grips and the menu check mark) uses single-color
line shapes of its own: the white ones sit on
the accent fill of a checked control, and the others come in `-dark` and
`-light` variants named after the theme they are drawn in, which the style
sheet picks with its Mode placeholder.

The operand formats (`#`, `0x`, `0o`, `10`, `01`, `A`, `±`, `~`) are the
outlines of those characters in `../fonts/JetBrainsMonoNL-Regular.ttf`, set
on the 16 px grid and drawn in `currentColor` like the Codicons.

A command that varies another keeps its icon and marks the difference, so the
two stay apart in one menu. A submenu shows the icon of what its commands have
in common (`NEVERD_MENU_ICON` in `app/Menus.def`).

## Checks

The workbench unit tests fail when an icon file is not in the record or a
recorded icon has no file, when an icon leaves the 16 px grid (a chrome glyph
takes the size of the control part it draws), when it is not drawn in what its
source calls for (`currentColor` for Codicons, outlined text and NeverD
commands, listed colors otherwise), when a theme lacks a group color or an
icon does not take its group's color, when the record omits the owner, or
when an icon embeds
a raster image, text, an external reference, a script or an editor's metadata.

`scripts/check_gui_icons.py`, run by the GUI workflow, fails when a horizontal
or vertical stroke or an unstroked fill edge falls between two pixels at the
icon's viewBox size, where it would draw blurred and darker than its color.
`NEVERD_ICON_SOFT_LINE` in the record names the icons allowed one, with the
reason: Microsoft's drawings are kept as published, and a font's stems do not
lie on the pixel grid. An icon drawn for NeverD is drawn by hand on whole
pixels instead.

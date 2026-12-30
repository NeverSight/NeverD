//===- Config.h - Desktop presentation defaults -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Layout, font and zoom defaults for the NeverD workbench.
/// Keep desktop presentation policy separate from request admission ceilings.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_CONFIG_H
#define NEVERD_TOOLS_NEVERD_GUI_CONFIG_H

#include <QMargins>
#include <QSize>
#include <QtGlobal>
#include <cstddef>
#include <cstdint>

namespace neverd::limits::gui_config {

// tools/neverd-gui/app/AnalysisProgress.cpp
/// The status bar's bar, beside the AU text; slim, as Visual Studio Code
/// draws progress.
inline constexpr int kAnalysisProgressStripWidth = 96;
inline constexpr int kAnalysisProgressStripHeight = 4;
/// Before the bar: the status texts' own padding (theme.qss), so the bar
/// starts where they do.
inline constexpr int kAnalysisProgressStripMargin = 8;
/// An unknown fraction sweeps a segment of this share of the bar across it
/// in this time, redrawn 20 times a second: each frame repaints the whole
/// window's buffer on some desktops, however small the bar.
inline constexpr int kAnalysisProgressSegmentPercent = 30;
inline constexpr int kAnalysisProgressSweepMs = 2000;
inline constexpr int kAnalysisProgressFrameMs = 50;
/// How long the indicator says the initial analysis finished.
inline constexpr int kAnalysisProgressFinishedMs = 4000;
/// The worker reports its background work with its replies and once a
/// second; after an open, the indicator waits this long for a first report
/// before it takes a worker that reports none as idle.
inline constexpr int kAnalysisProgressReportWaitMs = 3000;
/// The card over an empty workbench while a file opens; a load that takes
/// less than the delay never shows it.
inline constexpr int kLoadProgressCardWidth = 420;
inline constexpr int kLoadProgressCardDelayMs = 400;
/// The card's bar is four times as wide as the status bar's; at the same
/// pace its segment would jump 13 pixels a frame, so it takes twice the time.
inline constexpr int kLoadProgressCardSweepMs = 4000;
/// The card's margins and the space between its lines, on the 4-pixel grid.
inline constexpr int kLoadProgressCardMargin = 16;
inline constexpr int kLoadProgressCardSpacing = 8;

/// Hold a successful copy acknowledgement without changing the command's size.
inline constexpr int kCopyFeedbackMs = 1500;

// tools/neverd-gui/app/ExtensionsView.cpp
/// The narrowest each pane may get.  A scroll area asks at least for its
/// scroll bars' room, and macOS's take enough that the two panes side by
/// side held the dock wider than the views around it.
inline constexpr int kExtensionsViewMinimumPaneWidth = 48;

// tools/neverd-gui/app/GraphView.cpp
inline constexpr qreal kGraphViewMaxOverviewScale = 0.5;
inline constexpr qreal kGraphViewMinimumZoom = 0.02;
inline constexpr qreal kGraphViewMaximumZoom = 4.0;
inline constexpr qreal kGraphViewTextPixelThreshold = 5.0;

// tools/neverd-gui/app/LocalTypesView.cpp
/// The narrowest each pane may get, as the extensions window keeps.
inline constexpr int kLocalTypesViewMinimumPaneWidth = 48;

// tools/neverd-gui/app/MainWindow.cpp
inline constexpr int kMainWindowMinimumFunctionsWidth = 240;
/// The digits of the input's SHA-256 a copied link names it by: 64 bits tell
/// builds apart, and the link stays short.
inline constexpr int kCopiedLinkHashDigits = 16;
inline constexpr int kMainWindowMaximumFunctionsWidth = 420;
inline constexpr int kMainWindowMinimumOutputHeight = 120;
inline constexpr int kMainWindowMaximumOutputHeight = 260;
// Three deliberate taps enter focus mode; typing and held keys do not.
inline constexpr int kFocusModeSequenceTimeoutMs = 1000;
inline constexpr int kFocusModeSequenceLength = 3;

// tools/neverd-gui/app/FocusSidebar.cpp
inline constexpr int kFocusSidebarPreferredWidth = 360;
inline constexpr int kFocusSidebarMinimumWidth = 240;
inline constexpr int kFocusSidebarKeyboardResizeStep = 16;
inline constexpr int kFocusSidebarToggleWidth = 20;
inline constexpr int kFocusSidebarToggleHeight = 36;
inline constexpr int kFocusSidebarBorderWidth = 1;

// tools/neverd-gui/app/QuickStartDialog.cpp
/// The widest the side grows for a translation's longer actions.
inline constexpr int kQuickStartDialogMaximumSideWidth = 440;

// tools/neverd-gui/app/StyledText.cpp
/// Pixels a character's advance may differ from its columns' width.
inline constexpr qreal kStyledTextGridTolerance = 0.01;
/// How many colors' character formats styled text keeps to share among the
/// spans it lays out: more than the themes in use color text with.
inline constexpr int kStyledTextFormatsKept = 64;

// tools/neverd-gui/app/DesktopFonts.cpp
inline constexpr int kWindowsMinimumReadingPixels = 13;

// tools/neverd-gui/app/Theme.cpp
inline constexpr int kThemeMinimumCodePointSize = 6;
inline constexpr int kThemeMaximumCodePointSize = 48;

// tools/neverd-gui/app/TitleBar.cpp
inline constexpr int kTitleBarCenterMaxWidth = 600;
/// Narrower than this, the command center gives way to the menus.
inline constexpr int kTitleBarCenterMinWidth = 120;

// tools/neverd-gui/main.cpp
inline constexpr int kMainDefaultWidth = 1600;
inline constexpr int kMainDefaultHeight = 1000;
/// The share of the screen a window opens at without a remembered geometry:
/// below the 80% of its area at which GNOME maximizes a new window, whose
/// edges then no longer resize it.
inline constexpr int kMainDefaultWidthPercent = 75;
inline constexpr int kMainDefaultHeightPercent = 80;

// tools/neverd-gui/app/SetTypeDialog.cpp
inline constexpr int kSetTypeDialogCompletedWidthMaxArgument1 = 320;

// tools/neverd-gui/app/ChooserView.cpp
/// Leave room between a filter, the scroll bar and the status-line button.
inline constexpr QMargins kChooserViewFilterMargins{6, 4, 6, 4};
/// A row of commands above a list, as Computed strings' scan, keeps the
/// views' inset on every side: no button touches the tabs above or the
/// headings below, and the first one starts where the headings' text does.
inline constexpr QMargins kChooserViewCommandRowMargins{6, 6, 6, 6};
/// Between that row's groups, which act on different things (the scan and
/// what it reports, the chosen row's conditions): a step apart, so neither
/// two button faces nor a face and the text beside it meet.
inline constexpr int kChooserViewCommandGroupSpacing = 12;
/// A list's status line keeps its action (Cancel, Retry) the views' inset
/// from the line's end, on the right or, right to left, on the left; the
/// status text keeps its own margins.
inline constexpr int kChooserViewStatusActionInset = 6;
/// A list of functions never gives its name less than this many digit widths
/// of its font, beside its icon, however narrow the list is: the other
/// columns stand aside for it (ChooserView::fitColumns) rather than clip it.
inline constexpr int kChooserViewFunctionNameDigits = 20;
/// What an empty list says keeps this far from the edges of its rows' area on
/// each side, so that a long sentence wraps before it touches them.
inline constexpr int kChooserViewEmptyMargin = 24;

// tools/neverd-gui/app/CodeView.cpp
inline constexpr int kCodeViewMargin = 6;
/// The representation selector and the Fast toggle leave one step of the
/// 4-pixel scale between their hover and checked fills.
inline constexpr int kCodeViewSelectorGap = 4;

// tools/neverd-gui/app/Docking.cpp
// Docked windows are one hairline apart.  A separator's grab area spreads
// over both neighbors, like the sashes of Visual Studio Code; an odd width
// centers it on the hairline.
inline constexpr int kDockingSeparatorLineWidth = 1;
inline constexpr int kDockingSeparatorGrabWidth = 5;
// The bar a hovered or dragged separator shows, centered on the hairline.
inline constexpr qreal kDockingSeparatorHighlightWidth = 3;
// Keep both ends of a long pane name recognizable before scrolling the strip.
inline constexpr int kDockingTabTitleMinimumCharacters = 10;

// tools/neverd-gui/app/FunctionEditDialog.cpp
/// The dialog's margins and the space between its columns and rows, on the
/// 4-pixel grid.
inline constexpr int kFunctionEditDialogMargin = 16;
inline constexpr int kFunctionEditDialogColumnSpacing = 16;
inline constexpr int kFunctionEditDialogRowSpacing = 8;

// tools/neverd-gui/app/GnomeWindowEdges.cpp
/// How far inside an edge a press still resizes the window.
inline constexpr int kGnomeWindowEdgesEdgeWidth = 4;

// tools/neverd-gui/app/GraphView.cpp
inline constexpr double kGraphViewNodePadding = 6;
inline constexpr double kGraphViewWholeGraphExtent = 9e8;
inline constexpr qreal kGraphViewWheelZoomStep = 1.15;
inline constexpr qreal kGraphViewArrowLength = 9.0;
inline constexpr qreal kGraphViewArrowHalfWidth = 4.5;
/// How near an edge's line, in screen pixels, a click selects it and a hover
/// shows its other end.
inline constexpr qreal kGraphViewEdgeReachPixels = 4.0;
/// The rows an edge's hover shows of the block at its other end; a longer
/// block shows its first and last rows.
inline constexpr int kGraphViewEdgeHintRows = 12;

// tools/neverd-gui/app/HexView.cpp
inline constexpr int kHexViewMargin = 6;

// tools/neverd-gui/app/HighlightLocks.cpp
/// The colors IDA's Lock highlight offers, one word each.
inline constexpr int kHighlightLockColors = 8;

// tools/neverd-gui/app/JVMRecoveryDialog.cpp
/// Total UTF-16 units in each detail pane's inactive documents. 64 Ki units
/// cover the recurring short-method layouts while larger reports stay
/// transient.
inline constexpr int kJVMDetailInactiveCharacters = 64 * 1024;

// tools/neverd-gui/app/JumpDialog.cpp
/// The dialog's first size: the matches beside a preview of where Enter goes.
inline constexpr int kJumpDialogWidth = 980;
inline constexpr int kJumpDialogHeight = 480;
/// The match list's first width; the preview takes the rest.
inline constexpr int kJumpDialogListWidth = 320;

// tools/neverd-gui/app/ListingView.cpp
inline constexpr int kListingViewPrefetchMargin = 80;
inline constexpr int kListingViewTextMargin = 6;

// tools/neverd-gui/app/LoadFileDialog.cpp
// Room for the file's path and the processors' names.
inline constexpr int kLoadFileDialogDialogWidth = 560;

// tools/neverd-gui/app/LoadQuestionDialog.cpp
// The width of the PDB question, which these sit beside.
inline constexpr int kLoadQuestionDialogDialogWidth = 480;
/// The dialog's margins, the space between its lines and before its
/// buttons, on the 4-pixel grid.
inline constexpr int kLoadQuestionDialogMargin = 16;
inline constexpr int kLoadQuestionDialogLineSpacing = 4;
inline constexpr int kLoadQuestionDialogGroupSpacing = 8;

// tools/neverd-gui/app/MainWindow.cpp
inline constexpr int kMainWindowFunctionsWidth = 380;
inline constexpr int kMainWindowOutputHeight = 190;
/// The leading glyph and its caption share the status bar's text baseline.
inline constexpr int kStatusGlyphGap = 4;
/// Output keeps the command field clear of the dock edges without taking a
/// second toolbar's worth of space from the log.
inline constexpr QMargins kOutputCommandMargins{6, 2, 6, 2};
inline constexpr int kOutputCommandSpacing = 4;
inline constexpr int kOutputMarkerInset = 4;
inline constexpr int kMainWindowOverviewHeight = 170;
// Input dialogs leave room for a full name, comment or expression.
inline constexpr int kMainWindowInputDialogWidth = 420;
/// Bound user-supplied labels (recent projects and named layouts) in menus.
inline constexpr int kMenuLabelWidth = 360;
inline constexpr QSize kLocationChooserDialogSize{720, 480};
/// The command palette; dropped from the command center, it is at least as
/// wide as the field.
inline constexpr QSize kCommandPaletteSize{560, 420};
inline constexpr QSize kShortcutsDialogSize{800, 560};
inline constexpr QSize kExportDataDialogSize{760, 520};

// tools/neverd-gui/app/NavigationBand.cpp
/// The painted strip is thinner than the row that takes clicks and drags.
inline constexpr int kNavigationBandBandHeight = 12;
inline constexpr int kNavigationBandRowHeight = 24;
inline constexpr int kNavigationBandLegendHeight = 18;
inline constexpr int kNavigationBandMargin = 4;
// The legend keys the band with small rounded swatches.
inline constexpr int kNavigationBandSwatchSize = 8;
inline constexpr qreal kNavigationBandSwatchRadius = 2;
inline constexpr int kNavigationBandSwatchGap = 6;
inline constexpr int kNavigationBandLegendEntryGap = 16;

// tools/neverd-gui/app/PdbPromptDialog.cpp
// Room for the question and a path of usual length.
inline constexpr int kPdbPromptDialogDialogWidth = 480;
/// The dialog's margins, the space between the lines of a group and the
/// space between groups, on the 4-pixel grid.
inline constexpr int kPdbPromptDialogMargin = 16;
inline constexpr int kPdbPromptDialogLineSpacing = 4;
inline constexpr int kPdbPromptDialogGroupSpacing = 8;
/// A slim bar, as Visual Studio Code draws progress.
inline constexpr int kPdbPromptDialogProgressHeight = 4;

// tools/neverd-gui/app/QuickStartDialog.cpp
/// The side pane: the product, above its ways to start.
inline constexpr int kQuickStartDialogSideWidth = 300;
inline constexpr int kQuickStartDialogSideTop = 32;
inline constexpr int kQuickStartDialogLogoSize = 56;
inline constexpr int kQuickStartDialogActionHeight = 56;
inline constexpr int kQuickStartDialogActionGlyphSlot = 36;
inline constexpr int kQuickStartDialogGlyphSize = 24;
/// Around an action's glyph, text and key cap.
inline constexpr int kQuickStartDialogActionPadding = 12;
inline constexpr qreal kQuickStartDialogRowRadius = 5;
/// The recent files.
inline constexpr int kQuickStartDialogRecentRowHeight = 60;
inline constexpr int kQuickStartDialogBadgeSize = 36;
inline constexpr int kQuickStartDialogEmptyGlyphSize = 36;
inline constexpr int kQuickStartDialogEmptyTextWidth = 300;
inline constexpr int kQuickStartDialogDropGlyphSize = 40;
inline constexpr int kQuickStartDialogDropInset = 14;

// tools/neverd-gui/app/SecondaryTextDelegate.cpp
// Room between an item's text and its secondary text, and after the latter.
inline constexpr int kSecondaryTextDelegateSecondaryGap = 16;
inline constexpr int kSecondaryTextDelegateSecondaryMargin = 8;
/// A compact key label, not a clickable target.
inline constexpr int kKeyHintInset = 5;
inline constexpr int kKeyHintVerticalInset = 2;

// tools/neverd-gui/app/TitleBar.cpp
// Shared title-bar geometry in logical pixels on every desktop.
inline constexpr int kTitleBarHeight = 36;
inline constexpr int kTitleBarIconSlot = kTitleBarHeight;
inline constexpr int kTitleBarIconSize = 16;
inline constexpr int kTitleBarButtonWidth = kTitleBarHeight;
/// The window controls draw their glyphs in a square of this side.
inline constexpr int kTitleBarGlyphSize = 10;
/// The chrome-close Codicon includes padding around its ten-pixel ink box.
inline constexpr int kTitleBarCloseIconSize = 14;
inline constexpr int kTitleBarCenterHeight = 24;
/// The command center takes this share of the bar's width.
inline constexpr int kTitleBarCenterWidthPercent = 38;
inline constexpr int kTitleBarCenterRadius = 6;
inline constexpr int kTitleBarCenterPadding = 8;
/// The magnifier's square and the space after it.
inline constexpr int kTitleBarLensSize = 12;
inline constexpr int kTitleBarLensGap = 6;
/// The room kept clear between the menus, the command center and the
/// buttons.
inline constexpr int kTitleBarGap = 8;
/// A dialog's title keeps this far from the bar's edge and the buttons.
inline constexpr int kTitleBarTitlePadding = 12;

// tools/neverd-gui/app/WindowFrame.cpp
/// The band outside the visible window that holds its shadow.
inline constexpr int kWindowFrameShadowExtent = 10;
/// The title strip reserves its painted controls; other edges use this inset.
inline constexpr int kWindowFrameResizeInset = 8;
/// Corner resize reach measured from the visible edge.
inline constexpr int kWindowFrameCornerReach = 16;
/// Bound a full-screen exit's wait if the user changed Dock/display settings.
inline constexpr int kWindowFrameScreenRestoreTimeoutMs = 1000;

// tools/neverd-gui/app/WorkbenchStyle.cpp
/// The size of icons drawn on the 16 pixel grid of IconSet.def.
inline constexpr int kWorkbenchStyleSmallIconSize = 16;
/// Qt's own file and font dialogs open at least this large, room to read a
/// folder's details or a list of fonts.
inline constexpr QSize kWorkbenchStyleFileDialogSize{860, 540};
inline constexpr QSize kWorkbenchStyleFontDialogSize{600, 460};
/// The widest a file dialog's size, type or date column fits its contents,
/// so that one long type cannot crowd out the names.
inline constexpr int kWorkbenchStyleFileColumnMaximumWidth = 200;
/// Digits to leave beside the file icon before the details scroll.
inline constexpr int kWorkbenchStyleFileNameDigits = 16;
/// Keyboard focus frames a control with a line of the focus color this wide
/// and corners of this radius, as Visual Studio Code draws its focus border.
inline constexpr int kWorkbenchStyleFocusFrameWidth = 1;
inline constexpr qreal kWorkbenchStyleFocusFrameRadius = 2.0;
/// The line of the surface a push button's focus frame keeps from the
/// button's face, as Visual Studio Code sets its focus border off a button.
inline constexpr int kWorkbenchStyleFocusFrameGap = 1;
/// The room a check box's or radio button's focus frame leaves around its
/// box and label.
inline constexpr int kWorkbenchStyleFocusFrameMargin = 2;
/// A menu item's padding: before its icon column, a trailing slot for the
/// check mark after its shortcut, and room above and below its text.
inline constexpr int kWorkbenchStyleMenuItemPaddingLeft = 8;
inline constexpr int kWorkbenchStyleMenuItemPaddingRight = 24;
inline constexpr int kWorkbenchStyleMenuItemPaddingVertical = 4;
/// The corners of a menu item's highlight.
inline constexpr qreal kWorkbenchStyleMenuItemRadius = 3.0;
/// How far a menu item's icon sits in from the leading edge.
inline constexpr int kWorkbenchStyleMenuIconInset = 4;
/// The size of a menu's check mark and of its submenu chevron.
inline constexpr int kWorkbenchStyleMenuCheckSize = 16;
inline constexpr int kWorkbenchStyleMenuArrowSize = 10;
/// The room between a menu item's label and its shortcut, as QCommonStyle
/// leaves it, and after its icon column.
inline constexpr int kWorkbenchStyleMenuShortcutGap = 12;
inline constexpr int kWorkbenchStyleMenuColumnGap = 4;
/// A menu item's shortcut and submenu chevron draw at this opacity until the
/// item is highlighted, as Visual Studio Code dims a keybinding.
inline constexpr qreal kWorkbenchStyleMenuSecondaryOpacity = 0.7;
/// A menu's separator is a line one pixel high, this far in from the menu's
/// sides and with this much room above and below it.
inline constexpr int kWorkbenchStyleMenuSeparatorInset = 6;
inline constexpr int kWorkbenchStyleMenuSeparatorMargin = 4;
/// Default insets for dialog content. Explicit layouts (e.g. Quick Start)
/// keep their own margins, and nested layouts keep their compact spacing.
inline constexpr int kWorkbenchStyleDialogMargin = 16;
inline constexpr int kWorkbenchStyleDialogSpacing = 8;
/// The corners of the boxes the workbench style paints, as Visual Studio Code
/// rounds them: a field's and a push button's, a tool button's, a check box's,
/// a group's frame, and a card's that stands on a view.  A radio button is a
/// circle, half of its box.
inline constexpr qreal kWorkbenchStyleControlRadius = 3.0;
inline constexpr qreal kWorkbenchStyleToolButtonRadius = 3.0;
/// Caption controls and icon commands share a face, not a hit target.
inline constexpr int kIconButtonFaceSize = 24;
/// Adjacent tools share a pointer target larger than the hover face.
inline constexpr int kRowToolTarget = kIconButtonFaceSize + 4;
inline constexpr int kRowToolGlyph = kWorkbenchStyleSmallIconSize - 2;
inline constexpr qreal kIconButtonFaceRadius = 5.0;
inline constexpr qreal kWorkbenchStyleCheckBoxRadius = 3.0;
inline constexpr qreal kWorkbenchStyleGroupBoxRadius = 3.0;
inline constexpr qreal kWorkbenchStyleCardRadius = 6.0;
/// A tab's padding around its label, as Visual Studio Code pads an editor
/// tab, and the room Qt's common style leaves beside it for an icon.
inline constexpr QMargins kWorkbenchStyleTabPadding{10, 5, 10, 5};
inline constexpr int kWorkbenchStyleTabIconRoom = 12;
/// A tab's close button, or another widget set on its side, stands this far
/// in from the tab's end.  Qt's common style kept this room itself until
/// Qt 6.11, which reads it from PM_TabBarTabHSpace, none in this style.
inline constexpr int kWorkbenchStyleTabButtonInset = 4;
/// A field's text keeps this room from the field's edge: the pixel of
/// border and the four of padding that theme.qss gives a line edit, a combo
/// box and a spin box.  A spin box's text keeps it from the box's buttons
/// too.
inline constexpr int kWorkbenchStyleFieldTextInset = 5;
/// A sorted heading's title keeps this much room more from the end of its
/// section, for the chevron of the sort.  theme.qss draws the chevron ten
/// pixels wide in the section's end and pads the title six pixels in from the
/// line there, where Qt's common style takes the chevron's room off the title
/// itself: the ten pixels, less the seven the title keeps already, and a gap
/// of four.
inline constexpr int kWorkbenchStyleHeaderChevronRoom = 7;
/// A toolbar's separator stops this far short of the bar's edges.
inline constexpr int kWorkbenchStyleToolBarSeparatorInset = 3;

// tools/neverd-gui/app/ScreenRoom.h
/// What a large window leaves of a screen too small for its size, in width and
/// height: its title bar and buttons stay clear of the screen's edges and of
/// a taskbar's.
inline constexpr QSize kScreenRoomMargin{48, 80};

inline constexpr QSize kQuickStartDialogSize{900, 560};
inline constexpr QSize kQuickStartMinimumDialogSize{720, 460};
inline constexpr int kDefaultArrayElementBytes = 1;
inline constexpr int kDefaultArrayElements = 16;
inline constexpr int kDefaultDataAlignment = 16;
} // namespace neverd::limits::gui_config

#endif // NEVERD_TOOLS_NEVERD_GUI_CONFIG_H

//===- HarnessUiPlugin.cpp - Floating Harness conversation
//--------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The workbench's Harness entry: an "Ask Agent" button at the workbench's
/// corner, as Office places its Copilot button, and a conversation window
/// that opens at the golden section across the workbench, on the side a
/// line starts from, moves by its title as VS Code's quick input does, and
/// resizes by its edges. Both remember where they were left, and both go
/// wherever the host puts its views, such as focus mode's workspace.
///
//===----------------------------------------------------------------------===//

#include "../../tools/neverd-gui/Config.h"
#include "ChatDialog.h"
#include "ChatEvidence.h"
#include "ChatFind.h"
#include "ChatImages.h"
#include "ChatModelField.h"
#include "ChatPassage.h"
#include "ChatPicker.h"
#include "ChatPrompts.h"
#include "ChatQueue.h"
#include "ChatShortcuts.h"
#include "ChatStyle.h"
#include "ChatTask.h"
#include "ChatTranscript.h"
#include "ChatUsage.h"
#include "ComposerBox.h"
#include "GuiPluginUi.h"
#include "client/HarnessProcess.h"
#include "client/HarnessProtocol.h"
#include "platform/AppPaths.h"

#include <QAbstractButton>
#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QCursor>
#include <QDialog>
#include <QDropEvent>
#include <QEnterEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QSvgRenderer>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QUuid>
#include <QVBoxLayout>
#include <QVariant>
#include <QVariantAnimation>
#include <QWindow>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <numbers>
#include <optional>
#include <utility>

namespace neverd::gui::pluginui {
namespace {
namespace desktop = ::neverd::limits::gui_config;

constexpr QSize ChatSize{560, 640};
constexpr QSize ChatMinimumSize{340, 300};
// The band inside the conversation's outline where a drag resizes it.
constexpr int ResizeBand = 6;
// A button let go this close to the workbench's side docks there.
constexpr int DockReach = 24;
// A conversation opens at the golden section of the room it can move in
// across the workbench, on the side a line starts from, and in the middle
// down it. The workbench's middle read as stiff, and the golden section is
// where a reader's eye begins.
constexpr double RestShare = 2 - std::numbers::phi;
// Snap only on release near the original resting place.
constexpr int RestSnap = 20;
constexpr int TeachingWidth = 320;
constexpr int SuggestionCount = 3;
// The introductory mark and description collapse to fit short panels.
constexpr int WelcomeMarkSize = 52;
// The welcome's message keeps to about this many average characters a line,
// a short centered measure as VS Code keeps its chat welcome's message.
constexpr int WelcomeMeasure = 56;
// A compact question uses the standalone Harness sheet radius, and leaves
// enough room for the conversation to remain visible on either side.
constexpr int DecisionRadius = 14;
constexpr int DecisionMeasure = 48;
// The prompt grows with its lines between these, then scrolls.
constexpr int PromptLeastLines = 2;
constexpr int PromptMostLines = 8;
constexpr int SpinnerStepMs = 80;
constexpr int SpinnerStepDegrees = 30;
// Leave more space around text on a card than on a tool button.
constexpr int ToolRadius = 9;
constexpr auto LauncherVisibleKey =
    "guiPlugins/neverd.harness-ui/launcherVisible";
constexpr auto LauncherHintKey =
    "guiPlugins/neverd.harness-ui/launcherHintShown";
constexpr auto LauncherOffsetKey =
    "guiPlugins/neverd.harness-ui/launcherOffset";
constexpr auto LauncherDockedKey =
    "guiPlugins/neverd.harness-ui/launcherDocked";
constexpr auto ChatPlaceKey = "guiPlugins/neverd.harness-ui/chatPlace";
constexpr auto ChatSizeKey = "guiPlugins/neverd.harness-ui/chatSize";
constexpr auto ChatWindowKey = "guiPlugins/neverd.harness-ui/chatWindow";
constexpr auto FollowUpKey = "guiPlugins/neverd.harness-ui/followUp";
constexpr auto TeachingKey = "guiPlugins/neverd.harness-ui/teachingShown";
constexpr auto OpenShortcut = "Ctrl+Alt+I";

// Standard controls keep the workbench's own style. This sheet gives only the
// card, the messages and the quiet labels their roles, and the prompt its
// font. A question is prose, so the prompt types in the interface font, as
// VS Code's chat input does, where the workbench's text fields type in the
// code font.
QString chatStyle(const Colors &color) {
  const auto hex = [&](const char *role) {
    return color(role).name(QColor::HexArgb);
  };
  const auto prose = QApplication::font();
  const int pixels = QFontInfo(prose).pixelSize();
  const QString promptFont = QStringLiteral("normal %1px \"%2\"")
                                 .arg(qRound(pixels * 1.10))
                                 .arg(prose.family());
  const bool contrast = color.highContrast();
  const auto surface = color.paper();
  // A reading shelf belongs above the transcript, not in a dark cutout.
  // Leave the stronger fill for the composer and the actual hover target.
  const auto shelf =
      contrast ? surface : color.layer(color.dark() ? 0.028f : 0.024f);
  const auto quoteInk =
      contrast ? color("Text")
               : mix(color.foreground(), color("IconNavigation"), 0.47f);
  const auto edge =
      contrast ? color("FloatingWindowBorder") : color.layer(0.11f);
  const auto bubble =
      contrast ? color("Window") : color.layer(color.dark() ? 0.093f : 0.063f);
  const auto outline = contrast ? color("Border") : QColor(Qt::transparent);
  const auto editEdge =
      contrast ? color("Focus") : mix(bubble, color("IconNavigation"), 0.42f);
  const auto hover = contrast ? color("ToolBarHover") : color.layer(0.115f);
  const auto raised =
      contrast ? color("ToolButtonChecked") : color.layer(0.155f);
  // Outline compact transcript actions like the rest of the chat, not in
  // the label's ink. Match the two quietFocus weights in Harness.
  const auto focusEdge =
      contrast ? color("Focus") : color.layer(color.dark() ? 0.43f : 0.56f);
  // Match Harness's passage selection, not a selected command row.
  // Keep the host's hit areas and both high-contrast color pairs.
  const auto reading =
      contrast
          ? QString()
          : QStringLiteral(R"css(
QPlainTextEdit#NeverDHarnessEvidenceText,
QPlainTextEdit#NeverDHarnessPassagePrompt, QTextBrowser#NeverDHarnessPassageAnswer,
QTextBrowser#NeverDHarnessMessageText, QPlainTextEdit#NeverDHarnessPrompt,
QPlainTextEdit#NeverDHarnessInstructions, QPlainTextEdit#NeverDHarnessTaskText, QLineEdit#NeverDHarnessFind,
QLineEdit#NeverDHarnessFilter, QLineEdit#NeverDHarnessChatName, QLineEdit#NeverDHarnessModelId {
  selection-background-color: %1; selection-color: %2;
}
QScrollBar::handle:vertical {
  border-radius: 3px; margin: 1px 3px;
}
QScrollBar::handle:vertical:hover, QScrollBar::handle:vertical:pressed {
  margin: 1px 2px;
}
)css")
                .arg(mix(surface, color("Focus"), color.dark() ? 0.52f : 0.30f)
                         .name(QColor::HexArgb),
                     hex("TabActiveText"));
  const auto text = color.foreground().name(QColor::HexArgb);
  const auto secondary = color.secondary().name(QColor::HexArgb);
  return QStringLiteral(R"css(
QFrame#NeverDHarnessChat, QFrame#NeverDHarnessTeaching {
  background: %1; border: 1px solid %2; border-radius: %3px;
}
QFrame#NeverDHarnessChat:window { border-radius: 0; }
%20
QLabel#NeverDHarnessEditing, QLabel#NeverDHarnessStatus, QLabel#NeverDHarnessSpeaker, QLabel#NeverDHarnessNoBinary,
QLabel#NeverDHarnessExecutionLatest, QLabel#NeverDHarnessTeachingText {
  color: %4;
}
QFrame#NeverDHarnessPassage, QFrame#NeverDHarnessSelectionBar, QFrame#NeverDHarnessEvidence {
  background: %8; border: 1px solid %2; border-radius: 12px;
}
QLabel#NeverDHarnessPassageQuestion, QLabel#NeverDHarnessEvidenceTitle { color: %13; font-weight: 600; }
QLabel#NeverDHarnessEvidenceHint, QLabel#NeverDHarnessPassageHint, QLabel#NeverDHarnessAnswerVersion {
  color: %4; font-size: %12px;
}
QPlainTextEdit#NeverDHarnessPassagePrompt, QPlainTextEdit#NeverDHarnessEvidenceText {
  background: transparent; border: none; color: %13; padding: 0;
}
QFrame#NeverDHarnessPassage QToolButton, QFrame#NeverDHarnessSelectionBar QToolButton,
QWidget#NeverDHarnessQuotes QToolButton, QToolButton#NeverDHarnessResumePassage,
QFrame#NeverDHarnessEvidence QToolButton {
  background: transparent; border: 1px solid transparent;
  border-radius: 6px; padding: 0 3px; color: %13;
}
QWidget#NeverDHarnessQuotes QToolButton#NeverDHarnessJumpQuote {
  background: %5; border-color: %9; color: %13;
}
QFrame#NeverDHarnessPassage QToolButton#NeverDHarnessJumpQuote {
  background: transparent; color: %22;
}
QFrame#NeverDHarnessSelectionBar QToolButton { min-width: 24px; min-height: 24px; padding: 0 7px; }
QFrame#NeverDHarnessPassage QToolButton:enabled:hover, QFrame#NeverDHarnessSelectionBar QToolButton:enabled:hover,
QWidget#NeverDHarnessQuotes QToolButton:enabled:hover, QToolButton#NeverDHarnessResumePassage:hover,
QWidget#NeverDHarnessQuotes QToolButton#NeverDHarnessJumpQuote:hover, QFrame#NeverDHarnessEvidence QToolButton:hover { background: %7; }
QFrame#NeverDHarnessPassage QToolButton:focus, QFrame#NeverDHarnessSelectionBar QToolButton:focus,
QWidget#NeverDHarnessQuotes QToolButton:focus, QToolButton#NeverDHarnessResumePassage:focus,
QWidget#NeverDHarnessQuotes QToolButton#NeverDHarnessJumpQuote:focus, QFrame#NeverDHarnessEvidence QToolButton:focus { border-color: %15; }
QLabel#NeverDHarnessWelcomeTitle { color: %13; }
QLabel#NeverDHarnessTitle { color: %13; font-size: %11px; font-weight: 600; }
QLabel#NeverDHarnessSpeaker { font-size: %12px; font-weight: 600; }
QLabel#NeverDHarnessWelcomeText { font-weight: normal; }
QLabel#NeverDHarnessPromptTarget {
  color: %13; padding: 3px 0;
}
QLabel#NeverDHarnessBrief {
  background: transparent; color: %4; padding-top: 3px; font-size: %12px;
}
QLabel#NeverDHarnessTurnStats {
  background: %5; border: 1px solid %9; border-radius: 8px;
  padding: 8px 10px; color: %4; font-size: %12px;
}
QToolButton#NeverDHarnessTurnDetails {
  color: %4; background: transparent; border: 1px solid transparent;
  padding: 2px 5px; border-radius: 5px; font-size: %12px;
}
QToolButton#NeverDHarnessTurnDetails:enabled:hover { background: %7; }
QToolButton#NeverDHarnessTurnDetails:focus { border-color: %15; }
QToolButton#NeverDHarnessCopyFailures, QToolButton#NeverDHarnessFailures,
QToolButton#NeverDHarnessExecutionToggle {
  color: %4; background: transparent; border: 1px solid transparent;
  border-radius: 6px; padding: 3px 6px;
}
QToolButton#NeverDHarnessCopyFailures:hover, QToolButton#NeverDHarnessFailures:hover,
QToolButton#NeverDHarnessExecutionToggle:hover { background: %7; }
QToolButton#NeverDHarnessFailures:checked { background: %14; color: %17; }
QToolButton#NeverDHarnessCopyFailures:focus, QToolButton#NeverDHarnessFailures:focus,
QToolButton#NeverDHarnessExecutionToggle:focus { border-color: %15; }
QLabel#NeverDHarnessCallFailure { color: %19; padding: 3px 6px; font-size: %12px; }
QScrollArea#NeverDHarnessPassageHistory, QWidget#NeverDHarnessPassageTurns,
QScrollArea#NeverDHarnessTranscript, QWidget#NeverDHarnessMessages,
QScrollArea#NeverDHarnessTaskArea, QWidget#NeverDHarnessTaskForm,
QScrollArea#NeverDHarnessWelcomeArea, QWidget#NeverDHarnessWelcome {
  background: transparent; border: none;
}
QFrame#NeverDHarnessUserMessage {
  background: %5; border: %6px solid %9; border-radius: %3px;
}
QFrame#NeverDHarnessUserMessage[editingSource="true"] { border-color: %21; }
QFrame#NeverDHarnessReply {
  background: transparent; border: 1px solid %9; border-radius: %3px;
}
QTextBrowser#NeverDHarnessPassageAnswer, QTextBrowser#NeverDHarnessMessageText {
  background: transparent; border: none; padding: 0; font: %10;
}
QTreeWidget#NeverDHarnessExecutionRows {
  border: 1px solid %9; border-radius: 8px; background: %5; padding: 2px;
}
QTreeWidget#NeverDHarnessExecutionRows::item {
  padding: 4px 6px; border: none;
}
QTreeWidget#NeverDHarnessExecutionRows::item:hover { background: %7; }
QTreeWidget#NeverDHarnessExecutionRows::item:selected { background: %14; color: %17; }
QLabel#NeverDHarnessWelcomeText { color: %4; }
QListWidget#NeverDHarnessChoices {
  background: transparent; border: none; outline: none; padding: 0;
}
QLabel#NeverDHarnessNoMatches { color: %4; }
QToolButton#NeverDHarnessModelList {
  background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 0;
}
QToolButton#NeverDHarnessModelList:hover { background: %7; }
QToolButton#NeverDHarnessModelList:focus { border-color: %15; }
QToolButton#NeverDHarnessBackToReading,
QToolButton#NeverDHarnessLatest, QToolButton#NeverDHarnessCopyCode {
  background: transparent; border: 1px solid transparent; padding: 0; border-radius: 7px;
}
QToolButton#NeverDHarnessBackToReading, QToolButton#NeverDHarnessLatest {
  background: %5; color: %13; border: 1px solid %2; border-radius: 15px; padding: 0 5px;
}
QToolButton#NeverDHarnessBackToReading:hover,
QToolButton#NeverDHarnessLatest:hover, QToolButton#NeverDHarnessCopyCode:hover { background: %7; }
QToolButton#NeverDHarnessBackToReading:focus,
QToolButton#NeverDHarnessLatest:focus, QToolButton#NeverDHarnessCopyCode:focus { border-color: %15; }
QLineEdit#NeverDHarnessFilter, QLineEdit#NeverDHarnessFind, QLineEdit#NeverDHarnessChatName, QLineEdit#NeverDHarnessModelId {
  background: transparent; border: 1px solid transparent; padding: 5px 9px;
  font: %10;
}
QDialog#NeverDHarnessConfirmDraft, QDialog#NeverDHarnessConfirmThread, QDialog#NeverDHarnessConfirmRemoval {
  background: transparent; border: none;
}
QLabel#NeverDHarnessUsageTitle, QLabel#NeverDHarnessDecisionTitle { font-size: %11px; color: %13; font-weight: 600; }
QLabel#NeverDHarnessDecisionDetail { color: %4; }
QLabel#NeverDHarnessDecisionQuote {
  background: %5; color: %13; border: 1px solid %9; border-radius: 7px; padding: 6px 9px;
}
QPushButton#NeverDHarnessDismiss, QPushButton#NeverDHarnessConfirmDelete,
QPushButton#NeverDHarnessKeepDraft, QPushButton#NeverDHarnessCreateThread, QPushButton#NeverDHarnessTeachingDone {
  padding: 4px 12px; min-height: 19px; border: 1px solid %9;
  background: %5; color: %13; border-radius: 7px;
}
QPushButton#NeverDHarnessDismiss, QPushButton#NeverDHarnessConfirmDelete {
  background: %7;
}
QPushButton#NeverDHarnessConfirmDelete { color: %19; }
QPushButton#NeverDHarnessConfirmDelete:hover { background: %14; }
QPushButton#NeverDHarnessDismiss:hover, QPushButton#NeverDHarnessTeachingDone:hover {
  background: %14; color: %17;
}
QPushButton#NeverDHarnessKeepDraft, QPushButton#NeverDHarnessCreateThread { background: %13; color: %1; }
QPushButton#NeverDHarnessDismiss:focus, QPushButton#NeverDHarnessConfirmDelete:focus,
QPushButton#NeverDHarnessKeepDraft:focus, QPushButton#NeverDHarnessCreateThread:focus, QPushButton#NeverDHarnessTeachingDone:focus {
  border-color: %15;
}
QLabel#NeverDHarnessFindCount { color: %4; font-size: %12px; }
QToolButton#NeverDHarnessFindOptions {
  min-height: 24px; min-width: 24px; padding: 0; background: transparent;
  border: 1px solid %9; border-radius: 6px;
}
QToolButton#NeverDHarnessFindOptions:hover { background: %7; }
QToolButton#NeverDHarnessFindOptions:focus { border-color: %15; }
QLabel#NeverDHarnessHint, QLabel#NeverDHarnessTaskNote { color: %4; }
QLabel#NeverDHarnessTaskError { color: %19; }
QFrame#NeverDHarnessScope {
  background: %5; border: 1px solid %9; border-radius: 10px;
}
QPushButton#NeverDHarnessTaskSubmit, QPushButton#NeverDHarnessPauseGoal,
QPushButton#NeverDHarnessTaskClose, QToolButton#NeverDHarnessAdvisorReply,
QFrame#NeverDHarnessScope QPushButton, QPushButton#NeverDHarnessCancelPrompt,
QToolButton#NeverDHarnessResetPrompt, QPushButton#NeverDHarnessSavePrompt {
  padding: 4px 10px; background: transparent; color: %4;
  border: 1px solid %9; border-radius: 7px; min-height: 18px;
}
QToolButton#NeverDHarnessAdvisorReply:hover, QPushButton#NeverDHarnessTaskClose,
QFrame#NeverDHarnessScope QPushButton:hover, QToolButton#NeverDHarnessResetPrompt:hover,
QPushButton#NeverDHarnessCancelPrompt { background: %5; color: %13; }
QPushButton#NeverDHarnessTaskClose:hover, QFrame#NeverDHarnessScope QPushButton:checked,
QPushButton#NeverDHarnessCancelPrompt:hover {
  background: %14; color: %17; font-weight: 600;
}
QPushButton#NeverDHarnessTaskSubmit, QPushButton#NeverDHarnessPauseGoal, QPushButton#NeverDHarnessSavePrompt {
  background: %13; color: %1; font-weight: 600;
}
QPushButton#NeverDHarnessTaskSubmit:disabled, QPushButton#NeverDHarnessPauseGoal:disabled,
QPushButton#NeverDHarnessSavePrompt:disabled { background: %5; color: %4; }
QToolButton#NeverDHarnessAdvisorReply:disabled, QToolButton#NeverDHarnessResetPrompt:disabled { color: %18; }
QPushButton#NeverDHarnessTaskSubmit:focus, QPushButton#NeverDHarnessPauseGoal:focus,
QPushButton#NeverDHarnessTaskClose:focus, QToolButton#NeverDHarnessAdvisorReply:focus,
QFrame#NeverDHarnessScope QPushButton:focus, QPushButton#NeverDHarnessCancelPrompt:focus,
QToolButton#NeverDHarnessResetPrompt:focus, QPushButton#NeverDHarnessSavePrompt:focus {
  border-color: %15;
}
QToolButton#NeverDHarnessGoalStatus, QWidget#NeverDHarnessFollowUps QToolButton, QToolButton#NeverDHarnessSaveEdit {
  padding: 4px 5px; border-radius: 7px; min-height: 17px; min-width: 17px;
  border: 1px solid %9; background: transparent; color: %4;
}
QWidget#NeverDHarnessFollowUps QToolButton[enterAction="true"] {
  background: %5; color: %13;
}
QToolButton#NeverDHarnessGoalStatus:enabled:hover,
QToolButton#NeverDHarnessSaveEdit:enabled:hover, QWidget#NeverDHarnessFollowUps QToolButton:hover,
QWidget#NeverDHarnessFollowUps QToolButton[enterAction="true"]:hover {
  background: %7; color: %13;
}
QToolButton#NeverDHarnessSaveEdit:disabled { color: %18; }
QToolButton#NeverDHarnessGoalStatus:focus,
QWidget#NeverDHarnessFollowUps QToolButton:focus, QToolButton#NeverDHarnessSaveEdit:focus {
  border-color: %15;
}
/* Local hover fills cover the host's pressed face. Keep a separate step
   while the pointer is still over the tool, without replacing its focus edge. */
QFrame#NeverDHarnessPassage QToolButton:pressed, QFrame#NeverDHarnessSelectionBar QToolButton:pressed,
QWidget#NeverDHarnessQuotes QToolButton:pressed, QToolButton#NeverDHarnessResumePassage:pressed,
QWidget#NeverDHarnessQuotes QToolButton#NeverDHarnessJumpQuote:pressed,
QFrame#NeverDHarnessEvidence QToolButton:pressed,
QToolButton#NeverDHarnessTurnDetails:enabled:pressed,
QToolButton#NeverDHarnessCopyFailures:pressed, QToolButton#NeverDHarnessFailures:pressed,
QToolButton#NeverDHarnessExecutionToggle:pressed, QToolButton#NeverDHarnessModelList:pressed,
QToolButton#NeverDHarnessBackToReading:pressed, QToolButton#NeverDHarnessLatest:pressed,
QToolButton#NeverDHarnessCopyCode:pressed, QToolButton#NeverDHarnessFindOptions:pressed,
QToolButton#NeverDHarnessGoalStatus:pressed, QToolButton#NeverDHarnessAdvisorReply:pressed,
QToolButton#NeverDHarnessResetPrompt:pressed, QWidget#NeverDHarnessFollowUps QToolButton:pressed,
QWidget#NeverDHarnessFollowUps QToolButton[enterAction="true"]:pressed,
QToolButton#NeverDHarnessSaveEdit:enabled:pressed {
  background: %14; color: %17;
}
/* Keep the shell local; WorkbenchStyle owns glyphs, checks and shortcuts. */
QMenu {
  background-color: %16; color: %13; border: 1px solid %2; border-radius: 11px;
  padding: 4px; -qt-style-features: background-color;
}
QPlainTextEdit#NeverDHarnessTaskText, QPlainTextEdit#NeverDHarnessInstructions,
QPlainTextEdit#NeverDHarnessPrompt { font: %10; }
QPlainTextEdit#NeverDHarnessTaskText, QPlainTextEdit#NeverDHarnessInstructions,
QPlainTextEdit#NeverDHarnessPrompt, QPushButton#NeverDHarnessSend {
  background: transparent; border: none; padding: 0;
}
)css")
      .arg(surface.name(QColor::HexArgb), edge.name(QColor::HexArgb),
           QString::number(CardRadius), secondary, bubble.name(QColor::HexArgb),
           QString::number(BubbleBorderWidth), hover.name(QColor::HexArgb),
           shelf.name(QColor::HexArgb), outline.name(QColor::HexArgb))
      .arg(promptFont, QString::number(qRound(pixels * 1.16)),
           QString::number(qRound(pixels * 0.94)))
      .arg(text, raised.name(QColor::HexArgb), focusEdge.name(QColor::HexArgb),
           hex("Menu"), contrast ? hex("ToolButtonCheckedText") : text,
           hex("DisabledText"), hex("IconError"), reading,
           editEdge.name(QColor::HexArgb), quoteInk.name(QColor::HexArgb));
}

// Keep the 16-unit Codicons at vector resolution even at fractional scales.
class VectorMark {
public:
  explicit VectorMark(const QString &name)
      : Path(":/neverd-harness-ui/icons/" + name + ".svg") {}

  void paint(QPainter &painter, const QRectF &box, const QColor &ink) {
    if (Ink != ink) {
      QFile file(Path);
      if (!file.open(QIODevice::ReadOnly) ||
          !Renderer.load(
              file.readAll().replace("currentColor", ink.name().toLatin1())))
        return;
      Ink = ink;
    }
    Renderer.render(&painter, box);
  }

private:
  QString Path;
  QSvgRenderer Renderer;
  QColor Ink;
};

/// A progress arc in place of the mark while the Harness works.
void paintSpinner(QPainter &painter, const QRectF &box, const QColor &color,
                  int angle) {
  painter.save();
  painter.setPen(
      QPen(color, std::max(1.5, box.width() / 9), Qt::SolidLine, Qt::RoundCap));
  painter.setBrush(Qt::NoBrush);
  const auto inset = box.width() / 8;
  painter.drawArc(box.adjusted(inset, inset, -inset, -inset), -angle * 16,
                  270 * 16);
  painter.restore();
}

/// The workbench's "Ask Agent" button, or its mark alone when docked.
class Launcher final : public QAbstractButton {
  Q_DECLARE_TR_FUNCTIONS(neverd::gui::pluginui::Launcher)

public:
  Launcher(const AppearanceContext *appearance, QWidget *parent)
      : QAbstractButton(parent), Color(appearance) {
    setObjectName("NeverDHarnessLauncher");
    // Checked while its conversation is open: a pressed toggle, also to
    // assistive technology.
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    // Reached by Tab, not taken by a click: the keyboard stays in the view
    // being read, and closing the conversation gives it back there.
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
    Spin.setInterval(SpinnerStepMs);
    connect(&Spin, &QTimer::timeout, this, [this] {
      Angle = (Angle + SpinnerStepDegrees) % 360;
      update();
    });
    retranslate();
  }

  static QString askLabel() { return tr("Ask Agent"); }

  bool docked() const { return Docked; }
  void setDocked(bool docked) {
    if (std::exchange(Docked, docked) != docked)
      updateGeometry();
    update();
  }
  void setBusy(bool busy) {
    if (std::exchange(Busy, busy) == busy)
      return;
    Busy ? Spin.start() : Spin.stop();
    retranslate();
  }
  void setUnread(bool unread) {
    if (std::exchange(Unread, unread) != unread)
      update();
  }
  void setReturning(bool enabled) {
    if (std::exchange(Returning, enabled) != enabled)
      retranslate();
  }
  bool returning() const { return Returning; }
  void setSubject(const QString &subject) {
    Subject = subject;
    retranslate();
  }

  QSize sizeHint() const override {
    const int height = buttonHeight();
    if (Docked)
      return {height, height};
    const int text = QFontMetrics(labelFont()).horizontalAdvance(label());
    return {2 * horizontalPadding() + MarkSize + MarkGap + text, height};
  }
  QSize minimumSizeHint() const override { return sizeHint(); }

protected:
  // A click asks for the conversation; whether it opens decides the state.
  void nextCheckState() override {}
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    // The transparent margin keeps the full drag and click target without
    // making the button as tall as the target. Only keyboard focus and the
    // high-contrast themes need an outline.
    constexpr int inset = 7;
    const int side = Docked ? inset : 3;
    const QRectF body = QRectF(rect()).adjusted(side, inset, -side, -inset);
    const qreal radius = Docked ? body.height() / 2 : ToolRadius;
    const bool hover = underMouse();
    const bool open = isChecked();
    const bool contrast = Color.highContrast();
    const auto ink = Color(contrast && open ? "ToolButtonCheckedText" : "Text");
    const auto markInk = Color("IconNavigation");
    // Leave the identity on the small mark, not a blue tint over the label.
    const auto strength = isDown() ? 0.24f
                          : open   ? (hover ? 0.18f : 0.14f)
                                   : (hover ? 0.10f : 0.055f);
    const auto face = contrast ? Color(isDown() ? "ButtonPressed"
                                       : open   ? "ToolButtonChecked"
                                                : "Menu")
                               : mix(Color("Menu"), ink, strength);
    if (hasFocus() && FocusByKeyboard) {
      painter.setPen(QPen(Color("Focus"), 1.5));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(body.adjusted(-2, -2, 2, 2), radius + 2,
                              radius + 2);
    }
    painter.setPen(contrast
                       ? QPen(Color(hover ? "ButtonHoverBorder" : "Border"), 1)
                       : QPen(Qt::NoPen));
    painter.setBrush(face);
    painter.drawRoundedRect(body, radius, radius);

    const auto direction = layoutDirection();
    const int left = Docked ? (width() - MarkSize) / 2 : horizontalPadding();
    const QRect mark = QStyle::visualRect(
        direction, rect(),
        QRect(left, (height() - MarkSize) / 2, MarkSize, MarkSize));
    if (Busy)
      paintSpinner(painter, mark, markInk, Angle);
    else
      Icon.paint(painter, mark, markInk);
    if (!Docked) {
      painter.setFont(labelFont());
      painter.setPen(ink);
      const auto text = rect().adjusted(left + MarkSize + MarkGap, 0, -left, 0);
      painter.drawText(QStyle::visualRect(direction, rect(), text),
                       Qt::AlignVCenter | Qt::AlignHCenter, label());
    }
    if (Unread) {
      const bool mirrored = direction == Qt::RightToLeft;
      const QPointF badge(mirrored ? body.left() + 6 : body.right() - 6,
                          body.top() + 6);
      painter.setPen(QPen(face, 1.5));
      painter.setBrush(markInk);
      painter.drawEllipse(badge, 3.5, 3.5);
    }
  }
  void focusInEvent(QFocusEvent *event) override {
    // An initially empty workbench can give its first focus to the
    // launcher when the window activates. That is not keyboard navigation.
    const auto reason = event->reason();
    FocusByKeyboard = reason == Qt::TabFocusReason ||
                      reason == Qt::BacktabFocusReason ||
                      reason == Qt::ShortcutFocusReason;
    QAbstractButton::focusInEvent(event);
  }
  void changeEvent(QEvent *event) override {
    QAbstractButton::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
      retranslate();
    else if (event->type() == QEvent::FontChange ||
             event->type() == QEvent::LayoutDirectionChange)
      updateGeometry();
  }

private:
  static constexpr int MarkSize = 16;
  static constexpr int MarkGap = 7;
  VectorMark Icon{"comment"};

  QFont labelFont() const {
    auto result = font();
    result.setWeight(QFont::Medium);
    return result;
  }
  int horizontalPadding() const { return std::max(14, buttonHeight() / 3); }

  int buttonHeight() const { return std::max(44, fontMetrics().height() + 20); }
  QString label() const {
    return Returning ? tr("Back to chat") : Busy ? tr("Working…") : askLabel();
  }
  void retranslate() {
    const auto shortcut = QKeySequence(QString::fromLatin1(OpenShortcut))
                              .toString(QKeySequence::NativeText);
    setAccessibleName(Returning ? label() : askLabel());
    setToolTip(Returning ? label() + QStringLiteral(" (") + shortcut + ')'
               : Subject.isEmpty()
                   ? tr("Ask Agent (%1)").arg(shortcut)
                   : tr("Ask Agent about %1 (%2)").arg(Subject, shortcut));
    updateGeometry();
    update();
  }

  Colors Color;
  QTimer Spin;
  QString Subject;
  int Angle = 0;
  bool Docked = false;
  bool Busy = false;
  bool Returning = false;
  bool Unread = false;
  bool FocusByKeyboard = false;
};

// Pointer feedback stays local and neutral. Tab focus and high contrast
// have an independent cue even when the two surfaces are identical.
QColor chipOutline(const QWidget &chip, const Colors &color) {
  if (chip.hasFocus())
    return color.highContrast() ? color("Focus")
                                : color.layer(color.dark() ? 0.46f : 0.62f);
  if (color.highContrast())
    return color(chip.underMouse() && chip.isEnabled() ? "ButtonHoverBorder"
                                                       : "Border");
  return Qt::transparent;
}

// Match the workbench caption's whole device-pixel edges. The chat is
// painted as a plugin, so the origin can be fractional even at the same DPI.
QRectF captionFace(const QPainter &painter, const QRectF &target) {
  constexpr int side = desktop::kIconButtonFaceSize;
  QRectF face(0, 0, side, side);
  face.moveCenter(target.center());
  const auto device = painter.deviceTransform();
  return device.inverted().mapRect(QRectF(device.mapRect(face).toRect()));
}

// The same caption control in a mounted chat, a floating chat and a
// confirmation sheet. Inline cancel/remove marks are ordinary tools.
class CaptionClose final : public QToolButton {
public:
  CaptionClose(const AppearanceContext *appearance, QWidget *parent)
      : QToolButton(parent), Color(appearance) {
    // The host must not paint a second tool-button wash underneath.
    setProperty("windowControl", true);
    setAttribute(Qt::WA_Hover);
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(desktop::kTitleBarButtonWidth, desktop::kTitleBarHeight);
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto centered = [this](int side) {
      return QRectF((width() - side) / 2., (height() - side) / 2., side, side);
    };
    const bool hot = isEnabled() && (underMouse() || isDown());
    if (hot || hasFocus()) {
      const auto face = captionFace(painter, rect());
      constexpr auto radius = desktop::kIconButtonFaceRadius;
      painter.setPen(hasFocus() ? QPen(chipOutline(*this, Color))
                                : QPen(Qt::NoPen));
      if (hot)
        painter.setBrush(
            Color(isDown() ? "WindowClosePressed" : "WindowCloseHover"));
      painter.drawRoundedRect(face, radius, radius);
    }
    const auto ink = !isEnabled() ? Color("DisabledText")
                     : hot        ? Color("WindowCloseText")
                                  : Color.foreground();
    Mark.paint(painter, centered(desktop::kTitleBarCloseIconSize), ink);
  }

private:
  Colors Color;
  VectorMark Mark{"chrome_close"};
};

// A command keeps its mark in the slash picker, the More and history
// menus, and a chat row's context menu. Resolve the ink at display time.
struct CommandIcon {
  const char *Name;
  const char *Ink = "SecondaryText";
  QIcon icon(const Colors &color) const { return chatIcon(Name, color(Ink)); }
};
constexpr CommandIcon ModelIcon{"options", "IconSettings"};
constexpr CommandIcon EffortIcon{"source_optimize", "RowIconList"};
constexpr CommandIcon SearchIcon{"search_text", "RowIconSearch"};
constexpr CommandIcon JumpIcon{"jump", "RowIconNavigation"};
constexpr CommandIcon ForkIcon{"source_control_flow", "RowIconList"};
constexpr CommandIcon RenameIcon{"rename", "RowIconEdit"};
constexpr CommandIcon PinIcon{"pin", "RowIconNavigation"};
constexpr CommandIcon PromptIcon{"string_references", "RowIconList"};
constexpr CommandIcon ArchiveIcon{"package", "RowIconTransform"};

class GlyphButton final : public QToolButton {
public:
  enum class Glyph {
    Close,
    Settings,
    Effort,
    Transfer,
    Image,
    More,
    Add,
    Chats,
    Commands,
    Draft,
    Copy,
    Edit,
    Reuse,
    Quote,
    Previous,
    Next,
    PreviousAnswer,
    NextAnswer,
    Check
  };
  GlyphButton(Glyph glyph, const AppearanceContext *appearance, QWidget *parent)
      : QToolButton(parent), Shape(glyph), Color(appearance) {
    if (captionTool())
      setProperty("windowControl", true);
    setAutoRaise(true);
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(hasLabel() ? QSizePolicy::Maximum : QSizePolicy::Fixed,
                  QSizePolicy::Fixed);
  }
  void setGlyph(Glyph glyph) {
    Shape = glyph;
    update();
  }
  // Menus are opened explicitly, sometimes after an asynchronous reply.
  // Hold the face only while its popup is visible, not while waiting.
  QMenu *createPopup() {
    Popup = new QMenu(this);
    connect(Popup, &QMenu::aboutToShow, this, qOverload<>(&QWidget::update));
    connect(Popup, &QMenu::aboutToHide, this, qOverload<>(&QWidget::update));
    return Popup;
  }
  void setDropdown(bool enabled) {
    if (Dropdown == enabled)
      return;
    Dropdown = enabled;
    updateGeometry();
    update();
  }
  void setCompactText(const QString &text) {
    if (CompactText == text)
      return;
    CompactText = text;
    updateGeometry();
    update();
  }
  QSize minimumSizeHint() const override {
    const int side = std::max(28, fontMetrics().height() + 8);
    // Keep the actual level (e.g. Auto) legible before spending the
    // remaining space on an elidable provider/model identifier.
    const int caption =
        CompactText.isEmpty()
            ? 0
            : std::min(
                  qCeil(QFontMetricsF(font()).horizontalAdvance(CompactText)) +
                      Gap,
                  4 * side);
    return {side + caption, side};
  }
  QSize sizeHint() const override {
    const int side = minimumSizeHint().height();
    return {side +
                (hasLabel()
                     ? qCeil(QFontMetricsF(font()).horizontalAdvance(text())) +
                           Gap + (Dropdown ? ChevronSpace : 0)
                     : 0),
            side};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    if (const auto *composer = dynamic_cast<ComposerBox *>(parentWidget()))
      painter.fillRect(rect(), composer->surface());
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF face = captionTool()
                            ? captionFace(painter, rect())
                            : QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const bool held =
        isEnabled() && (isDown() || (Popup && Popup->isVisible()));
    const bool hover = isEnabled() && underMouse();
    painter.setPen(QPen(chipOutline(*this, Color)));
    painter.setBrush(held    ? Color("ToolButtonChecked")
                     : hover ? Color("ToolBarHover")
                             : QColor(Qt::transparent));
    const auto radius =
        captionTool() ? desktop::kIconButtonFaceRadius : ToolRadius;
    painter.drawRoundedRect(face, radius, radius);

    const bool strong = held || hover || hasFocus() || Color.highContrast();
    const auto ink = !isEnabled() ? Color("DisabledText")
                     : strong     ? Color.foreground()
                                  : Color.secondary();
    const auto side = minimumSizeHint().height();
    const bool effort = Shape == Glyph::Effort;
    const bool chevron =
        Dropdown && width() - side - Gap - ChevronSpace >=
                        fontMetrics().horizontalAdvance("…abc");
    const auto space = width() - side - Gap - (chevron ? ChevronSpace : 0);
    const auto label =
        effort && !CompactText.isEmpty() &&
                space < qCeil(QFontMetricsF(font()).horizontalAdvance(text()))
            ? CompactText
            : text();
    const auto wordsWidth =
        qCeil(QFontMetricsF(font()).horizontalAdvance(label));
    const bool caption =
        hasLabel() &&
        (space >= wordsWidth ||
         (!effort && space >= fontMetrics().horizontalAdvance("…a")));
    painter.setPen(ink);
    if (caption) {
      const auto words =
          QStyle::visualRect(layoutDirection(), rect(),
                             QRect(effort ? Gap : side, 0, space, height()));
      painter.drawText(
          words, Qt::AlignVCenter | Qt::AlignLeading,
          fontMetrics().elidedText(
              label, effort ? Qt::ElideRight : Qt::ElideMiddle, space));
    }
    if (chevron) {
      const auto arrow = QStyle::visualRect(
          layoutDirection(), rect(),
          QRect(width() - Gap - ChevronSpace, 0, ChevronSpace, height()));
      painter.save();
      painter.translate(QRectF(arrow).center());
      painter.setPen(
          QPen(ink, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      painter.drawPolyline(QPolygonF{{-4, -2}, {0, 2}, {4, -2}});
      painter.restore();
    }
    const int x = !caption ? (width() - side) / 2 : effort ? width() - side : 0;
    const auto mark = QStyle::visualRect(layoutDirection(), rect(),
                                         QRect(x, 0, side, height()));
    painter.translate(QRectF(mark).center());
    // Color the control, not the model name or a disclosure chevron.
    // The clock, More and repeated transcript tools stay neutral.
    const auto markInk = !isEnabled()               ? ink
                         : Shape == Glyph::Add      ? Color("IconNavigation")
                         : Shape == Glyph::Settings ? Color(ModelIcon.Ink)
                         : effort && !caption       ? Color(EffortIcon.Ink)
                         : Shape == Glyph::Check    ? Color("IconEdit")
                                                    : ink;
    painter.setPen(
        QPen(markInk, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    switch (Shape) {
    case Glyph::Add:
      painter.drawLine(QPointF(0, -6), QPointF(0, 6));
      painter.drawLine(QPointF(-6, 0), QPointF(6, 0));
      break;
    case Glyph::Commands:
      painter.drawRoundedRect(QRectF(-7, -5.5, 14, 11), 2.5, 2.5);
      painter.drawPolyline(QPolygonF{{-4, -2}, {-2, 0}, {-4, 2}});
      painter.drawLine(QPointF(0, 2), QPointF(3.5, 2));
      break;
    case Glyph::Chats:
      painter.drawArc(QRectF(-6, -6, 12, 12), -160 * 16, 307 * 16);
      painter.drawPolyline(QPolygonF{{-6, -6}, {-6, -2}, {-2, -2}});
      painter.drawPolyline(QPolygonF{{0, -3}, {0, 0}, {3, 2}});
      break;
    case Glyph::Copy:
      painter.drawRoundedRect(QRectF(-2.5, -3, 8, 9), 1.5, 1.5);
      painter.drawPolyline(QPolygonF{{-5.5, 3}, {-5.5, -6}, {2.5, -6}});
      break;
    case Glyph::Edit:
      painter.drawPolygon(
          QPolygonF{{-5.5, 5.5}, {-4.5, 2}, {3.5, -6}, {6, -3.5}, {-2, 4.5}});
      painter.drawLine(QPointF(1.5, -4), QPointF(4, -1.5));
      break;
    case Glyph::Draft:
    case Glyph::Reuse:
      if (layoutDirection() == Qt::RightToLeft)
        painter.scale(-1, 1);
      painter.drawPolyline(QPolygonF{{-2, -6}, {-6, -2}, {-2, 2}});
      painter.drawPolyline(QPolygonF{{-6, -2}, {2, -2}, {5, 1}, {5, 5}});
      break;
    case Glyph::Quote:
      for (const int offset : {-5, 1}) {
        painter.drawRoundedRect(QRectF(offset, -3, 4, 4), 0.75, 0.75);
        painter.drawLine(QPointF(offset + 4, 1), QPointF(offset + 2, 4));
      }
      break;
    case Glyph::Previous:
    case Glyph::Next:
      if (Shape == Glyph::Next)
        painter.scale(1, -1);
      painter.drawPolyline(QPolygonF{{-5, 2}, {0, -3}, {5, 2}});
      break;
    case Glyph::PreviousAnswer:
    case Glyph::NextAnswer:
      if ((Shape == Glyph::NextAnswer) != isRightToLeft())
        painter.scale(-1, 1);
      painter.drawPolyline(QPolygonF{{2, -5}, {-3, 0}, {2, 5}});
      break;
    case Glyph::Check:
      painter.drawPolyline(QPolygonF{{-5, 0}, {-1, 4}, {6, -4}});
      break;
    case Glyph::More:
      painter.setPen(Qt::NoPen);
      painter.setBrush(markInk);
      for (int dx : {-5, 0, 5})
        painter.drawEllipse(QPointF(dx, 0), 1.15, 1.15);
      break;
    case Glyph::Close:
      painter.drawLine(QPointF(-4, -4), QPointF(4, 4));
      painter.drawLine(QPointF(4, -4), QPointF(-4, 4));
      break;
    case Glyph::Image:
      painter.drawRoundedRect(QRectF(-6, -5, 12, 10), 1.5, 1.5);
      painter.drawEllipse(QPointF(-2.5, -1.8), 0.9, 0.9);
      painter.drawPolyline(
          QPolygonF{{-5.5, 3.5}, {-2, 0.5}, {0, 2}, {3, -1}, {5.5, 2}});
      break;
    case Glyph::Transfer:
      if (layoutDirection() == Qt::RightToLeft)
        painter.scale(-1, 1);
      painter.drawLine(QPointF(-5, 5), QPointF(5, -5));
      painter.drawLine(QPointF(5, -5), QPointF(-2, -5));
      painter.drawLine(QPointF(5, -5), QPointF(5, 2));
      break;
    case Glyph::Effort:
      if (caption) {
        painter.drawLine(QPointF(-4, -2), QPointF(0, 2));
        painter.drawLine(QPointF(0, 2), QPointF(4, -2));
      } else {
        // A meter stays recognizable when neither word will fit.
        painter.drawArc(QRectF(-6, -5, 12, 12), -30 * 16, 240 * 16);
        painter.drawLine(QPointF(0, 1), QPointF(3, -2));
      }
      break;
    case Glyph::Settings:
      for (const auto &[y, knob] :
           {std::pair{-4.5, 2.5}, std::pair{0.0, -2.5}, std::pair{4.5, 1.0}}) {
        painter.drawLine(QPointF(-6, y), QPointF(knob - 2, y));
        painter.drawLine(QPointF(knob + 2, y), QPointF(6, y));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(QPointF(knob, y), 1.8, 1.8);
      }
      break;
    }
  }

private:
  bool captionTool() const {
    return Shape == Glyph::Add || Shape == Glyph::Chats || Shape == Glyph::More;
  }
  bool hasLabel() const {
    return Shape == Glyph::Settings || Shape == Glyph::Effort ||
           Shape == Glyph::Draft;
  }
  static constexpr int Gap = 7;
  static constexpr int ChevronSpace = 18;
  QMenu *Popup = nullptr;
  bool Dropdown = false;
  Glyph Shape;
  Colors Color;
  QString CompactText;
};

class SuggestionButton final : public QAbstractButton {
public:
  SuggestionButton(int index, const AppearanceContext *appearance,
                   QWidget *parent)
      : QAbstractButton(parent), Color(appearance), Index(index) {
    setObjectName("NeverDHarnessSuggestion");
    Fade.setDuration(85);
    Fade.setEasingCurve(QEasingCurve::OutCubic);
    connect(&Fade, &QVariantAnimation::valueChanged, this,
            qOverload<>(&QWidget::update));
    updateIcon();
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }
  void setDocument(bool enabled) {
    if (Document != enabled) {
      Document = enabled;
      updateIcon();
    }
  }
  QSize sizeHint() const override {
    return {fontMetrics().horizontalAdvance(text()) + Lead + Trail,
            fontMetrics().height() + 18};
  }
  QSize minimumSizeHint() const override {
    return {Lead + Trail + Padding, sizeHint().height()};
  }

protected:
  void enterEvent(QEnterEvent *event) override {
    QAbstractButton::enterEvent(event);
    fadeTo(1);
  }
  void leaveEvent(QEvent *event) override {
    QAbstractButton::leaveEvent(event);
    fadeTo(0);
  }
  void changeEvent(QEvent *event) override {
    QAbstractButton::changeEvent(event);
    if (event->type() == QEvent::ApplicationPaletteChange ||
        event->type() == QEvent::PaletteChange)
      updateIcon();
  }

  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF face = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(chipOutline(*this, Color), 1));
    const bool pressed = isEnabled() && isDown();
    const float strength = !isEnabled()            ? 0.f
                           : pressed || hasFocus() ? 1.f
                           : Fade.state() == QAbstractAnimation::Running
                               ? Fade.currentValue().toFloat()
                               : float(underMouse());
    painter.setBrush(pressed ? Color("ToolButtonChecked")
                     : Color.highContrast()
                         ? Color("Menu")
                         : Color.layer(std::lerp(0.054f, 0.097f, strength)));
    painter.drawRoundedRect(face, ToolRadius, ToolRadius);
    const auto mark = QStyle::visualRect(
        layoutDirection(), rect(),
        QRect(Padding, (height() - IconSize) / 2, IconSize, IconSize));
    icon().paint(&painter, mark, Qt::AlignCenter,
                 isEnabled() ? QIcon::Normal : QIcon::Disabled);
    const QRect words = QStyle::visualRect(layoutDirection(), rect(),
                                           rect().adjusted(Lead, 0, -Trail, 0));
    painter.setPen(isEnabled() ? Color.foreground() : Color("DisabledText"));
    painter.drawText(
        words, Qt::AlignVCenter | Qt::AlignLeading,
        fontMetrics().elidedText(text(), Qt::ElideRight, words.width()));
    // Keep the prompt still. Only the row about to be used needs an arrow.
    if (strength <= 0)
      return;
    painter.setOpacity(strength);
    const QPointF tip(isRightToLeft() ? Padding : width() - Padding,
                      height() * 0.5);
    painter.setPen(QPen(Color.secondary(), 1.35, Qt::SolidLine, Qt::RoundCap));
    const int dx = isRightToLeft() ? 4 : -4;
    painter.drawLine(tip, tip + QPointF(dx, 4));
    painter.drawLine(tip, tip + QPointF(dx, -4));
  }

private:
  void fadeTo(float end) {
    // Reverse from the current shade when the pointer crosses rows quickly.
    // Clicks never start an animation or change the icon.
    const float from = Fade.state() == QAbstractAnimation::Running
                           ? Fade.currentValue().toFloat()
                           : 1.f - end;
    Fade.stop();
    if (!isEnabled() || !Color.animate())
      return;
    Fade.setStartValue(from);
    Fade.setEndValue(end);
    Fade.start();
  }

  void updateIcon() {
    static constexpr const char *Names[SuggestionCount] = {
        "pseudocode", "source_control_flow", "rename"};
    static constexpr const char *Roles[SuggestionCount] = {
        "RowIconNavigation", "RowIconSearch", "RowIconEdit"};
    static constexpr const char *DocumentNames[SuggestionCount] = {
        "pseudocode", "string_references", "source_control_flow"};
    const auto type = Color(Roles[Index]);
    setIcon(chatIcon(
        Document ? DocumentNames[Index] : Names[Index],
        Color.highContrast() ? type : mix(type, Color.secondary(), 0.35f)));
  }

  static constexpr int Padding = 12;
  static constexpr int IconSize = 16;
  static constexpr int Lead = Padding + IconSize + 9;
  static constexpr int Trail = 2 * Padding;
  Colors Color;
  bool Document = false;
  int Index;
  QVariantAnimation Fade;
};

/// Toggle the captured context independently of the question. The glyph
/// reverses from remove to add even in themes with no change of fill.
class ContextChip final : public QAbstractButton {
public:
  ContextChip(const AppearanceContext *appearance, QWidget *parent)
      : QAbstractButton(parent), Color(appearance) {
    setObjectName("NeverDHarnessIncludeContext");
    setCheckable(true);
    setChecked(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
  }
  QSize sizeHint() const override {
    const int words = fontMetrics().horizontalAdvance(text());
    return {Lead + Glyph + Gap + words + Trail + 1,
            fontMetrics().height() + 2 * Inset};
  }
  QSize minimumSizeHint() const override {
    return {Lead + Glyph + Gap + 3 * Trail, sizeHint().height()};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool along = isChecked();
    painter.setPen(QPen(chipOutline(*this, Color), 1));
    const bool hover = underMouse() && isEnabled();
    if (isEnabled() && isDown())
      painter.setBrush(Color.highContrast() ? Color("ToolButtonChecked")
                                            : Color.layer(0.26f));
    else if ((along || hover) && !Color.highContrast())
      painter.setBrush(Color.layer(hover ? 0.205f : 0.155f));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                            ToolRadius, ToolRadius);
    const bool mirrored = layoutDirection() == Qt::RightToLeft;
    const QPointF center(mirrored ? width() - Lead - Glyph / 2.0
                                  : Lead + Glyph / 2.0,
                         height() / 2.0);
    painter.setPen(
        QPen(Color("SecondaryText"), 1.2, Qt::SolidLine, Qt::RoundCap));
    constexpr qreal Arm = Glyph / 2.0 - 1;
    if (along) {
      painter.drawLine(center + QPointF(-Arm, -Arm),
                       center + QPointF(Arm, Arm));
      painter.drawLine(center + QPointF(Arm, -Arm),
                       center + QPointF(-Arm, Arm));
    } else {
      painter.drawLine(center + QPointF(-Arm, 0), center + QPointF(Arm, 0));
      painter.drawLine(center + QPointF(0, -Arm), center + QPointF(0, Arm));
    }
    painter.setPen(along ? Color.foreground() : Color.secondary());
    const int start = Lead + Glyph + Gap;
    const QRect text = mirrored ? rect().adjusted(Trail, 0, -start, 0)
                                : rect().adjusted(start, 0, -Trail, 0);
    painter.drawText(
        text, Qt::AlignVCenter | Qt::AlignLeading,
        fontMetrics().elidedText(this->text(), Qt::ElideMiddle, text.width()));
  }

private:
  static constexpr int Lead = 9;
  static constexpr int Glyph = 8;
  static constexpr int Gap = 6;
  static constexpr int Trail = 8;
  static constexpr int Inset = 3;
  Colors Color;
};

/// The question being written: as tall as its lines, between
/// PromptLeastLines and PromptMostLines, without a frame of its own.
class PromptEdit final : public ComposerField {
public:
  explicit PromptEdit(ComposerBox *parent) : ComposerField(parent) {
    setObjectName("NeverDHarnessPrompt");
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    connect(document()->documentLayout(),
            &QAbstractTextDocumentLayout::documentSizeChanged, this,
            [this] { fit(); });
    connect(this, &QPlainTextEdit::textChanged, this, [this] { fit(); });
    fit();
  }

  std::function<void(const QMimeData *)> InsertImages;
  bool ImagesEnabled = false;

protected:
  bool canInsertFromMimeData(const QMimeData *mime) const override {
    if (ChatImages::accepts(mime))
      return ImagesEnabled;
    return ComposerField::canInsertFromMimeData(mime);
  }
  void insertFromMimeData(const QMimeData *mime) override {
    if (!ChatImages::accepts(mime))
      return ComposerField::insertFromMimeData(mime);
    if (ImagesEnabled)
      InsertImages(mime);
  }

  void resizeEvent(QResizeEvent *event) override {
    QPlainTextEdit::resizeEvent(event);
    if (event->size().width() != event->oldSize().width())
      fit();
  }
  void changeEvent(QEvent *event) override {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::FontChange ||
        event->type() == QEvent::StyleChange)
      fit();
  }

private:
  // The text's own height, as its lines are laid out: a line with a fallback
  // font, such as Chinese among Latin text, is taller than the font's line.
  // The page shows all of it without scrolling only with a pixel to spare
  // below the bottom margin.
  void fit() {
    // Laying a block out to measure it can report a new document size.
    if (std::exchange(Fitting, true))
      return;
    const qreal margin = document()->documentMargin();
    const int line = fontMetrics().lineSpacing();
    const qreal least = PromptLeastLines * line + 2 * margin + 1;
    const qreal most = PromptMostLines * line + 2 * margin + 1;
    // The last block's height takes in the bottom margin.
    qreal text = margin + 1;
    const auto *layout = document()->documentLayout();
    for (auto block = document()->begin(); block.isValid() && text < most;
         block = block.next())
      text += layout->blockBoundingRect(block).height();
    const QMargins margins = contentsMargins();
    const int height =
        static_cast<int>(std::ceil(std::clamp(text, least, most))) +
        margins.top() + margins.bottom();
    // In a short chat let the editor scroll before squeezing the command
    // row or forcing the whole window to follow the draft's height.
    const int oneLine =
        qCeil(line + 2 * margin + 1) + margins.top() + margins.bottom();
    setMinimumHeight(oneLine);
    setMaximumHeight(height);
    Fitting = false;
  }

  bool Fitting = false;
};

/// Keep a fixed footprint across languages and while Send becomes Stop.
class SendButton final : public QPushButton {
public:
  SendButton(const AppearanceContext *appearance, ComposerBox *parent)
      : QPushButton(parent), Color(appearance), Composer(*parent) {
    setCursor(Qt::PointingHandCursor);
    setAutoDefault(false);
    setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  }
  void setAction(bool stopping, bool saving) {
    if (Stopping == stopping && Saving == saving)
      return;
    Stopping = stopping;
    Saving = saving;
    update();
  }
  QSize sizeHint() const override {
    const int side = std::max(34, fontMetrics().height() + 10);
    return {side, side};
  }
  QSize minimumSizeHint() const override { return sizeHint(); }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    // Replace the host's rectangular button underlay, also during focus.
    painter.fillRect(rect(), Composer.surface());
    painter.setRenderHint(QPainter::Antialiasing);
    const bool contrast = Color.highContrast();
    const QRectF box = QRectF(rect()).adjusted(1, 1, -1, -1);
    const auto face = contrast ? Color(!isEnabled()   ? "Button"
                                       : isDown()     ? "ButtonPrimaryPressed"
                                       : underMouse() ? "ButtonPrimaryHover"
                                                      : "ButtonPrimary")
                      : !isEnabled() ? Color.layer(0.20f)
                      : isDown()     ? Color.layer(0.77f)
                      : underMouse() ? Color.layer(0.88f)
                                     : Color("TabActiveText");
    const QColor ink = !isEnabled() ? Color("DisabledText")
                       : contrast   ? Color("ButtonPrimaryText")
                                    : Color.paper();
    painter.setPen(QPen(chipOutline(*this, Color), 1.5));
    painter.setBrush(face);
    painter.drawEllipse(box);
    painter.translate(box.center());
    if (Stopping) {
      painter.setPen(Qt::NoPen);
      painter.setBrush(ink);
      painter.drawRoundedRect(QRectF(-5, -5, 10, 10), 2, 2);
    } else {
      painter.setPen(
          QPen(ink, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      if (Saving) {
        painter.drawPolyline(QPolygonF{{-6, 0}, {-1, 5}, {7, -5}});
        return;
      }
      painter.drawLine(QPointF(0, 6), QPointF(0, -6));
      painter.drawLine(QPointF(-5, -1), QPointF(0, -6));
      painter.drawLine(QPointF(0, -6), QPointF(5, -1));
    }
  }

private:
  Colors Color;
  const ComposerBox &Composer;
  bool Stopping = false;
  bool Saving = false;
};

/// The welcome view uses the launcher's conversation mark, not a second
/// filled action.
class Mark final : public QWidget {
public:
  Mark(int size, const AppearanceContext *appearance, QWidget *parent)
      : QWidget(parent), Color(appearance) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedSize(size, size);
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    const auto inset = width() / 4;
    Icon.paint(painter, QRectF(rect()).adjusted(inset, inset, -inset, -inset),
               Color("IconNavigation"));
  }

private:
  VectorMark Icon{"comment"};
  Colors Color;
};

/// Six dots that say the title moves its window.
class Grip final : public QWidget {
public:
  Grip(const AppearanceContext *appearance, QWidget *parent)
      : QWidget(parent), Color(appearance) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }
  QSize sizeHint() const override { return {8, 14}; }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(Color("SecondaryText"));
    const QPointF center = QRectF(rect()).center();
    for (const qreal x : {-2.0, 2.0})
      for (const qreal y : {-4.5, 0.0, 4.5})
        painter.drawEllipse(center + QPointF(x, y), 1.0, 1.0);
  }

private:
  Colors Color;
};

/// The coordinate that leaves \p share of the free \p space before it; the
/// middle rounds down.
int along(double share, int space) {
  space = std::max(space, 0);
  return share == 0.5 ? space / 2 : qRound(share * space);
}

/// The share of the free room across where a card rests: the golden
/// section, on the side a line starts from.
double restShare(Qt::LayoutDirection direction) {
  return direction == Qt::RightToLeft ? 1 - RestShare : RestShare;
}

/// The top-left corner where a card of \p size rests in \p area.
QPoint restingPlace(QSize area, QSize size, Qt::LayoutDirection direction) {
  return {along(restShare(direction), area.width() - size.width()),
          along(0.5, area.height() - size.height())};
}

/// A card the person moves by its title and, when it is resizable, sizes by
/// its edges. It asks the host for the place through ViewPositionProperty.
/// Moved near where it rests in its parent, it snaps there.
class FloatingCard : public QFrame {
public:
  using Changed = std::function<void()>;

  FloatingCard(const char *name, const AppearanceContext *appearance,
               QWidget *parent)
      : QFrame(parent), Color(appearance) {
    setObjectName(QLatin1String(name));
    setAttribute(Qt::WA_StyledBackground);
    setMouseTracking(true);
    Sheet = chatStyle(Color);
    setStyleSheet(Sheet);
    // A system move may consume the mouse release. Coalesce the native
    // notifications rather than writing settings for each pointer sample.
    Settled.setSingleShot(true);
    Settled.setInterval(QGuiApplication::styleHints()->startDragTime());
    connect(&Settled, &QTimer::timeout, this, [this] {
      if (isWindow() && !Press && Placed)
        Placed();
    });
    Refresh.setSingleShot(true);
    connect(&Refresh, &QTimer::timeout, this, [this] {
      if (auto sheet = chatStyle(Color); sheet != Sheet) {
        Sheet = std::move(sheet);
        setStyleSheet(Sheet);
        if (Restyle)
          Restyle();
      }
    });
  }

  /// Let \p handle move the card; a double click there calls \p reset.
  void setHandle(QWidget *handle, Changed reset) {
    Handle = handle;
    Reset = std::move(reset);
    handle->installEventFilter(this);
    handle->setCursor(Qt::OpenHandCursor);
  }
  void setResizable(bool resizable) { Resizable = resizable; }
  /// Called after the person moved or resized the card.
  void onPlaced(Changed placed) { Placed = std::move(placed); }
  void onRestyled(Changed restyle) { Restyle = std::move(restyle); }
  void onDetached(std::function<void(QRect)> detach) {
    Detach = std::move(detach);
  }

  QSize sizeHint() const override {
    return Chosen.isValid() ? Chosen.expandedTo(minimumSizeHint())
                            : QFrame::sizeHint();
  }
  void setChosenSize(QSize size) {
    Chosen = size;
    updateGeometry();
  }
  QSize chosenSize() const { return Chosen; }
  bool moving() const { return Moving; }

protected:
  void moveEvent(QMoveEvent *event) override {
    QFrame::moveEvent(event);
    if (isWindow() && isVisible() && !Press)
      Settled.start();
  }
  void resizeEvent(QResizeEvent *event) override {
    QFrame::resizeEvent(event);
    if (!Resizable || !isVisible() || !event->oldSize().isValid())
      return;
    if (isWindow()) {
      if (!Press)
        Settled.start();
    } else {
      // The host can constrain a request, but never enlarge it. Retain a
      // direct enlargement across the next layout without learning a
      // temporary clamp when the workbench runs out of room.
      if (event->size().width() > Chosen.width() ||
          event->size().height() > Chosen.height())
        Chosen = event->size();
    }
  }

  // Mounted cards receive widget changes, not necessarily application
  // changes. Wait until the host has applied both palette and style sheet;
  // repolishing a child in the middle of that pass can leave a mixed theme.
  void changeEvent(QEvent *event) override {
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::FontChange ||
        event->type() == QEvent::StyleChange ||
        event->type() == QEvent::ApplicationPaletteChange ||
        event->type() == QEvent::ApplicationFontChange)
      Refresh.start(0);
  }

  bool eventFilter(QObject *object, QEvent *event) override {
    if (object != Handle)
      return QFrame::eventFilter(object, event);
    switch (event->type()) {
    case QEvent::MouseButtonPress: {
      const auto *mouse = static_cast<QMouseEvent *>(event);
      if (mouse->button() != Qt::LeftButton)
        break;
      begin(mouse->globalPosition(), {});
      return true;
    }
    case QEvent::MouseMove:
      if (Press && !Edges) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->buttons() & Qt::LeftButton)
          drag(*mouse);
        else
          finish();
        return true;
      }
      break;
    case QEvent::Hide:
      if (property(ViewMovingProperty).toBool())
        finish();
      break;
    case QEvent::MouseButtonRelease:
      if (Press &&
          static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
        finish();
        return true;
      }
      break;
    case QEvent::MouseButtonDblClick:
      if (static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton &&
          Reset) {
        Reset();
        return true;
      }
      break;
    default:
      break;
    }
    return QFrame::eventFilter(object, event);
  }

  void mousePressEvent(QMouseEvent *event) override {
    const auto edges = edgesAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && edges) {
      begin(event->globalPosition(), edges);
      event->accept();
      return;
    }
    QFrame::mousePressEvent(event);
  }
  void mouseMoveEvent(QMouseEvent *event) override {
    if (Press) {
      drag(*event);
      return;
    }
    showEdgeCursor(edgesAt(event->position().toPoint()));
    QFrame::mouseMoveEvent(event);
  }
  void mouseReleaseEvent(QMouseEvent *event) override {
    if (Press) {
      finish();
      return;
    }
    QFrame::mouseReleaseEvent(event);
  }
  void leaveEvent(QEvent *event) override {
    if (!Press)
      unsetCursor();
    QFrame::leaveEvent(event);
  }

private:
  Qt::Edges edgesAt(QPoint point) const {
    if (!Resizable)
      return {};
    Qt::Edges edges;
    if (point.x() < ResizeBand)
      edges |= Qt::LeftEdge;
    else if (point.x() >= width() - ResizeBand)
      edges |= Qt::RightEdge;
    if (point.y() < ResizeBand)
      edges |= Qt::TopEdge;
    else if (point.y() >= height() - ResizeBand)
      edges |= Qt::BottomEdge;
    return edges;
  }
  void showEdgeCursor(Qt::Edges edges) {
    const bool horizontal = edges & (Qt::LeftEdge | Qt::RightEdge);
    const bool vertical = edges & (Qt::TopEdge | Qt::BottomEdge);
    if (horizontal && vertical)
      setCursor((edges == (Qt::LeftEdge | Qt::TopEdge) ||
                 edges == (Qt::RightEdge | Qt::BottomEdge))
                    ? Qt::SizeFDiagCursor
                    : Qt::SizeBDiagCursor);
    else if (horizontal)
      setCursor(Qt::SizeHorCursor);
    else if (vertical)
      setCursor(Qt::SizeVerCursor);
    else
      unsetCursor();
  }
  void begin(QPointF global, Qt::Edges edges) {
    Press = global;
    Origin = geometry();
    Edges = edges;
    Moving = false;
  }
  void drag(const QMouseEvent &mouse) {
    const QPoint delta = (mouse.globalPosition() - *Press).toPoint();
    if (!Moving && delta.manhattanLength() <
                       QGuiApplication::styleHints()->startDragDistance())
      return;
    const bool first = !std::exchange(Moving, true);
    QRect target = Origin;
    if (!Edges) {
      if (first && Handle)
        Handle->setCursor(Qt::ClosedHandCursor);
      // Only a native press on this window can initiate a system drag.
      // During a pull out of the workbench the press belongs to the old
      // surface; carry that grab across instead.
      if (first && isWindow() && mouse.spontaneous() && windowHandle() &&
          windowHandle()->startSystemMove()) {
        finish();
        return;
      }
      target.translate(delta);
      if (const auto *parent = parentWidget(); parent && !isWindow()) {
        // The host reserves a toolbar and command line. While pulling the
        // title, cross those bands at pointer speed, not in a jump from
        // the edge of the free area to the edge of the window.
        if (Detach && !parent->rect().contains(target)) {
          setProperty(ViewMovingProperty, {});
          Origin.moveTopLeft(parent->mapToGlobal(Origin.topLeft()));
          Detach(Origin.translated(delta));
          if (Handle && QWidget::mouseGrabber() != Handle)
            Handle->grabMouse();
          return;
        }
        if (first)
          setProperty(ViewMovingProperty, true);
      }
      move(target.topLeft());
      return;
    }
    const QSize least = minimumSize().expandedTo(minimumSizeHint());
    if (Edges & Qt::LeftEdge)
      target.setLeft(
          std::min(Origin.left() + delta.x(), Origin.right() - least.width()));
    if (Edges & Qt::RightEdge)
      target.setRight(
          std::max(Origin.right() + delta.x(), Origin.left() + least.width()));
    if (Edges & Qt::TopEdge)
      target.setTop(
          std::min(Origin.top() + delta.y(), Origin.bottom() - least.height()));
    if (Edges & Qt::BottomEdge)
      target.setBottom(
          std::max(Origin.bottom() + delta.y(), Origin.top() + least.height()));
    if (isWindow()) {
      setGeometry(target);
    } else if (parentWidget()) {
      target = target.intersected(parentWidget()->rect());
      setChosenSize(target.size());
      setProperty(ViewPositionProperty, target.topLeft());
    }
  }
  void finish() {
    Press.reset();
    const bool placed = std::exchange(Moving, false);
    if (placed && !Edges && !isWindow() && parentWidget()) {
      // A resting place is a drop target, not a dead band while dragging.
      QPoint at = pos();
      const auto rest =
          restingPlace(parentWidget()->size(), size(), layoutDirection());
      if (Origin.topLeft() != rest && std::abs(at.x() - rest.x()) < RestSnap &&
          std::abs(at.y() - rest.y()) < RestSnap)
        at = rest;
      setProperty(ViewPositionProperty, at);
      setProperty(ViewMovingProperty, {});
    }
    Edges = {};
    if (Handle) {
      if (QWidget::mouseGrabber() == Handle)
        Handle->releaseMouse();
      Handle->setCursor(Qt::OpenHandCursor);
    }
    if (placed && Placed)
      Placed();
  }

  Colors Color;
  QString Sheet;
  QPointer<QWidget> Handle;
  QTimer Refresh, Settled;
  Changed Reset, Placed, Restyle;
  std::function<void(QRect)> Detach;
  std::optional<QPointF> Press;
  QRect Origin;
  QSize Chosen;
  Qt::Edges Edges;
  bool Moving = false;
  bool Resizable = false;
};

/// The distance of \p widget's bottom-right corner from its parent's, which
/// keeps a corner element in its corner while the workbench resizes.
QPoint cornerOffset(const QWidget &widget) {
  const auto *parent = widget.parentWidget();
  if (!parent)
    return {};
  const QRect area = parent->rect();
  return {area.right() - widget.geometry().right(),
          area.bottom() - widget.geometry().bottom()};
}

QPoint topLeftFor(const QWidget &widget, QPoint offset, QSize size) {
  const auto *parent = widget.parentWidget();
  if (!parent)
    return {};
  const QRect area = parent->rect();
  return {area.right() - offset.x() - size.width() + 1,
          area.bottom() - offset.y() - size.height() + 1};
}

class DecisionButton final : public QPushButton {
public:
  DecisionButton(const QString &title, const AppearanceContext *appearance,
                 QWidget *parent)
      : QPushButton(title, parent), Color(appearance) {
    setAutoDefault(false);
    setFlat(true);
    setCursor(Qt::PointingHandCursor);
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QStyleOptionButton option;
    initStyleOption(&option);
    // Cancel takes focus on open, but only keyboard navigation needs a ring.
    if (!Color.highContrast() &&
        !(option.state & QStyle::State_KeyboardFocusChange))
      option.state &= ~QStyle::State_HasFocus;
    // The sheet's :focus rule draws the ring on the same arc as the fill.
    option.state &= ~QStyle::State_KeyboardFocusChange;
    QStylePainter painter(this);
    // Erase the workbench's square underlay before drawing the rounded face.
    painter.fillRect(rect(), Color("Window"));
    painter.drawControl(QStyle::CE_PushButton, option);
  }

private:
  Colors Color;
};

// This is a short question on the conversation, not another workbench.
// Keep a real window-modal dialog, but give it one surface all the way
// to its edge, without the desktop title bar and its shadow gutter.
class DecisionSheet final : public QDialog {
public:
  DecisionSheet(const AppearanceContext *appearance, QWidget *parent)
      : QDialog(parent, Qt::Dialog | Qt::FramelessWindowHint |
                            Qt::NoDropShadowWindowHint),
        Color(appearance) {
    setAttribute(Qt::WA_TranslucentBackground);
  }

  QHBoxLayout *header(const QString &title, QToolButton *close) {
    setWindowTitle(title);
    Heading->setObjectName("NeverDHarnessDecisionTitle");
    Heading->setTextFormat(Qt::PlainText);
    Heading->setText(title);
    Heading->setWordWrap(true);
    Heading->setAttribute(Qt::WA_TransparentForMouseEvents);
    close->setObjectName("NeverDHarnessDecisionClose");
    connect(close, &QToolButton::clicked, this, &QDialog::reject);
    auto *row = new QHBoxLayout;
    row->addWidget(Heading, 1);
    row->addWidget(close);
    return row;
  }

protected:
  void mousePressEvent(QMouseEvent *event) override {
    if (event->button() == Qt::LeftButton &&
        event->position().y() <= Heading->geometry().bottom() &&
        windowHandle()->startSystemMove())
      return;
    QDialog::mousePressEvent(event);
  }

  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    // Snap the straight segments to device pixels, even at fractional
    // scales. Only the rounded corners should need partial coverage.
    const qreal scale = devicePixelRatioF();
    painter.scale(1 / scale, 1 / scale);
    const int stroke = Color.highContrast() ? qRound(scale) : 1;
    const qreal inset = stroke / 2.0;
    const QRectF bounds(QPointF(), size() * scale);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(Color("FloatingWindowBorder"), stroke));
    painter.setBrush(Color("Window"));
    const auto radius = DecisionRadius * scale;
    painter.drawRoundedRect(bounds.adjusted(inset, inset, -inset, -inset),
                            radius, radius);
  }

private:
  Colors Color;
  QLabel *const Heading = new QLabel(this);
};

class FloatingChat final : public QObject {
  Q_DECLARE_TR_FUNCTIONS(neverd::gui::pluginui::FloatingChat)

public:
  FloatingChat(Context &context, QObject &lifetime)
      : QObject(&lifetime), Host(context),
        Appearance(dynamic_cast<AppearanceContext *>(&context)) {
    loadTranslations();
  }

  bool mount(QString &error) {
    const bool mirrored = QGuiApplication::layoutDirection() == Qt::RightToLeft;
    const Placement corner{
        mirrored ? Qt::BottomLeftCorner : Qt::BottomRightCorner, {}};
    auto *ball = Host.mountView(
        "launcher", corner,
        [this](QWidget *parent) { return new Launcher(Appearance, parent); },
        error);
    if (!ball)
      return false;
    Ball = static_cast<Launcher *>(ball);
    auto *panel = Host.mountView(
        "chat", corner, [this](QWidget *parent) { return makePanel(parent); },
        error);
    if (!panel)
      return false;
    Panel = static_cast<FloatingCard *>(panel);
    Panel->hide();
    auto *teaching = Host.mountView(
        "teaching", {corner.Corner, "launcher"},
        [this](QWidget *parent) { return makeTeaching(parent); }, error);
    if (!teaching)
      return false;
    Teaching = teaching;
    Teaching->hide();
    if (auto *menu = dynamic_cast<MenuContext *>(&Host)) {
      if (!menu->mountMenuAction(
              "open-chat",
              [this](QObject *parent) {
                auto *action = new QAction(parent);
                action->setObjectName("NeverDHarnessOpenChat");
                action->setShortcut(
                    QKeySequence(QString::fromLatin1(OpenShortcut)));
                connect(action, &QAction::triggered, this,
                        [this] { toggleFromKeyboard(); });
                // A window shortcut on the workbench menu alone cannot
                // reach the same conversation once it is detached.
                Panel->addAction(action);
                OpenAction = action;
                return action;
              },
              error) ||
          !menu->mountMenuAction(
              "show-launcher",
              [this](QObject *parent) {
                auto *action = new QAction(parent);
                action->setObjectName("NeverDHarnessLauncherVisibility");
                action->setCheckable(true);
                action->setChecked(
                    QSettings().value(LauncherVisibleKey, true).toBool());
                connect(action, &QAction::triggered, this,
                        &FloatingChat::setLauncherVisible);
                LauncherAction = action;
                return action;
              },
              error))
        return false;
    }
    retranslate();
    Ball->installEventFilter(this);
    Panel->installEventFilter(this);
    Prompt->installEventFilter(this);
    watchSurface();
    connect(Ball, &QAbstractButton::clicked, this, [this] {
      if (Panel->isVisible())
        hidePanel();
      else
        showPanel(true);
    });
    Host.watchContext(this,
                      [this](const auto &context) { updateContext(context); });
    connect(&Process, &harness::HarnessProcess::received, this,
            &FloatingChat::receive);
    connect(&Process, &harness::HarnessProcess::failed, this,
            [this](const auto &error) { disconnected(error); });
    restorePlaces();
    updateContext(Host.captureContext());
    Ball->setVisible(!LauncherAction || LauncherAction->isChecked());
    return true;
  }

private:
  QWidget *makePanel(QWidget *parent) {
    auto *panel = new FloatingCard("NeverDHarnessChat", Appearance, parent);
    panel->setResizable(true);
    panel->setMinimumSize(ChatMinimumSize);
    panel->setChosenSize(ChatSize);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(16, 8, 12, 16);
    // The full caption target already leaves space around its face. Keep
    // the gaps even so a queued update still leaves room for Stop at 300px.
    layout->setSpacing(8);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    // The title row moves the window, as a window's title bar does.
    auto *title = new QWidget(panel);
    title->setObjectName("NeverDHarnessTitleBar");
    auto *heading = new QHBoxLayout(title);
    heading->setContentsMargins(0, 0, 0, 0);
    heading->setSpacing(2);
    heading->addWidget(new Grip(Appearance, title));
    Title = new QLabel(title);
    Title->setObjectName("NeverDHarnessTitle");
    Title->setTextFormat(Qt::PlainText);
    Title->installEventFilter(this);
    Title->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto font = Title->font();
    font.setBold(true);
    Title->setFont(font);
    Title->setMinimumWidth(0);
    Title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    heading->addSpacing(6);
    heading->addWidget(Title, 1);
    NewButton = new GlyphButton(GlyphButton::Glyph::Add, Appearance, title);
    NewButton->setObjectName("NeverDHarnessNewChat");
    connect(NewButton, &QToolButton::clicked, this,
            [this] { requestChat("newChat", {ActiveChat}); });
    heading->addWidget(NewButton);
    ChatsButton = new GlyphButton(GlyphButton::Glyph::Chats, Appearance, title);
    ChatsButton->setObjectName("NeverDHarnessChats");
    connect(ChatsButton, &QToolButton::clicked, this,
            [this] { requestChat("listChats"); });
    ChatMenu = ChatsButton->createPopup();
    ChatMenu->setObjectName("NeverDHarnessChatMenu");
    ChatMenu->installEventFilter(this);
    heading->addWidget(ChatsButton);
    MoreButton = new GlyphButton(GlyphButton::Glyph::More, Appearance, title);
    MoreButton->setObjectName("NeverDHarnessMore");
    MoreMenu = MoreButton->createPopup();
    MoreMenu->setObjectName("NeverDHarnessMoreMenu");
    connect(MoreButton, &QToolButton::clicked, this, [this] { showMore(); });
    heading->addWidget(MoreButton);
    CloseButton = new CaptionClose(Appearance, title);
    CloseButton->setObjectName("NeverDHarnessClose");
    connect(CloseButton, &QToolButton::clicked, this, [this] { hidePanel(); });
    heading->addWidget(CloseButton);
    layout->addWidget(title);
    panel->setHandle(title, [this] { resetChatPlace(); });
    panel->onPlaced([this] { saveChatPlace(); });
    panel->onDetached([this](QRect bounds) { floatPanel(bounds); });

    Body = new QWidget(panel);
    // The card has its own resize bounds. A changing progress label,
    // queue or transcript must not change the host's preferred geometry.
    Body->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto *body = new QVBoxLayout(Body);
    body->setContentsMargins(0, 0, 4, 0);
    body->setSpacing(8);
    body->addWidget(makeCommandBar(Body));
    // An empty conversation says what the Harness does in the middle of the
    // window and offers first questions just above the composer, as VS
    // Code's chat welcomes a new conversation. It scrolls in a small window
    // rather than cut its lines.
    auto *welcomeArea = new QScrollArea(Body);
    welcomeArea->setObjectName("NeverDHarnessWelcomeArea");
    welcomeArea->setFrameShape(QFrame::NoFrame);
    welcomeArea->setWidgetResizable(true);
    welcomeArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    welcomeArea->viewport()->setAutoFillBackground(false);
    Welcome = welcomeArea;
    WelcomeContent = new QWidget(welcomeArea);
    WelcomeContent->setObjectName("NeverDHarnessWelcome");
    WelcomeContent->setAutoFillBackground(false);
    auto *welcome = new QVBoxLayout(WelcomeContent);
    welcome->setContentsMargins(0, 8, 0, 0);
    welcome->setSpacing(5);
    welcome->addStretch(1);
    WelcomeMark = new Mark(WelcomeMarkSize, Appearance, WelcomeContent);
    welcome->addWidget(WelcomeMark, 0, Qt::AlignHCenter);
    // A step above the window's title, which says only whose window it is.
    WelcomeTitle = new QLabel(WelcomeContent);
    WelcomeTitle->setObjectName("NeverDHarnessWelcomeTitle");
    auto titleFont = WelcomeTitle->font();
    titleFont.setWeight(QFont::DemiBold);
    if (titleFont.pixelSize() > 0)
      titleFont.setPixelSize(qRound(titleFont.pixelSize() * 1.35));
    else
      titleFont.setPointSizeF(titleFont.pointSizeF() * 1.35);
    WelcomeTitle->setFont(titleFont);
    WelcomeTitle->setWordWrap(true);
    WelcomeTitle->setAlignment(Qt::AlignHCenter);
    welcome->addWidget(WelcomeTitle);
    WelcomeText = new QLabel(WelcomeContent);
    WelcomeText->setObjectName("NeverDHarnessWelcomeText");
    WelcomeText->setWordWrap(true);
    WelcomeText->setTextFormat(Qt::PlainText);
    WelcomeText->setAlignment(Qt::AlignHCenter);
    welcome->addWidget(WelcomeText);
    welcome->addStretch(1);
    for (int index = 0; index < SuggestionCount; ++index) {
      auto *suggestion =
          new SuggestionButton(index, Appearance, WelcomeContent);
      connect(suggestion, &QAbstractButton::clicked, this, [this, suggestion] {
        Prompt->setPlainText(suggestion->text());
        sendOrStop();
      });
      welcome->addWidget(suggestion);
      Suggestions[index] = suggestion;
    }
    welcomeArea->setWidget(WelcomeContent);
    welcomeArea->installEventFilter(this);
    body->addWidget(Welcome, 1);
    History = new ChatTranscript(
        [this](const QUrl &url, QTextBrowser *source) {
          if (url.scheme() == "nd-evidence" && Ready && !url.host().isEmpty())
            previewEvidence(url, source);
        },
        [this](const QString &runId) {
          if (Ready)
            invoke("execution", {runId});
        },
        Appearance,
        [this](ChatTranscript::Tool action, QWidget *owner) {
          return messageButton(action, owner);
        },
        [this](ChatTranscript::Tool action, const QString &id,
               const QString &text) { messageCommand(action, id, text); },
        Body);
    History->SelectReplyVersion = [this](const QString &key, int index) {
      requestChat("selectReplyVersion", {ActiveChat, key, index});
    };
    History->ReadPicture = [this](const QString &key, ReceiveImage receive) {
      if (Ready && ImageInputs && invoke("readImage", {key}))
        ImageReaders.insert(RequestId, std::move(receive));
      else
        receive({});
    };
    History->AttachPicture = [this](const ChatImage &image) {
      if (!Prompt->ImagesEnabled)
        return;
      QString error;
      if (!Images->add(image, error))
        setStatus(error);
      Prompt->setFocus();
    };
    // At the smallest size the transcript can scroll in two lines. A
    // scroll area's default minimum would squash the Stop button instead.
    History->setMinimumHeight(2 * History->fontMetrics().height());
    body->addWidget(History, 3);
    History->hide();
    Evidence = new ChatEvidence(Appearance, Body);
    body->addWidget(Evidence, 2);
    connect(Evidence, &ChatEvidence::dismissed, this,
            &FloatingChat::closeEvidence);
    connect(Evidence, &ChatEvidence::openRequested, this, [this] {
      if (!LocateRequest && !PreviewRequest && PendingChat.isEmpty() &&
          !EvidenceId.isEmpty() &&
          invoke("locateEvidence", {ActiveChat, EvidenceId}))
        LocateRequest = RequestId;
    });
    Passage = new ChatPassage(Appearance, Body);
    body->addWidget(Passage, 2);
    History->AskPassage = [this](const QJsonObject &anchor) {
      openPassage(anchor);
    };
    History->ShowQuote = [this](const QJsonObject &anchor) {
      jumpToQuote(anchor);
    };
    History->QuotePassage = [this](const QJsonObject &anchor) {
      if (!Prompt->isReadOnly() && Editing == Edit::None) {
        closePassage();
        Quotes->append(anchor);
        Prompt->setFocus(Qt::ShortcutFocusReason);
      }
    };
    connect(Passage, &ChatPassage::jump, this, &FloatingChat::jumpToQuote);
    connect(Passage, &ChatPassage::request, this,
            &FloatingChat::passageRequest);
    connect(Passage, &ChatPassage::dismiss, this, [this] { closePassage(); });
    connect(Passage, &ChatPassage::quote, this, [this](const QString &text) {
      if (Editing == Edit::None && !Prompt->isReadOnly()) {
        closePassage();
        messageCommand(Tool::Quote, {}, text);
      }
    });
    Body->installEventFilter(this);
    Status = new QLabel(Body);
    Status->setObjectName("NeverDHarnessStatus");
    Status->setTextFormat(Qt::PlainText);
    Status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    Status->installEventFilter(this);
    Status->hide();
    auto *activity = new QHBoxLayout;
    GoalButton = new QToolButton(Body);
    GoalButton->setObjectName("NeverDHarnessGoalStatus");
    GoalButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    GoalButton->setIconSize({15, 15});
    GoalButton->setCursor(Qt::PointingHandCursor);
    GoalButton->hide();
    connect(GoalButton, &QToolButton::clicked, this,
            [this] { showTask(true, {}); });
    activity->addWidget(GoalButton);
    activity->addWidget(Status, 1);
    body->addLayout(activity);
    Queue = new ChatQueue(Appearance, Body);
    body->addWidget(Queue);
    connect(Queue, &ChatQueue::followUp, this, &FloatingChat::followUp);
    connect(Queue, &ChatQueue::promote, this,
            [this](const QString &key, const QString &run) {
              if (!QueueRequest && !run.isEmpty() && run == Queue->turn() &&
                  !Queue->message(key).isEmpty())
                submitQueueAction("steerQueued", {ActiveChat, key, run},
                                  "promote");
            });
    connect(Queue, &ChatQueue::change, this,
            [this](const QString &key, const QString &operation) {
              changeQueue(key, operation);
            });

    // Address and selection have their own line. The model name can shrink
    // to its sliders without taking space from the question or Send.
    auto *composer = new ComposerBox(Appearance, Body);
    composer->setObjectName("NeverDHarnessComposer");
    auto *compose = new QVBoxLayout(composer);
    compose->setContentsMargins(10, 8, 9, 8);
    compose->setSpacing(5);
    auto *attachments = new QHBoxLayout;
    attachments->setSpacing(4);
    IncludeContext = new ContextChip(Appearance, composer);
    attachments->addWidget(IncludeContext);
    NoBinary = new QLabel(composer);
    NoBinary->setObjectName("NeverDHarnessNoBinary");
    NoBinary->setWordWrap(true);
    NoBinary->setTextFormat(Qt::PlainText);
    attachments->addWidget(NoBinary, 1);
    EditingLabel = new QLabel(composer);
    EditingLabel->setObjectName("NeverDHarnessEditing");
    EditingLabel->setTextFormat(Qt::PlainText);
    EditingLabel->setWordWrap(true);
    attachments->addWidget(EditingLabel, 1);
    SaveEdit = new QToolButton(composer);
    SaveEdit->setObjectName("NeverDHarnessSaveEdit");
    SaveEdit->setFocusPolicy(Qt::TabFocus);
    SaveEdit->setCursor(Qt::PointingHandCursor);
    SaveEdit->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(SaveEdit, &QToolButton::clicked, this, [this] { saveEdit(); });
    attachments->addWidget(SaveEdit);
    CancelEdit =
        new GlyphButton(GlyphButton::Glyph::Close, Appearance, composer);
    CancelEdit->setObjectName("NeverDHarnessCancelEdit");
    connect(CancelEdit, &QToolButton::clicked, this, [this] { endEdit(); });
    attachments->addWidget(CancelEdit);
    attachments->addStretch();
    RestoreDraft =
        new GlyphButton(GlyphButton::Glyph::Draft, Appearance, composer);
    RestoreDraft->setObjectName("NeverDHarnessRestoreDraft");
    RestoreDraft->hide();
    connect(RestoreDraft, &QToolButton::clicked, this, [this] {
      if (Stashed.contains(ActiveChat))
        swapDraft();
      else if (DraftControls && HasSavedDraft && !Prompt->composing())
        requestChat("restoreChatDraft", {ActiveChat});
    });
    attachments->addWidget(RestoreDraft);
    AddImages =
        new GlyphButton(GlyphButton::Glyph::Image, Appearance, composer);
    AddImages->setObjectName("NeverDHarnessAddImages");
    attachments->addWidget(AddImages);
    connect(AddImages, &QToolButton::clicked, this, [this] {
      auto *picker = new QFileDialog(
          Panel, AddImages->accessibleName(), {},
          QCoreApplication::translate(
              "AttachmentButton",
              "Images (*.png *.jpg *.jpeg *.webp *.gif *.bmp)"));
      picker->setFileMode(QFileDialog::ExistingFiles);
      connect(picker, &QFileDialog::filesSelected, this,
              [this, chat = ActiveChat](const QStringList &paths) {
                if (chat != ActiveChat || !Prompt->ImagesEnabled)
                  return;
                QList<QUrl> urls;
                for (const auto &path : paths)
                  urls.append(QUrl::fromLocalFile(path));
                QMimeData data;
                data.setUrls(urls);
                Prompt->InsertImages(&data);
              });
      showChatDialog(*picker);
    });
    if (auto *investigation = dynamic_cast<InvestigationContext *>(&Host)) {
      Transfer =
          new GlyphButton(GlyphButton::Glyph::Transfer, Appearance, composer);
      Transfer->setObjectName("NeverDHarnessTransfer");
      connect(Transfer, &QToolButton::clicked, this, [this, investigation] {
        investigation->previewObservation(Prompt->toPlainText().trimmed());
      });
      attachments->addWidget(Transfer);
    }
    compose->addLayout(attachments);

    Quotes = new ChatQuotes(Appearance, true, composer);
    compose->addWidget(Quotes);
    connect(Quotes, &ChatQuotes::jump, this, &FloatingChat::jumpToQuote);
    Images = new ChatImages(composer);
    Images->setObjectName("NeverDHarnessImages");
    compose->addWidget(Images);
    Images->Changed = [this] {
      if (!Images->empty() && ModelState == Options::Deferred)
        requestOptions();
      updateControls();
    };
    Prompt = new PromptEdit(composer);
    Prompt->InsertImages = [this](const QMimeData *mime) {
      QString error;
      if (!Images->insert(mime, error))
        setStatus(error);
      Prompt->setFocus();
    };
    composer->setAcceptDrops(true);
    composer->installEventFilter(this);
    Prompt->viewport()->installEventFilter(this);
    Picker = new ChatPicker(Appearance, Prompt, composer, Body);
    Picker->installEventFilter(this);
    connect(Prompt, &QPlainTextEdit::textChanged, this, [this] {
      if (Editing == Edit::None && ModelState == Options::Deferred &&
          !Prompt->document()->isEmpty())
        requestOptions();
      if (!Restoring && !Prompt->composing() && Prompt->hasFocus() &&
          !Prompt->isReadOnly() && Editing == Edit::None)
        Picker->complete();
      updateControls();
    });
    compose->addWidget(Prompt);

    auto *commands = new QHBoxLayout;
    commands->setSpacing(4);
    CommandsButton =
        new GlyphButton(GlyphButton::Glyph::Commands, Appearance, composer);
    CommandsButton->setObjectName("NeverDHarnessCommands");
    commands->addWidget(CommandsButton);
    connect(CommandsButton, &QToolButton::clicked, Picker,
            &ChatPicker::openCommands);
    SettingsButton =
        new GlyphButton(GlyphButton::Glyph::Settings, Appearance, composer);
    SettingsButton->setObjectName("NeverDHarnessSettings");
    ModelMenu = SettingsButton->createPopup();
    ModelMenu->setObjectName("NeverDHarnessModelMenu");
    connect(SettingsButton, &QToolButton::clicked, this, [this] {
      if (!SessionModelControls || !Ready || !HasProject) {
        openGlobalSettings();
      } else if (ModelState == Options::Loaded) {
        showModelMenu();
      } else {
        OpenModel = true;
        requestOptions();
      }
    });
    connect(qApp, &QGuiApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState state) {
              if (state == Qt::ApplicationActive && AwaitingSettings)
                settingsReturned();
            });
    commands->addWidget(SettingsButton);
    Effort = new GlyphButton(GlyphButton::Glyph::Effort, Appearance, composer);
    Effort->setObjectName("NeverDHarnessEffort");
    EffortMenu = Effort->createPopup();
    EffortMenu->setObjectName("NeverDHarnessEffortMenu");
    connect(Effort, &QToolButton::clicked, this, [this] {
      if (ModelState == Options::Loaded)
        showEffortMenu();
      else {
        OpenEffort = true;
        requestOptions();
      }
    });
    connect(EffortMenu, &QMenu::triggered, this,
            [this](QAction *action) { pickEffort(action->data()); });
    commands->addWidget(Effort);
    commands->addStretch();
    Meter = new ChatUsage(Appearance, composer);
    connect(Meter, &QToolButton::clicked, this, &FloatingChat::showUsage);
    commands->addWidget(Meter);
    Send = new SendButton(Appearance, composer);
    Send->setObjectName("NeverDHarnessSend");
    connect(Send, &QPushButton::clicked, this, [this] { sendOrStop(); });
    commands->addWidget(Send);
    compose->addLayout(commands);
    body->addWidget(composer);
    layout->addWidget(Body, 1);
    Preferences = new ChatPrompts(
        Appearance,
        [this](const QJsonObject &before, const QJsonObject &layers) {
          requestRow("setChatPrompts", PromptTarget,
                     {ActiveChat, before, layers});
        },
        [this] { closePreferences(); }, panel);
    layout->addWidget(Preferences, 1);
    Task = new ChatTask(
        Appearance,
        [this](const QString &action, const QJsonObject &values) {
          applyTask(action, values);
        },
        [this] { closeTask(); }, panel);
    layout->addWidget(Task, 1);
    auto *keys = new ChatShortcuts(panel);
    const auto shortcut = [this, keys](const QKeySequence &key, auto action) {
      keys->bind(Body, key, action);
    };
    keys->bind(Preferences, QKeySequence::Save,
               [this] { Preferences->save(); });
    keys->bind(Passage, QKeySequence::Save, [this] { Passage->flush(); });
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter})
      keys->bind(Passage->editor(), QKeySequence(key),
                 [this] { Passage->submit(); });
    keys->bind(Evidence, QKeySequence::Copy,
               [this] { Evidence->copyShortcut(); });
    // Register before the broader Ctrl+F binding in the chat picker.
    keys->bind(Evidence, QKeySequence::Find, [this] { Evidence->showFind(); });
    keys->bind(Find, QKeySequence("Alt+Down"),
               [this] { Search->showOptions(); });
    ModelId->bind(*Picker, *keys);
    Picker->bind(*keys, [this](bool consumesInput) {
      return chatCommands(consumesInput);
    });
    shortcut(QKeySequence("Ctrl+Shift+P"), [this] { CommandsButton->click(); });
    shortcut(QKeySequence("Ctrl+="), [this] { History->zoom(1); });
    shortcut(QKeySequence("Ctrl+G"), [this] {
      if (!Evidence->stepFind(1) && Find->isVisible())
        findMatch(1);
    });
    shortcut(QKeySequence("Ctrl+Shift+G"), [this] {
      if (!Evidence->stepFind(-1) && Find->isVisible())
        findMatch(-1);
    });
    keys->bind(panel, QKeySequence(Qt::Key_Escape), [this] {
      if (!Task->isHidden())
        closeTask();
      else if (!Preferences->isHidden())
        closePreferences();
      else if (Picker->isVisible())
        Picker->dismiss();
      else if (!Passage->isHidden())
        closePassage();
      else if (!EvidenceId.isEmpty()) {
        if (!Evidence->closeFind())
          closeEvidence();
      } else if (!CommandBar->isHidden())
        closeCommand();
      else if (Editing != Edit::None)
        endEdit();
      else if (History->hasPassageMark())
        History->returnToReading();
      else
        hidePanel();
    });
    panel->onRestyled([this] {
      // Recolor the open view in place. In particular, don't reload a
      // prompt scope or restart an in-progress search to change its icons.
      Preferences->refreshIcons();
      Task->refreshIcons();
      Quotes->refresh();
      if (!Passage->isHidden())
        Passage->refresh();
      updateGoalButton();
      if (!Evidence->isHidden())
        Evidence->refresh();
      Queue->retranslate();
      Search->updateOptions();
      ModelId->refreshIcons();
      Picker->refreshIcons();
      History->refreshAppearance();
    });
    return panel;
  }

  QWidget *makeCommandBar(QWidget *panel) {
    auto *row = new QWidget(panel);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    Search = new ChatFind(Appearance, row);
    Find = Search->field();
    ChatName = new QLineEdit(row);
    ChatName->setObjectName("NeverDHarnessChatName");
    ChatName->setProperty("neverdSearchField", true);
    layout->addWidget(Search, 1);
    layout->addWidget(ChatName, 1);
    ModelId = new ChatModelField(Appearance, row);
    connect(ModelId, &ChatModelField::requestList, this, [this](int request) {
      if (!invoke("listChatModels", {ActiveChat, request}))
        ModelId->receive({{"requestId", request}, {"failed", true}});
    });
    connect(
        ModelId, &ChatModelField::cancelList, this, [this](bool keepChoices) {
          if (Ready && ChatModelList)
            invoke(keepChoices ? "cancelChatModelRefresh" : "cancelChatModels");
        });
    layout->addWidget(ModelId, 1);
    const auto add = [&](GlyphButton::Glyph shape) {
      auto *button = new GlyphButton(shape, Appearance, row);
      layout->addWidget(button);
      return button;
    };
    ModelEffort = add(GlyphButton::Glyph::Effort);
    ModelEffort->setObjectName("NeverDHarnessModelEffort");
    ModelEffortMenu = ModelEffort->createPopup();
    connect(ModelEffort, &QToolButton::clicked, this,
            [this] { showEffortMenu(/*draft=*/true); });
    connect(ModelEffortMenu, &QMenu::triggered, this, [this](QAction *choice) {
      ModelId->setEffort(choice->data());
      ModelId->setFocus(Qt::ShortcutFocusReason);
    });
    connect(ModelId, &ChatModelField::choicesChanged, this,
            &FloatingChat::updateModelEffort);
    Previous = add(GlyphButton::Glyph::Previous);
    Next = add(GlyphButton::Glyph::Next);
    ApplyName = add(GlyphButton::Glyph::Check);
    CloseCommand = add(GlyphButton::Glyph::Close);
    connect(Search, &ChatFind::changed, this, [this] { findMatch(); });
    connect(Find, &QLineEdit::returnPressed, this, [this] {
      findMatch(QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier)
                    ? -1
                    : 1);
    });
    connect(Previous, &QToolButton::clicked, this, [this] { findMatch(-1); });
    connect(Next, &QToolButton::clicked, this, [this] { findMatch(1); });
    connect(ChatName, &QLineEdit::returnPressed, ApplyName,
            &QToolButton::click);
    connect(ChatName, &QLineEdit::textChanged, this,
            [this] { updateControls(); });
    connect(ModelId, &QLineEdit::returnPressed, ApplyName, &QToolButton::click);
    connect(ModelId, &QLineEdit::textChanged, this, [this] {
      updateModelEffort();
      updateControls();
    });
    connect(ApplyName, &QToolButton::clicked, this, [this] {
      if (ModelId->isVisible())
        requestChat("setSessionModel", {ActiveChat, ModelId->overrides()});
      else
        requestRow("renameChat", RenameTarget,
                   {ActiveChat, ChatName->text().trimmed()});
    });
    connect(CloseCommand, &QToolButton::clicked, this,
            [this] { closeCommand(); });
    row->hide();
    CommandBar = row;
    return row;
  }

  void findMatch(int step = 0, qsizetype changedFrom = -1) {
    const auto result = History->findText(Search->query(), step, changedFrom);
    Search->display(result.Current, result.Total);
    Previous->setEnabled(result.Total > 0);
    Next->setEnabled(result.Total > 0);
    if (step)
      Find->setFocus(Qt::ShortcutFocusReason);
  }

  enum class Command { Find, Rename, Model };
  static void hint(QAbstractButton *button, const QString &label) {
    button->setToolTip(label);
    button->setAccessibleName(label);
  }

  void showCommand(Command command) {
    const bool search = command == Command::Find;
    const bool model = command == Command::Model;
    Search->setVisible(search);
    Previous->setVisible(search);
    Next->setVisible(search);
    ApplyName->setVisible(!search);
    ChatName->setVisible(command == Command::Rename);
    ModelId->setVisible(model);
    ModelEffort->setVisible(model && ChatModelList);
    hint(ApplyName, model ? tr("Use for this chat") : tr("Rename chat"));
    if (!search) {
      Search->reset();
      if (model)
        ModelId->begin(ModelOptions, SessionModel, ChatModelList);
      else {
        RenameTarget = ActiveChat;
        ChatName->setText(ActiveTitle);
      }
    } else if (Find->text().isEmpty()) {
      findMatch();
    }
    CommandBar->show();
    updateControls();
    QLineEdit *field = search ? Find : model ? ModelId : ChatName;
    field->setFocus(Qt::ShortcutFocusReason);
    field->selectAll();
  }

  void showFind() {
    if (History->empty() || !PendingChat.isEmpty() ||
        (!CommandBar->isHidden() && Search->isHidden()))
      return;
    // Seed before moving focus, so a later occurrence in the transcript
    // stays selected even if an earlier message contains the same words.
    const auto selected = History->selectedLine();
    if (!selected.isEmpty())
      Find->setText(selected);
    showCommand(Command::Find);
  }

  void closeCommand() {
    if (PendingChat == "renameChat" || PendingChat == "setSessionModel")
      return;
    Search->reset();
    if (!ModelId->isHidden())
      ModelId->finish();
    CommandBar->hide();
    updateControls();
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  using Tool = ChatTranscript::Tool;
  QToolButton *messageButton(Tool action, QWidget *owner) {
    using Glyph = GlyphButton::Glyph;
    if (action == Tool::PreviousAnswer || action == Tool::NextAnswer) {
      const bool previous = action == Tool::PreviousAnswer;
      auto *button =
          new GlyphButton(previous ? Glyph::PreviousAnswer : Glyph::NextAnswer,
                          Appearance, owner);
      button->setObjectName(previous ? "NeverDHarnessPreviousAnswer"
                                     : "NeverDHarnessNextAnswer");
      return button;
    }
    const auto shape = action == Tool::Copy    ? Glyph::Copy
                       : action == Tool::Edit  ? Glyph::Edit
                       : action == Tool::Quote ? Glyph::Quote
                                               : Glyph::Reuse;
    auto *button = new GlyphButton(shape, Appearance, owner);
    button->setObjectName(action == Tool::Copy   ? "NeverDHarnessCopyMessage"
                          : action == Tool::Edit ? "NeverDHarnessEditMessage"
                          : action == Tool::Quote
                              ? "NeverDHarnessQuoteMessage"
                              : "NeverDHarnessReuseMessage");
    if (action == Tool::Copy) {
      auto *restore = new QTimer(button);
      restore->setSingleShot(true);
      connect(button, &QToolButton::clicked, button, [button, restore] {
        button->setGlyph(Glyph::Check);
        restore->start(1000);
      });
      connect(restore, &QTimer::timeout, button,
              [button] { button->setGlyph(Glyph::Copy); });
    }
    return button;
  }

  // Stashes and per-chat swaps stay in memory. Only an explicit local
  // save copies the text and cursor (not the attachment or effort) to disk.
  struct Draft {
    QString Text;
    int Anchor = 0;
    int Position = 0;
    bool Attach = true;
    std::optional<QString> Effort;
    ChatPictures Pictures;
    QJsonArray Passages;
    bool empty() const {
      return Text.isEmpty() && Pictures.isEmpty() && Passages.isEmpty();
    }
  };

  Draft draft() const {
    const auto cursor = Prompt->textCursor();
    return {Prompt->toPlainText(), cursor.anchor(),
            cursor.position(),     IncludeContext->isChecked(),
            SelectedEffort,        Images->pictures(),
            Quotes->quotes()};
  }

  void restoreDraft(const Draft &saved) {
    QScopedValueRollback restoring(Restoring, true);
    Picker->dismiss(false);
    SelectedEffort = saved.Effort;
    updateModelLabels();
    IncludeContext->setChecked(saved.Attach);
    Quotes->setQuotes(saved.Passages);
    Images->setPictures(saved.Pictures);
    Prompt->setPlainText(saved.Text);
    auto cursor = Prompt->textCursor();
    cursor.setPosition(saved.Anchor);
    cursor.setPosition(saved.Position, QTextCursor::KeepAnchor);
    Prompt->setTextCursor(cursor);
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  void updatePromptHint() {
    const auto editing = tr("Editing · Save without sending");
    SaveEdit->setText(tr("Save"));
    SaveEdit->setToolTip(
        editing + " · " +
        QKeySequence("Ctrl+Return").toString(QKeySequence::NativeText));
    EditingLabel->setText(
        Editing == Edit::Resend ? ChatTranscript::tr("Send from here")
        : Editing == Edit::Queue
            ? QCoreApplication::translate("InputQueue", "Edit queued message")
            : editing);
    Prompt->setHint(Editing != Edit::None ? tr("Edit message")
                    : Document            ? tr("Ask about this code…")
                                          : tr("Ask about this function…"));
  }

  void messageCommand(Tool action, const QString &id, const QString &source) {
    if (action == Tool::Copy) {
      QGuiApplication::clipboard()->setText(source);
      return;
    }
    if (Editing != Edit::None || !PendingChat.isEmpty() || QueueRequest ||
        (action != Tool::Quote && (Running || !Queue->empty())))
      return;
    if (!CommandBar->isHidden())
      closeCommand();
    if (action == Tool::Rewind || action == Tool::Fork) {
      if (History->canBranch(action))
        confirmThread(action, id, source);
      return;
    }
    if (action == Tool::Edit || action == Tool::SendFromHere) {
      if (!ChatControls || id.isEmpty())
        return;
      BeforeEdit = draft();
      Quotes->setQuotes({});
      Images->setPictures({});
      EditingKey = id;
      Editing = action == Tool::SendFromHere ? Edit::Resend : Edit::Message;
      updatePromptHint();
      Prompt->setPlainText(source);
      Prompt->moveCursor(QTextCursor::End);
      updateControls();
    } else {
      auto cursor = Prompt->textCursor();
      cursor.movePosition(QTextCursor::End);
      cursor.beginEditBlock();
      if (!Prompt->document()->isEmpty())
        cursor.insertText("\n\n");
      if (action == Tool::Quote)
        cursor.insertText("> " + QString(source).replace("\n", "\n> ") +
                          "\n\n");
      else
        cursor.insertText(source);
      cursor.endEditBlock();
      Prompt->setTextCursor(cursor);
    }
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  void endEdit() {
    if (Editing == Edit::None || !PendingChat.isEmpty() || QueueRequest ||
        !Pending.isEmpty())
      return;
    Editing = Edit::None;
    EditingKey.clear();
    updatePromptHint();
    restoreDraft(std::exchange(BeforeEdit, {}));
    updateControls();
  }

  // A teaching card, shown once beside the button, as Fluent teaches a new
  // entry point: what it does and that it moves.
  QWidget *makeTeaching(QWidget *parent) {
    auto *card = new FloatingCard("NeverDHarnessTeaching", Appearance, parent);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(17, 15, 17, 14);
    layout->setSpacing(8);
    TeachingTitle = new QLabel(card);
    auto font = TeachingTitle->font();
    font.setBold(true);
    TeachingTitle->setFont(font);
    layout->addWidget(TeachingTitle);
    TeachingText = new QLabel(card);
    TeachingText->setObjectName("NeverDHarnessTeachingText");
    TeachingText->setWordWrap(true);
    TeachingText->setTextFormat(Qt::PlainText);
    layout->addWidget(TeachingText);
    TeachingDone = new QPushButton(card);
    TeachingDone->setObjectName("NeverDHarnessTeachingDone");
    TeachingDone->setProperty("customButtonFace", true);
    TeachingDone->setAutoDefault(false);
    TeachingDone->setFocusPolicy(Qt::TabFocus);
    TeachingDone->setCursor(Qt::PointingHandCursor);
    connect(TeachingDone, &QPushButton::clicked, this,
            [this] { dismissTeaching(); });
    layout->addWidget(TeachingDone, 0, Qt::AlignRight);
    return card;
  }

  void retranslate() {
    const auto shortcut = QKeySequence(QString::fromLatin1(OpenShortcut))
                              .toString(QKeySequence::NativeText);
    if (OpenAction)
      OpenAction->setText(tr("Open NeverD Harness"));
    if (LauncherAction)
      LauncherAction->setText(tr("Show Ask Agent button"));
    updateTitle();
    hint(AddImages,
         QCoreApplication::translate("AttachmentButton", "Add images…"));
    hint(NewButton, tr("New chat"));
    NewButton->setToolTip(
        NewButton->accessibleName() + "  ·  " +
        QKeySequence(QKeySequence::New).toString(QKeySequence::NativeText));
    hint(ChatsButton, tr("Chat history"));
    hint(CommandsButton,
         QCoreApplication::translate("ChatComposer", "Search commands"));
    CommandsButton->setToolTip(
        CommandsButton->accessibleName() + "  ·  " +
        QKeySequence("Ctrl+Shift+P").toString(QKeySequence::NativeText));
    hint(Previous, tr("Previous match"));
    hint(Next, tr("Next match"));
    hint(ApplyName,
         ModelId->isVisible() ? tr("Use for this chat") : tr("Rename chat"));
    hint(CloseCommand, tr("Close (Esc)"));
    hint(CancelEdit, tr("Cancel edit"));
    Find->setPlaceholderText(tr("Find in chat"));
    Find->setAccessibleName(Find->placeholderText());
    ChatName->setPlaceholderText(tr("Chat name"));
    ChatName->setAccessibleName(ChatName->placeholderText());
    ModelId->setPlaceholderText(tr("Model ID for this chat"));
    ModelId->setAccessibleName(ModelId->placeholderText());
    Title->setAlignment(Qt::AlignVCenter | Qt::AlignAbsolute |
                        (Title->layoutDirection() == Qt::RightToLeft
                             ? Qt::AlignRight
                             : Qt::AlignLeft));
    if (Transfer) {
      Transfer->setToolTip(tr("Send selection to linked investigation…"));
      Transfer->setAccessibleName(Transfer->toolTip());
    }
    updateModelLabels();
    hint(MoreButton, tr("More actions"));
    Preferences->retranslate();
    Task->retranslate();
    Quotes->refresh();
    if (!Passage->isHidden())
      Passage->refresh();
    updateGoalButton();
    if (!Evidence->isHidden())
      Evidence->refresh();
    Queue->retranslate();
    CloseButton->setToolTip(tr("Close (Esc)"));
    CloseButton->setAccessibleName(tr("Close the conversation"));
    Panel->findChild<QWidget *>("NeverDHarnessTitleBar")
        ->setToolTip(tr("Drag to move · Double-click to put it back"));
    updatePromptHint();
    NoBinary->setText(tr("Open a file to ask about its analysis."));
    IncludeContext->setAccessibleName(tr("Attach current selection"));
    WelcomeTitle->setText(tr("Ask about the code you are reading"));
    WelcomeText->setText(tr(
        "NeverD Harness reads this analysis through the workbench and answers "
        "with evidence you can open. It proposes changes; it never makes "
        "them on its own."));
    updateSuggestions();
    TeachingTitle->setText(Launcher::askLabel());
    TeachingText->setText(
        tr("Press %1 to ask about this code. Drag the button or title bar "
           "to move it. Use More (⋯) to detach or reset the chat.")
            .arg(shortcut));
    TeachingDone->setText(tr("Got it"));
    if (auto *card = static_cast<FloatingCard *>(Teaching.data()))
      card->setChosenSize(
          {TeachingWidth, card->layout()->totalHeightForWidth(TeachingWidth)});
    updateContext(Host.captureContext());
  }

  void loadTranslations() {
    const QString language =
        Appearance ? Appearance->language() : QStringLiteral("en");
    if (language == LoadedLanguage)
      return;
    LoadedLanguage = language;
    QCoreApplication::removeTranslator(&Translator);
    QString resource = language;
    resource.replace(QLatin1Char('-'), QLatin1Char('_'));
    if (language != QLatin1String("en") &&
        Translator.load(QStringLiteral(":/neverd-harness-ui/i18n/"
                                       "neverd-harness-ui_") +
                        resource + QStringLiteral(".qm")))
      QCoreApplication::installTranslator(&Translator);
    // The CLI writes progress and errors in the same language.
    if (Process.active())
      Process.send({{"command", "language"}, {"language", language}});
  }

  bool eventFilter(QObject *object, QEvent *event) override {
    if ((event->type() == QEvent::DragEnter ||
         event->type() == QEvent::DragMove || event->type() == QEvent::Drop) &&
        (object == Prompt->parentWidget() || object == Prompt->viewport())) {
      auto *drop = static_cast<QDropEvent *>(event);
      if (ChatImages::accepts(drop->mimeData())) {
        if (!Prompt->ImagesEnabled)
          drop->ignore();
        else {
          drop->setDropAction(Qt::CopyAction);
          drop->accept();
          if (event->type() == QEvent::Drop)
            Prompt->InsertImages(drop->mimeData());
        }
        return true;
      }
    }
    if (object == Picker &&
        (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
      // A half-covered introduction or suggestion can look like a command
      // in the palette. The empty space is kept; the composer never moves.
      WelcomeContent->setVisible(event->type() == QEvent::Hide);
    }
    if (object == ChatMenu && HistoryControls && ChatMenu->isVisible()) {
      // The platform can send ContextMenu on either press or release.
      // Complete one gesture on the same row, without activating that chat.
      if (event->type() == QEvent::MouseButtonPress ||
          event->type() == QEvent::MouseButtonRelease) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::RightButton) {
          auto *row = ChatMenu->actionAt(mouse->pos());
          if (event->type() == QEvent::MouseButtonPress) {
            PressedChat = row;
            ChatMenu->setActiveAction(row);
          } else if (row == std::exchange(PressedChat, nullptr)) {
            showChatActions(row);
          }
          return true;
        }
      }
      if (event->type() == QEvent::ContextMenu) {
        const auto *menu = static_cast<QContextMenuEvent *>(event);
        if (menu->reason() != QContextMenuEvent::Mouse)
          showChatActions(ChatMenu->activeAction());
        else if (!PressedChat)
          showChatActions(ChatMenu->actionAt(menu->pos()));
        return true;
      }
    }
    if (object == Body && Prompt && !Passage->isHidden() &&
        event->type() == QEvent::Resize)
      fitPassage();
    if (object == Title && (event->type() == QEvent::Resize ||
                            event->type() == QEvent::FontChange))
      updateTitle();
    if (object == Status && (event->type() == QEvent::Resize ||
                             event->type() == QEvent::FontChange))
      fitStatus();
    if (object == Panel.data() && event->type() == QEvent::Close &&
        Panel->isWindow()) {
      // The host owns the mount. A window-manager close is still Hide.
      event->ignore();
      hidePanel();
      return true;
    }
    // The file can already be open when the plugin is mounted. Until
    // the launcher is shown the hint has no visible anchor.
    if (object == Ball.data() && event->type() == QEvent::Show)
      maybeTeach();
    if (object == Ball.data() && handleLauncherDrag(event))
      return true;
    if (object == Ball.data() && event->type() == QEvent::ContextMenu) {
      showLauncherMenu(static_cast<QContextMenuEvent *>(event)->globalPos());
      return true;
    }
    // The host moved the views to another window, as into focus mode's
    // workspace and back: each place is a share of what holds it.
    if ((object == Ball.data() || object == Panel.data()) &&
        event->type() == QEvent::ParentChange) {
      watchSurface();
      applyPlaces();
    }
    // The launcher or the host can hide the card while a question is
    // open. A dialog is a window: hiding its parent need not dismiss it.
    // Cancel only this card's requests, not on a system minimize.
    if (object == Panel.data() && event->type() == QEvent::Hide &&
        !event->spontaneous()) {
      for (auto *dialog :
           Panel->findChildren<QDialog *>(Qt::FindDirectChildrenOnly))
        if (dialog->isVisible() && dialog->isModal())
          dialog->reject();
    }
    // However the conversation shows or hides, the button follows it.
    if (Ball && object == Panel.data() &&
        (event->type() == QEvent::Show || event->type() == QEvent::Hide))
      Ball->setChecked(event->type() == QEvent::Show);
    if (object == Ball.data() && event->type() == QEvent::LanguageChange) {
      loadTranslations();
      retranslate();
    } else if (Surface && object == Surface.data() &&
               event->type() == QEvent::Resize) {
      applyPlaces();
    } else if (object == Welcome && WelcomeText &&
               (event->type() == QEvent::Resize ||
                event->type() == QEvent::Show)) {
      fitWelcome();
    } else if (object == Prompt) {
      switch (event->type()) {
      case QEvent::ShortcutOverride:
      case QEvent::KeyPress: {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (Prompt->composing())
          break;
        const auto modifiers = key->modifiers() & ~Qt::KeypadModifier;
        if (Prompt->document()->isEmpty() && Editing == Edit::None &&
            !History->empty() && !Prompt->isReadOnly()) {
          if (key->key() == Qt::Key_Up && !Running && Queue->empty() &&
              (modifiers == Qt::NoModifier ||
               modifiers == Qt::ControlModifier)) {
            event->accept();
            if (event->type() == QEvent::KeyPress && !key->isAutoRepeat()) {
              if (modifiers == Qt::ControlModifier)
                History->restoreLastQuestion();
              else
                History->browseQuestions(*Picker, {}, false);
            }
            return true;
          }
          if (modifiers == Qt::NoModifier &&
              History->readPage(key->key(),
                                event->type() == QEvent::KeyPress)) {
            event->accept();
            return true;
          }
        }
        if (key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter)
          break;
        // Keep the original workbench chord as an alias for the shared
        // next-turn shortcut. Return must never activate the Stop button.
        const bool enqueue =
            modifiers == Qt::ControlModifier ||
            (canFollowUp() &&
             modifiers == (Qt::ControlModifier | Qt::ShiftModifier));
        if (modifiers != Qt::NoModifier && !enqueue &&
            modifiers != Qt::AltModifier)
          break;
        event->accept();
        if (event->type() == QEvent::ShortcutOverride || key->isAutoRepeat())
          return true;
        if (Editing == Edit::Resend && modifiers == Qt::ControlModifier)
          SaveEdit->click();
        else if (modifiers != Qt::NoModifier)
          followUp(enqueue ? "queue" : "steer");
        else if (Editing == Edit::None && canFollowUp())
          Queue->submitDefault();
        else if (!Running || Editing == Edit::Queue)
          sendOrStop();
        return true;
      }
      default:
        break;
      }
    }
    return false;
  }

  void showLauncherMenu(QPoint global) {
    auto *menu = new QMenu(Ball);
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    menu->addAction(
        Panel->isVisible() ? tr("Close the conversation")
                           : tr("Open the conversation"),
        this, [this] { Panel->isVisible() ? hidePanel() : showPanel(true); });
    menu->addSeparator();
    menu->addAction(Ball->docked() ? tr("Undock from the side")
                                   : tr("Dock to the side"),
                    this, [this] { setDocked(!Ball->docked()); });
    auto *reset = menu->addAction(tr("Reset position"), this, [this] {
      LauncherOffset.reset();
      QSettings().remove(LauncherOffsetKey);
      setDocked(false);
      applyPlaces();
    });
    reset->setEnabled(LauncherOffset.has_value() || Ball->docked());
    menu->addSeparator();
    menu->addAction(tr("Hide the button"), this,
                    [this] { setLauncherVisible(false); });
    menu->popup(global);
  }

  bool handleLauncherDrag(QEvent *event) {
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
      const auto *mouse = static_cast<QMouseEvent *>(event);
      if (mouse->button() == Qt::LeftButton) {
        PressPosition = mouse->globalPosition();
        LauncherOrigin = Ball->pos();
      }
      break;
    }
    case QEvent::MouseMove: {
      const auto *mouse = static_cast<QMouseEvent *>(event);
      if (!PressPosition || !mouse->buttons().testFlag(Qt::LeftButton))
        break;
      const auto delta = (mouse->globalPosition() - *PressPosition).toPoint();
      if (!Dragging) {
        if (delta.manhattanLength() <
            QGuiApplication::styleHints()->startDragDistance())
          break;
        Dragging = true;
        Ball->setDown(false);
        Ball->setCursor(Qt::ClosedHandCursor);
        dismissTeaching();
      }
      Ball->setProperty(ViewPositionProperty, LauncherOrigin + delta);
      event->accept();
      return true;
    }
    case QEvent::MouseButtonRelease:
      if (static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton &&
          finishDrag()) {
        event->accept();
        return true;
      }
      break;
    case QEvent::UngrabMouse:
    case QEvent::Hide:
      finishDrag();
      break;
    default:
      break;
    }
    return false;
  }

  bool finishDrag() {
    PressPosition.reset();
    if (!std::exchange(Dragging, false))
      return false;
    Ball->setCursor(Qt::PointingHandCursor);
    // Let go at the side, the button docks there; away from it, it is the
    // full button again.
    if (const auto *parent = Ball->parentWidget()) {
      const bool mirrored = Ball->layoutDirection() == Qt::RightToLeft;
      const int distance =
          mirrored ? Ball->geometry().left()
                   : parent->rect().right() - Ball->geometry().right();
      setDocked(distance <= DockReach, false);
    }
    LauncherOffset = cornerOffset(*Ball);
    QSettings().setValue(LauncherOffsetKey, *LauncherOffset);
    applyPlaces();
    return true;
  }

  void setDocked(bool docked, bool place = true) {
    Ball->setDocked(docked);
    QSettings().setValue(LauncherDockedKey, docked);
    if (place)
      applyPlaces();
  }

  // The host may put the views in another window the person works in, as
  // focus mode's workspace, and back.
  void watchSurface() {
    auto *surface = Ball->parentWidget();
    if (surface == Surface)
      return;
    if (Surface)
      Surface->removeEventFilter(this);
    Surface = surface;
    if (Surface)
      Surface->installEventFilter(this);
  }

  void restorePlaces() {
    QSettings settings;
    if (const auto offset = settings.value(LauncherOffsetKey);
        offset.metaType().id() == QMetaType::QPoint)
      LauncherOffset = offset.toPoint();
    Ball->setDocked(settings.value(LauncherDockedKey, false).toBool());
    if (const auto place = settings.value(ChatPlaceKey);
        place.metaType().id() == QMetaType::QPointF) {
      const QPointF share = place.toPointF();
      if (std::isfinite(share.x()) && std::isfinite(share.y()))
        ChatPlace = QPointF(std::clamp(share.x(), 0.0, 1.0),
                            std::clamp(share.y(), 0.0, 1.0));
    }
    if (const auto size = settings.value(ChatSizeKey);
        size.metaType().id() == QMetaType::QSize)
      Panel->setChosenSize(size.toSize().expandedTo(ChatMinimumSize));
    applyPlaces();
    const auto geometry = settings.value(ChatWindowKey).toByteArray();
    if (!geometry.isEmpty())
      floatPanel({}, geometry);
  }

  // The button keeps its distance from the workbench's bottom-right corner,
  // or keeps to the side when docked. The conversation keeps its share of the
  // room it can move in, where it opens until the person moves it, so it
  // keeps that place while the workbench resizes.
  void applyPlaces() {
    if (LauncherOffset || Ball->docked()) {
      QPoint offset = LauncherOffset.value_or(QPoint());
      const bool mirrored = Ball->layoutDirection() == Qt::RightToLeft;
      const QSize size = Ball->sizeHint();
      QPoint topLeft = topLeftFor(*Ball, offset, size);
      if (Ball->docked() && Ball->parentWidget())
        topLeft.setX(mirrored ? 0
                              : Ball->parentWidget()->width() - size.width());
      Ball->setProperty(ViewPositionProperty, topLeft);
    } else {
      Ball->setProperty(ViewPositionProperty, QVariant());
    }
    if (const auto *parent = Panel->parentWidget();
        parent && !Panel->isWindow()) {
      const QSize size = Panel->sizeHint();
      const QSize room = parent->size() - size;
      Panel->setProperty(
          ViewPositionProperty,
          ChatPlace
              ? QPoint(along(ChatPlace->x(), room.width()),
                       along(ChatPlace->y(), room.height()))
              : restingPlace(parent->size(), size, Panel->layoutDirection()));
    }
  }

  // The same mounted view and worker survive both transitions. The
  // workbench-relative size and position are separate from screen geometry.
  void floatPanel(QRect bounds, const QByteArray &geometry = {}) {
    const bool show = Panel->isVisible();
    // Reparenting can otherwise focus a toolbar button instead of the
    // field the person was typing in before pulling the title.
    const QPointer<QWidget> focus =
        Panel->moving() ? Panel->focusWidget() : nullptr;
    // Keep the opaque card and its mount, but let the chat own its sheets.
    // Qt can skip a Tool as transient parent, leaving a macOS confirmation
    // behind the very window it blocks.
    Panel->setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    if (!geometry.isEmpty()) {
      if (!Panel->restoreGeometry(geometry))
        return dockPanel();
    } else {
      Panel->setGeometry(bounds);
    }
    updateTitle();
    if (show) {
      Panel->show();
      if (!Panel->moving()) {
        Panel->raise();
        Panel->activateWindow();
        saveChatPlace();
      }
      (focus ? focus.data() : Prompt)->setFocus(Qt::OtherFocusReason);
    }
  }
  void dockPanel() {
    QSettings().remove(ChatWindowKey);
    const bool show = Panel->isVisible();
    Panel->setWindowFlags(Qt::Widget);
    updateTitle();
    applyPlaces();
    if (show) {
      Panel->show();
      Panel->raise();
      Panel->window()->activateWindow();
      Prompt->setFocus();
    }
  }
  void saveChatPlace() {
    if (Panel->isWindow()) {
      QSettings().setValue(ChatWindowKey, Panel->saveGeometry());
      return;
    }
    const auto *parent = Panel->parentWidget();
    if (!parent)
      return;
    // Where the person put it: the host may not have laid it out yet.
    const auto requested = Panel->property(ViewPositionProperty);
    const QPoint at = requested.metaType().id() == QMetaType::QPoint
                          ? requested.toPoint()
                          : Panel->pos();
    const QSize size = Panel->sizeHint();
    const QSize room = parent->size() - size;
    const auto direction = Panel->layoutDirection();
    const QPoint rest = restingPlace(parent->size(), size, direction);
    // Let go where it opens, it keeps that share exactly.
    const auto part = [](int position, int space, int rest, double share) {
      return position == rest || space <= 0
                 ? share
                 : std::clamp(double(position) / space, 0.0, 1.0);
    };
    ChatPlace =
        QPointF(part(at.x(), room.width(), rest.x(), restShare(direction)),
                part(at.y(), room.height(), rest.y(), 0.5));
    QSettings settings;
    settings.setValue(ChatPlaceKey, *ChatPlace);
    settings.setValue(ChatSizeKey, Panel->chosenSize());
  }

  // A double click on the title puts the conversation back where it opens,
  // at its first size.
  void resetChatPlace() {
    if (Panel->isWindow())
      dockPanel();
    ChatPlace.reset();
    Panel->setChosenSize(ChatSize);
    QSettings settings;
    settings.remove(ChatPlaceKey);
    settings.remove(ChatSizeKey);
    applyPlaces();
  }

  void toggleFromKeyboard() {
    auto *current = QApplication::focusWidget();
    if (!Panel->isVisible()) {
      showPanel(true);
    } else if (!Panel->isAncestorOf(current)) {
      FocusBefore = current;
      if (Panel->isWindow()) {
        Panel->raise();
        Panel->activateWindow();
      }
      Prompt->setFocus(Qt::ShortcutFocusReason);
    } else {
      hidePanel();
    }
  }

  void showPanel(bool focus) {
    dismissTeaching();
    if (auto *current = QApplication::focusWidget();
        current && !Panel->isAncestorOf(current))
      FocusBefore = current;
    Panel->show();
    Panel->raise();
    Ball->setUnread(false);
    if (Ball->returning()) {
      Ball->setReturning(false);
      if (LauncherAction && !LauncherAction->isChecked())
        Ball->hide();
    }
    if (focus) {
      if (Panel->isWindow())
        Panel->activateWindow();
      if (Task->isVisible())
        Task->focusField();
      else if (Preferences->isVisible())
        Preferences->focusField();
      else
        Prompt->setFocus(Qt::OtherFocusReason);
    }
    if (!Ready)
      openConversation(Host.captureContext());
    else if (ModelState == Options::Loaded)
      requestOptions();
  }

  // Closing gives the keyboard back to the view that had it, as VS Code's
  // quick chat returns to the editor.
  void hidePanel() {
    UsageRequest = 0;
    closePassage();
    closeEvidence();
    const bool hadFocus = Panel->isAncestorOf(QApplication::focusWidget());
    Panel->hide();
    if (hadFocus && FocusBefore && FocusBefore->isVisible()) {
      if (Panel->isWindow())
        FocusBefore->window()->activateWindow();
      FocusBefore->setFocus(Qt::OtherFocusReason);
    }
  }

  void maybeTeach() {
    if (!Teaching || Teaching->isVisible() || !HasProject ||
        !Ball->isVisible() || Panel->isVisible() ||
        QSettings().value(TeachingKey, false).toBool())
      return;
    Teaching->show();
    Teaching->raise();
  }

  void dismissTeaching() {
    if (!Teaching || !Teaching->isVisible())
      return;
    Teaching->hide();
    QSettings().setValue(TeachingKey, true);
  }

  void setLauncherVisible(bool visible) {
    QSettings settings;
    settings.setValue(LauncherVisibleKey, visible);
    if (LauncherAction)
      LauncherAction->setChecked(visible);
    if (visible) {
      Ball->show();
      return;
    }
    dismissTeaching();
    Ball->hide();
    if (settings.value(LauncherHintKey, false).toBool())
      return;
    settings.setValue(LauncherHintKey, true);
    const auto shortcut = QKeySequence(QString::fromLatin1(OpenShortcut))
                              .toString(QKeySequence::NativeText);
    auto *hint = new QMessageBox(
        QMessageBox::Information, tr("NeverD Harness"),
        tr("%1 still opens the conversation. To show the button again, choose "
           "Plugins → NeverD Harness → Show Ask Agent button.")
            .arg(shortcut),
        QMessageBox::Ok, Ball->parentWidget());
    hint->setObjectName("NeverDHarnessLauncherHint");
    showChatDialog(*hint);
  }

  void updateTitle() {
    const QString brand = tr("NeverD Harness");
    auto name = ActiveTitle;
    if (name.isEmpty() && ActiveNumber > 1)
      name = tr("New chat %1").arg(ActiveNumber);
    // In a background chat's settings its name appears above the editor.
    // Don't label those preferences with the unrelated active chat.
    if (Preferences && !Preferences->isHidden() && !PromptTitle.isEmpty())
      name.clear();
    // Prefer the current name to an orphaned separator on small cards.
    const auto metrics = Title->fontMetrics();
    const auto prefix = brand + "  ·  ";
    if (name.isEmpty())
      name = brand;
    else if (Title->width() >= metrics.horizontalAdvance(prefix) +
                                   std::min(metrics.horizontalAdvance(name),
                                            8 * metrics.averageCharWidth()))
      name.prepend(prefix);
    Title->setText(metrics.elidedText(name, Qt::ElideRight, Title->width()));
    Title->setAccessibleName(name);
    // The title bar can show a private excerpt; the OS window list cannot.
    if (Panel)
      Panel->setWindowTitle(brand);
  }

  void requestChat(const QString &action, const QJsonArray &args = {},
                   std::function<void(const QJsonArray &)> applied = {}) {
    if (!ChatControls || !Ready || !HasProject || Running || QueueRequest ||
        !Queue->empty() || !PendingChat.isEmpty())
      return;
    Passage->flush();
    PendingChat = action;
    ChatApplied = std::move(applied);
    updateControls();
    if (!invoke(action, args))
      disconnected(tr("Could not initialize NeverD Harness CLI."), true);
  }

  enum class Decision { Remove, Branch, SaveDraft };

  // These choices require a full explanation, not a native message box
  // squeezed to the width of the selected chat title. Only the excerpt
  // can elide. Never interpret the name or the excerpt as rich text.
  void confirm(Decision type, const QString &title, const QString &detail,
               const QString &button, std::function<void()> apply,
               const QString &excerpt = {}) {
    const bool removing = type == Decision::Remove;
    const bool saving = type == Decision::SaveDraft;
    auto *dialog = new DecisionSheet(Appearance, Panel);
    dialog->setObjectName(saving     ? "NeverDHarnessConfirmDraft"
                          : removing ? "NeverDHarnessConfirmRemoval"
                                     : "NeverDHarnessConfirmThread");
    dialog->setAccessibleDescription(detail);
    auto *layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(24, 16, 24, 20);
    layout->setSpacing(10);
    auto *close = new CaptionClose(Appearance, dialog);
    hint(close, tr("Close (Esc)"));
    layout->addLayout(dialog->header(title, close));
    auto label = [&](const char *name, const QString &text) {
      auto *row = new QLabel(dialog);
      row->setObjectName(name);
      row->setTextFormat(Qt::PlainText);
      row->setText(text);
      row->setWordWrap(true);
      layout->addWidget(row);
      return row;
    };
    const int width = std::clamp(
        DecisionMeasure * dialog->fontMetrics().averageCharWidth(), 336, 480);
    if (!excerpt.isEmpty()) {
      auto *quote = label("NeverDHarnessDecisionQuote", {});
      quote->setText(quote->fontMetrics().elidedText(
          excerpt.simplified(), Qt::ElideRight, width - 22));
    }
    label("NeverDHarnessDecisionDetail", detail)->setMinimumWidth(width);
    auto *row = new QHBoxLayout;
    row->addStretch();
    auto *cancel = new DecisionButton(tr("Cancel"), Appearance, dialog);
    auto *accept = new DecisionButton(button, Appearance, dialog);
    cancel->setObjectName("NeverDHarnessDismiss");
    accept->setObjectName(saving     ? "NeverDHarnessKeepDraft"
                          : removing ? "NeverDHarnessConfirmDelete"
                                     : "NeverDHarnessCreateThread");
    row->setSpacing(8);
    row->addWidget(cancel);
    row->addWidget(accept);
    layout->addSpacing(8);
    layout->addLayout(row);
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(accept, &QPushButton::clicked, dialog, &QDialog::accept);
    connect(
        dialog, &QDialog::accepted, this,
        [this, apply = std::move(apply), chat = ActiveChat, binding = Binding] {
          if (chat == ActiveChat && binding == Binding && Editing == Edit::None)
            apply();
        });
    cancel->setFocus(Qt::OtherFocusReason);
    showChatDialog(*dialog);
  }

  void confirmThread(Tool action, const QString &key, const QString &source) {
    const bool rewind = action == Tool::Rewind;
    const auto title = rewind ? QCoreApplication::translate(
                                    "ChatComposer", "Rewind to a question")
                              : QCoreApplication::translate(
                                    "ChatTranscript", "Fork into a new chat");
    const auto hint =
        rewind ? QCoreApplication::translate(
                     "ChatTranscript",
                     "Only earlier public text is copied. This question "
                     "becomes an unsent draft in a new chat. The original chat "
                     "and project files stay unchanged.")
               : QCoreApplication::translate(
                     "ChatTranscript",
                     "Copy completed exchanges into an independent chat. No "
                     "jobs or approvals are copied. Nothing is sent.");
    const auto button =
        rewind ? QCoreApplication::translate("ChatTranscript", "Rewind")
               : QCoreApplication::translate("ChatTranscript", "Fork chat");
    confirm(
        Decision::Branch, title, hint, button,
        [this, action, key, source] {
          if (!History->canBranch(action))
            return;
          const auto chat = ActiveChat;
          if (action == Tool::Fork) {
            requestChat("forkChat", {chat, key});
          } else {
            requestChat("rewindChat", {chat, key},
                        [this, source](const QJsonArray &) {
                          // The source question is only a draft. Do not attach
                          // the current workbench selection or send anything on
                          // behalf of the user.
                          const auto cursor = int(source.size());
                          restoreDraft({source, cursor, cursor, false, {}, {}});
                        });
          }
        },
        source);
  }

  void confirmRemoval(const QJsonArray &ids,
                      const std::optional<QString> &name = std::nullopt) {
    const bool clear = !name;
    const auto title = clear ? tr("Clear chat history?") : tr("Delete chat?");
    const auto text =
        clear
            ? tr("All visible chats for this file, including pinned chats and "
                 "drafts, will be deleted. Archived chats are kept. This "
                 "cannot be undone.")
            : tr("“%1” and its draft will be deleted. This cannot be undone.")
                  .arg(*name);
    confirm(Decision::Remove, title, text,
            clear ? tr("Clear history") : tr("Delete chat"),
            [this, ids, clear] {
              if (!HistoryControls)
                return;
              const auto discard = [this, ids](const QJsonArray &) {
                // The old active draft may just have been saved. Remove exactly
                // the confirmed set, never the hidden archive.
                for (const auto &id : ids) {
                  Drafts.remove(id.toString());
                  Stashed.remove(id.toString());
                }
                Meter->hide();
              };
              if (clear)
                requestChat("clearChats", {ActiveChat, ids}, discard);
              else
                requestChat("deleteChat", {ActiveChat, ids.first()}, discard);
            });
  }

  void requestRow(const QString &action, const QString &id, QJsonArray args) {
    if (id != ActiveChat)
      args.append(id); // The original chat's empty id is a valid target.
    requestChat(action, args);
  }

  void showPrompts(const QString &id, const QString &title = {}) {
    PromptTarget = id;
    PromptTitle = id == ActiveChat ? QString{} : title;
    requestRow("chatPrompts", id, {ActiveChat});
  }

  void showChatActions(QAction *row) {
    if (!row || row->menu() ||
        !row->objectName().startsWith("NeverDHarnessSession:"))
      return;
    const auto id = row->data().toString();
    const auto name = row->property("chatName").toString();
    const bool pinned = row->property("pinned").toBool();
    // Make a real submenu only for this gesture. Qt can anchor it to
    // either side of the row, keep history open on Escape, and dismiss
    // the whole chain before an action opens a question.
    auto *menu = new QMenu(ChatMenu);
    menu->setObjectName("NeverDHarnessChatActions");
    connect(menu, &QMenu::aboutToHide, row, [row] { row->setMenu(nullptr); });
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    const Colors color(Appearance);
    if (ChatRowControls) {
      auto *pin = menu->addAction(
          PinIcon.icon(color), pinned ? tr("Unpin chat") : tr("Pin chat"), this,
          [this, id, pinned] {
            requestRow("pinChat", id, {ActiveChat, !pinned});
          });
      pin->setObjectName("NeverDHarnessPinChat");
      auto *rename = menu->addAction(RenameIcon.icon(color), tr("Rename chat"),
                                     this, [this, id, name] {
                                       showCommand(Command::Rename);
                                       RenameTarget = id;
                                       ChatName->setText(name);
                                       ChatName->selectAll();
                                     });
      rename->setObjectName("NeverDHarnessRenameChat");
      if (PromptControls) {
        auto *settings = menu->addAction(
            PromptIcon.icon(color),
            QCoreApplication::translate("WorkspaceSettings", "System prompt"),
            this, [this, id, name] { showPrompts(id, name); });
        settings->setObjectName("NeverDHarnessRowPrompt");
      }
    }
    if (ArchiveControls) {
      auto *archive = menu->addAction(
          ArchiveIcon.icon(color), tr("Archive chat"), this,
          [this, id] { requestChat("archiveChat", {ActiveChat, id}); });
      archive->setObjectName("NeverDHarnessArchiveChat");
      menu->addSeparator();
    }
    auto *remove = menu->addAction(
        chatIcon("list_remove", color("IconError")), tr("Delete chat…"), this,
        [this, id, name] { confirmRemoval({id}, name); });
    remove->setObjectName("NeverDHarnessDeleteChat");
    row->setMenu(menu);
    ChatMenu->setActiveAction(row);
  }

  // Keep the desktop composer's bindings local to this mounted view. Never
  // put an action in the workbench menu or on the application shortcut map.
  ChatPicker::Options chatCommands(bool consumesInput = false) {
    ChatPicker::Options rows;
    const bool writing = Editing == Edit::None && PendingChat.isEmpty() &&
                         !QueueRequest &&
                         (CommandBar->isHidden() || !Search->isHidden());
    const bool idle = writing && !Running && Queue->empty();
    const bool sessions = idle && ChatControls && HasProject && Ready;
    const bool reading = !History->empty() && writing;
    const auto add = [&](const char *key, QString label, CommandIcon mark,
                         QString shortcut, bool enabled, auto choose,
                         bool argument = false) {
      rows.append({std::move(label),
                   mark.Name,
                   mark.Ink,
                   std::move(choose),
                   key,
                   std::move(shortcut),
                   {},
                   argument,
                   enabled});
    };
    // Put the actions for a live turn ahead of unavailable idle commands.
    add("stop", tr("Stop the current response"), {"close_small", "IconError"},
        {}, Running, [this](const QString &) { Send->click(); });
    add("queue", tr("View queued messages"), {"view_list"}, {},
        writing && !Queue->empty(),
        [this](const QString &) { Queue->openMenu(); });
    add("new", tr("New chat"), {"start_new", "IconNavigation"}, "Ctrl+N",
        sessions, [this](const QString &) { NewButton->click(); });
    add("model", tr("Model for this chat"), ModelIcon, {}, idle,
        [this](const QString &) { SettingsButton->click(); });
#ifdef Q_OS_MACOS
    const QString physical = "Meta+";
#else
    const QString physical = "Ctrl+";
#endif
    add("effort", tr("Reasoning effort"), EffortIcon, physical + "Shift+M",
        idle && ModelState != Options::Unavailable && HasProject,
        [this](const QString &) { Effort->click(); });
    if (idle && HasProject && ModelState == Options::Loaded) {
      // Same choices as the menu. The empty wire value is explicit Auto,
      // not "Follow global" (which removes just the effort override).
      for (const auto &entry : ModelOptions["levels"].toArray()) {
        const auto level = entry.toString();
        QStringList tokens{level};
        if (level.isEmpty())
          tokens = {"auto", "default",
                    QCoreApplication::translate("ModelSettings", "Default")};
        rows.append({effortLabel(level),
                     level == currentEffort() ? "check" : "",
                     "IconEdit",
                     [this, level](const QString &) { pickEffort(level); },
                     "effort",
                     {},
                     {},
                     false,
                     true,
                     std::move(tokens)});
      }
      if (hasPinnedEffort())
        rows.append(
            {QCoreApplication::translate("SessionModelDialog", "Follow global"),
             {},
             "SecondaryText",
             [this](const QString &) { pickEffort({}); },
             "effort",
             {},
             {},
             false,
             true,
             {"global"}});
    }
    add(
        "history",
        QCoreApplication::translate("PromptHistory",
                                    "Search prompts in this chat"),
        {"start_previous", "RowIconTransform"}, "Ctrl+R", reading && idle,
        [this](const QString &arg) {
          History->browseQuestions(*Picker, arg, false);
        },
        true);
    rows.last().Alias = "prompts";
    const auto idleHint = writing && !idle && Ready && HasProject
                              ? tr("Available when this chat is idle")
                              : QString{};
    if (GoalControls) {
      add(
          "goal", QCoreApplication::translate("GoalEditor", "Persistent goal"),
          {"bookmark", "RowIconTransform"}, {},
          sessions || (writing && GoalStatus == "active"),
          [this](const QString &text) { showTask(true, text); },
          GoalStatus != "active");
      rows.last().DisabledReason = idleHint;
    }
    if (AdvisorControls) {
      add(
          "advisor",
          QCoreApplication::translate("ChatComposer",
                                      "Ask for a second opinion"),
          {"comment", "RowIconEdit"}, {}, sessions,
          [this](const QString &text) { showTask(false, text); }, true);
      rows.last().DisabledReason = idleHint;
    }
    add(
        "rewind",
        QCoreApplication::translate("ChatComposer", "Rewind to a question"),
        {"undo"}, {}, sessions && History->canBranch(Tool::Rewind),
        [this](const QString &arg) {
          History->browseThreads(*Picker, Tool::Rewind, arg);
        },
        true);
    auto &rewind = rows.last();
    rewind.Alias = "undo";
    if (!rewind.Enabled && writing && HasProject) {
      if (!Ready && Process.active())
        rewind.DisabledReason = tr("Loading saved conversation…");
      else if (History->supportsThreads())
        rewind.DisabledReason =
            idle ? QCoreApplication::translate("PromptHistory",
                                               "No previous prompts")
                 : idleHint;
    }
    const bool saved = Stashed.contains(ActiveChat);
    add("stash", draftLabel(consumesInput), {saved ? "undo" : "bookmark"},
        "Ctrl+S", writing && (saved || !consumesInput),
        [this](const QString &) { swapDraft(); });
    if (DraftControls) {
      const bool available = sessions && !Prompt->composing();
      add("savedraft",
          HasSavedDraft ? tr("Replace local draft…")
                        : tr("Save draft locally…"),
          {"save"}, {},
          available && !consumesInput &&
              !Prompt->toPlainText().trimmed().isEmpty(),
          [this](const QString &) { saveLocalDraft(); });
      if (HasSavedDraft) {
        add("loaddraft",
            consumesInput || (Prompt->document()->isEmpty() &&
                              Images->empty() && Quotes->quotes().isEmpty())
                ? tr("Load local draft")
                : tr("Append local draft"),
            {"file_load"}, {}, available, [this](const QString &) {
              requestChat("restoreChatDraft", {ActiveChat});
            });
        add("deletedraft", tr("Delete local draft…"),
            {"output_clear", "IconError"}, {}, available,
            [this](const QString &) {
              confirm(Decision::Remove, tr("Delete local draft?"),
                      tr("Only the saved copy for this chat will be deleted. "
                         "Your input will stay here."),
                      tr("Delete"),
                      [this] { requestChat("clearChatDraft", {ActiveChat}); });
            });
      }
    }
    add(
        "resume", tr("Search chats"), {"comment", "RowIconNavigation"},
        "Ctrl+K", sessions,
        [this](const QString &query) {
          requestChat("listChats", {}, [this, query](const QJsonArray &items) {
            if (Body->isVisible())
              browseChats(items, query);
          });
        },
        true);
    if (RelatedChats && MultipleChats && reading)
      add(
          "related",
          QCoreApplication::translate("ChatTranscript", "Related chats"),
          {"link", "RowIconNavigation"}, {}, sessions,
          [this](const QString &query) {
            requestChat("listRelatedChats", {},
                        [this, query](const QJsonArray &items) {
                          if (Body->isVisible())
                            browseRelated(items, query);
                        });
          },
          true);
    add("next",
        QCoreApplication::translate("ShortcutGuide", "Next conversation"),
        {"down"}, physical + "Tab", sessions && MultipleChats,
        [this](const QString &) { cycleChat(1); });
    add("previous",
        QCoreApplication::translate("ShortcutGuide", "Previous conversation"),
        {"up"}, physical + "Shift+Tab", sessions && MultipleChats,
        [this](const QString &) { cycleChat(-1); });
    add(
        "find", tr("Find in chat"), SearchIcon, "Ctrl+F", reading,
        [this](const QString &query) {
          showFind();
          if (!query.isEmpty())
            Find->setText(query);
        },
        true);
    add(
        "jump",
        QCoreApplication::translate("PromptHistory", "Jump to question"),
        JumpIcon, "Ctrl+Shift+O", reading,
        [this](const QString &arg) {
          History->browseQuestions(*Picker, arg, true);
        },
        true);
    add(
        "outline",
        QCoreApplication::translate("ChatTranscript", "Reply outline"),
        {"view_list"}, "Ctrl+Shift+J", reading,
        [this](const QString &query) {
          History->browseOutline(*Picker, query);
        },
        true);
    add(
        "fork",
        QCoreApplication::translate("ChatTranscript", "Fork into a new chat"),
        ForkIcon, {}, sessions && History->canBranch(Tool::Fork),
        [this](const QString &arg) {
          History->browseThreads(*Picker, Tool::Fork, arg);
        },
        true);
    add(
        "runs", ChatTranscript::tr("Tool execution records"), {"view_details"},
        {}, reading && History->hasRuns(),
        [this](const QString &arg) { History->browseRuns(*Picker, arg); },
        true);
    add("progress",
        QCoreApplication::translate("SidePanel", "Analysis progress"), {"sync"},
        {}, reading && History->hasRuns(),
        [this](const QString &) { History->showRun(); });
    add(
        "evidence", QCoreApplication::translate("SidePanel", "Evidence"),
        {"link"}, {}, reading,
        [this](const QString &arg) { History->browseEvidence(*Picker, arg); },
        true);
    if (History->canReturn())
      add("back",
          QCoreApplication::translate("ChatTranscript", "Back to reading"),
          {History->isRightToLeft() ? "forward" : "back"}, {}, reading,
          [this](const QString &) { History->returnToReading(); });
    add("bottom", ChatTranscript::tr("Jump to latest"), {"down"}, {}, reading,
        [this](const QString &) { History->scrollToTail(true); });
    add(
        "copy",
        QCoreApplication::translate("ChatComposer",
                                    "Copy reply or block · [N]"),
        {"copy"}, {}, reading,
        [this](const QString &arg) { History->copyReply(*Picker, arg); }, true);
    add("latest",
        QCoreApplication::translate("ChatComposer", "Copy latest reply"),
        {"copy"}, "Ctrl+Shift+C", reading,
        [this](const QString &) { History->copyReply(*Picker, {}, true); });
    if (UsageControls)
      add("usage", QCoreApplication::translate("ContextMeter", "Chat usage"),
          {"calculator"}, {}, reading && Ready && !UsageRequest,
          [this](const QString &) { showUsage(); });
    add(
        "export", tr("Export chat…"), {"file_produce"}, {}, reading,
        [this](const QString &name) { exportChat(name); }, true);
    add("context", tr("Attach current selection"), {"link"}, {},
        idle && HasProject,
        [this](const QString &) { IncludeContext->click(); });
    rows.last().Alias = "attach";
    add(
        "rename", tr("Rename chat"), RenameIcon, "Ctrl+Alt+R", sessions,
        [this](const QString &arg) {
          showCommand(Command::Rename);
          if (!arg.isEmpty())
            ChatName->setText(arg);
        },
        true);
    add("pin", Pinned ? tr("Unpin chat") : tr("Pin chat"), PinIcon,
        "Ctrl+Alt+P", sessions, [this](const QString &) {
          requestChat("pinChat", {ActiveChat, !Pinned});
        });
    add("larger", QCoreApplication::translate("ShortcutGuide", "Larger text"),
        {"font"}, "Ctrl++", true,
        [this](const QString &) { History->zoom(1); });
    add("smaller", QCoreApplication::translate("ShortcutGuide", "Smaller text"),
        {"font"}, "Ctrl+-", true,
        [this](const QString &) { History->zoom(-1); });
    add("resetzoom",
        QCoreApplication::translate("ShortcutGuide", "Reset text size"),
        {"zoom_reset"}, "Ctrl+0", true,
        [this](const QString &) { History->zoom(0); });
    add("prompt",
        QCoreApplication::translate("WorkspaceSettings", "System prompt"),
        PromptIcon, {}, sessions && PromptControls,
        [this](const QString &) { showPrompts(ActiveChat); });
    add("archive", tr("Archive chat"), ArchiveIcon, {},
        sessions && ArchiveControls, [this](const QString &) {
          requestChat("archiveChat", {ActiveChat, ActiveChat});
        });
    add("archived", tr("Archived chats"), ArchiveIcon, {},
        sessions && ArchiveControls,
        [this](const QString &) { requestChat("listArchivedChats"); });
    add("settings", tr("Global model settings…"), ModelIcon, "Ctrl+,", idle,
        [this](const QString &) { openGlobalSettings(); });
    rows.last().Alias = "config";
    add("help",
        QCoreApplication::translate("ShortcutGuide", "Keyboard shortcuts"),
        {"help"}, "Ctrl+/", writing,
        [this](const QString &) { showShortcuts(); });
    rows.last().Alias = "shortcuts";
    return rows;
  }

  void showShortcuts() {
    auto entries = chatCommands();
    entries.removeIf([](const auto &item) {
      return item.Shortcut.isEmpty() || item.Key == "help";
    });
    const auto add = [&](const QString &title, const QString &shortcut,
                         auto run, const QString &detail = {}) {
      entries.append({title,
                      "keyboard",
                      "SecondaryText",
                      std::move(run),
                      {},
                      shortcut,
                      detail});
    };
    add(QCoreApplication::translate("ChatComposer", "Search commands"),
        "Ctrl+Shift+P", [this](const QString &) { Picker->openCommands(); });
    if (Find->isVisible()) {
      add(QCoreApplication::translate("ChatFindBar", "Next match"), "Ctrl+G",
          [this](const QString &) { findMatch(1); });
      add(QCoreApplication::translate("ChatFindBar", "Previous match"),
          "Ctrl+Shift+G", [this](const QString &) { findMatch(-1); });
    }
    if (!History->empty()) {
      const auto detail = QCoreApplication::translate(
          "ShortcutGuide", "When the composer is empty");
      if (!Running && Queue->empty()) {
        add(
            QCoreApplication::translate("PromptHistory",
                                        "Search prompts in this chat"),
            "Up",
            [this](const QString &) {
              History->browseQuestions(*Picker, {}, false);
            },
            detail);
        add(
            QCoreApplication::translate("ChatComposer", "Restore last prompt"),
            "Ctrl+Up",
            [this](const QString &) {
              if (Prompt->document()->isEmpty())
                History->restoreLastQuestion();
              else
                History->browseQuestions(*Picker, {}, false);
            },
            detail);
      }
      const auto page = [&](const QString &title, Qt::Key key) {
        add(
            title, QKeySequence(key).toString(),
            [this, key](const QString &) { History->readPage(key, true); },
            detail);
      };
      page(
          QCoreApplication::translate("ShortcutGuide", "Scroll up half a page"),
          Qt::Key_PageUp);
      page(QCoreApplication::translate("ShortcutGuide",
                                       "Scroll down half a page"),
           Qt::Key_PageDown);
      page(QCoreApplication::translate("ShortcutGuide", "Start of chat"),
           Qt::Key_Home);
      page(QCoreApplication::translate("ShortcutGuide", "End of chat"),
           Qt::Key_End);
    }
    Picker->browse(
        std::move(entries),
        QCoreApplication::translate("ShortcutGuide", "Search actions or keys"));
  }

  QString draftLabel(bool consumesInput = false) const {
    if (!Stashed.contains(ActiveChat))
      return QCoreApplication::translate("ChatComposer", "Stash draft");
    if (consumesInput || (Prompt->document()->isEmpty() && Images->empty() &&
                          Quotes->quotes().isEmpty()))
      return QCoreApplication::translate("ChatComposer", "Restore draft");
    return QCoreApplication::translate("ChatComposer", "Swap drafts");
  }

  void swapDraft() {
    if (Prompt->composing() || Prompt->isReadOnly() || Editing != Edit::None)
      return;
    const auto current = draft();
    const auto saved = Stashed.take(ActiveChat);
    if (!current.empty())
      Stashed.insert(ActiveChat, current);
    if (!saved.empty()) {
      restoreDraft(saved);
    } else if (!current.empty()) {
      Quotes->setQuotes({});
      Images->setPictures({});
      Prompt->clear();
      Prompt->setFocus(Qt::ShortcutFocusReason);
    }
  }

  void saveLocalDraft() {
    if (Prompt->composing() || Prompt->isReadOnly() || Editing != Edit::None)
      return;
    const auto saved = draft();
    if (saved.Text.trimmed().isEmpty())
      return;
    confirm(Decision::SaveDraft,
            HasSavedDraft ? tr("Replace local draft?")
                          : tr("Save draft locally?"),
            tr("Save only the text and cursor for this chat on this device. "
               "Nothing will be sent."),
            HasSavedDraft ? tr("Replace") : tr("Save"),
            [this, saved, replace = HasSavedDraft] {
              requestChat("saveChatDraft",
                          {ActiveChat, saved.Text, saved.Position, replace});
            });
  }

  void receiveDraft(const QJsonObject &message) {
    if (PendingChat.isEmpty() || message["action"] != PendingChat ||
        message["session"] != ActiveChat)
      return;
    const auto action = std::exchange(PendingChat, {});
    HasSavedDraft = message["hasSavedDraft"].toBool();
    updateControls();
    setStatus({});
    if (action != "restoreChatDraft")
      return;
    const auto text = message["text"].toString();
    if (Prompt->document()->isEmpty() && Images->empty() &&
        Quotes->quotes().isEmpty()) {
      const int cursor = message["cursor"].toInt();
      restoreDraft({text, cursor, cursor, false, SelectedEffort, {}});
    } else {
      // One undo step; never replace an unrelated question or selection.
      messageCommand(Tool::Reuse, {}, text);
    }
  }

  void cycleChat(int step) {
    // Follow the visible history order (pinned first), not an id sort.
    // Ask for the current list instead of caching another copy of history.
    requestChat("listChats", {}, [this, step](const QJsonArray &items) {
      if (!Body->isVisible() || items.size() < 2)
        return;
      for (qsizetype i = 0; i < items.size(); ++i) {
        if (items.at(i).toObject()["id"] != ActiveChat)
          continue;
        const auto index = (i + step + items.size()) % items.size();
        requestChat("switchChat",
                    {ActiveChat, items.at(index).toObject()["id"]});
        return;
      }
    });
  }

  void browseRelated(const QJsonArray &items, const QString &query) {
    ChatPicker::Options rows;
    for (const auto &item : items) {
      const auto entry = item.toObject();
      const auto id = entry["id"].toString();
      const auto handle = entry["question"].toString();
      auto title = entry["title"].toString().simplified();
      if (title.isEmpty())
        title = tr("New chat %1").arg(entry["number"].toInt());
      auto detail = entry["detail"].toString();
      if (const auto count = entry["count"].toInt(); count > 1)
        detail += QStringLiteral("  +%1").arg(count - 1);
      rows.append({title,
                   "link",
                   "RowIconNavigation",
                   [this, id, handle, origin = ActiveChat](const QString &) {
                     if (ActiveChat != origin)
                       return;
                     requestChat(
                         "switchChat", {origin, id},
                         [this, id, handle](const QJsonArray &) {
                           // The restored draft changes the viewport height.
                           // Let it settle before positioning the matching
                           // turn.
                           QTimer::singleShot(0, this, [this, id, handle] {
                             if (ActiveChat == id && !handle.isEmpty())
                               History->jumpToQuestion(handle);
                           });
                         });
                   },
                   {},
                   {},
                   detail});
    }
    Picker->browse(
        std::move(rows),
        QCoreApplication::translate("ChatTranscript", "Related chats"), query,
        QCoreApplication::translate("ChatTranscript",
                                    "No other chats share these references"));
  }

  void browseChats(const QJsonArray &items, const QString &query,
                   bool archive = false) {
    if (!Panel->isVisible())
      return;
    ChatPicker::Options rows;
    for (const auto &item : items) {
      const auto entry = item.toObject();
      const auto id = entry["id"].toString();
      auto title = entry["title"].toString().simplified();
      if (title.isEmpty())
        title = tr("New chat %1").arg(entry["number"].toInt());
      const bool pinned = entry["pinned"].toBool();
      if (archive) {
        rows.append({title,
                     "undo",
                     "SecondaryText",
                     [this, id](const QString &) {
                       requestChat("restoreChat", {ActiveChat, id});
                     },
                     {},
                     {},
                     tr("Restore chat")});
        continue;
      }
      rows.append({title,
                   id == ActiveChat ? "check"
                   : pinned         ? "pin"
                                    : "comment",
                   id == ActiveChat ? "IconList"
                   : pinned         ? "IconNavigation"
                                    : "SecondaryText",
                   [this, id](const QString &) {
                     if (ActiveChat != id)
                       requestChat("switchChat", {ActiveChat, id});
                   }});
    }
    Picker->browse(std::move(rows),
                   archive ? tr("Archived chats") : tr("Search chats"), query);
  }

  // A workbench chat has no project export folder. Accept the filename
  // as a suggestion only; the user chooses the destination in this window.
  void saveMarkdown(const QString &suggestion) {
    auto *dialog = new QFileDialog(Panel, tr("Save as Markdown…"), "Chat.md",
                                   QStringLiteral("Markdown (*.md)"));
    dialog->setObjectName("NeverDHarnessSaveMarkdown");
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setDefaultSuffix("md");
    const auto name = QFileInfo(suggestion).fileName();
    if (!name.isEmpty() && name != "." && name != "..")
      dialog->selectFile(name);
    connect(
        dialog, &QFileDialog::fileSelected, this,
        [this, contents = History->markdown().toUtf8()](const QString &path) {
          QSaveFile file(path);
          if (!file.open(QIODevice::WriteOnly) ||
              file.write(contents) != contents.size() || !file.commit())
            setStatus(file.errorString());
        });
    showChatDialog(*dialog);
  }

  void exportChat(const QString &name) {
    if (!name.isEmpty())
      return saveMarkdown(name);
    ChatPicker::Options rows;
    rows.append({tr("Copy chat as Markdown"), "copy", "SecondaryText",
                 [this](const QString &) {
                   messageCommand(Tool::Copy, {}, History->markdown());
                 }});
    rows.append({tr("Save as Markdown…"), "file_produce", "SecondaryText",
                 [this](const QString &) { saveMarkdown({}); }});
    Picker->browse(std::move(rows), tr("Export chat…"));
  }

  void showUsage() {
    if (!Ready || !UsageControls || UsageRequest || !PendingChat.isEmpty())
      return;
    if (!invoke("chatUsage", {ActiveChat}))
      return disconnected(tr("Could not initialize NeverD Harness CLI."), true);
    UsageRequest = RequestId;
  }

  void showMore() {
    MoreMenu->clear();
    // clear() removes submenu actions, not the QMenus that own them.
    qDeleteAll(MoreMenu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly));
    const auto entries = chatCommands();
    const Colors color(Appearance);
    const auto ink = color("SecondaryText");
    const auto action = [&](const char *key, QMenu *parent = nullptr) {
      for (const auto &entry : entries) {
        if (entry.Key != key)
          continue;
        QString text = entry.Title;
        if (!entry.Shortcut.isEmpty())
          text +=
              "\t" +
              QKeySequence(entry.Shortcut).toString(QKeySequence::NativeText);
        auto *item =
            (parent ? parent : MoreMenu)
                ->addAction(chatIcon(entry.Icon, color(entry.Ink)), text, this,
                            [choose = entry.Choose] { choose({}); });
        item->setObjectName("NeverDHarnessAction:" + entry.Key);
        item->setEnabled(entry.Enabled);
        break;
      }
    };
    if (!History->empty()) {
      action("find");
      auto *navigate =
          MoreMenu->addMenu(JumpIcon.icon(color), tr("Navigate chat"));
      action("jump", navigate);
      action("outline", navigate);
      action("evidence", navigate);
      action("related", navigate);
      if (History->hasRuns())
        action("runs", navigate);
      if (History->canReturn())
        action("back", navigate);
      action("bottom", navigate);
      if (Running && History->hasRuns())
        action("progress");
      if (History->canBranch(Tool::Fork) || History->canBranch(Tool::Rewind)) {
        auto *branch =
            MoreMenu->addMenu(ForkIcon.icon(color), tr("New chat from…"));
        action("fork", branch);
        action("rewind", branch);
      }
      if (UsageControls)
        action("usage");
      action("export");
    }
    const bool showDraft =
        Editing == Edit::None &&
        (!Prompt->document()->isEmpty() || !Images->empty() ||
         !Quotes->quotes().isEmpty() || Stashed.contains(ActiveChat));
    const bool local =
        DraftControls && Editing == Edit::None && (showDraft || HasSavedDraft);
    if (local) {
      auto *drafts = MoreMenu->addMenu(chatIcon("save", ink), tr("Drafts"));
      if (showDraft) {
        action("stash", drafts);
        drafts->addSeparator();
      }
      action("savedraft", drafts);
      if (HasSavedDraft) {
        action("loaddraft", drafts);
        action("deletedraft", drafts);
      }
    } else if (showDraft) {
      action("stash");
    }
    if (!History->empty() || showDraft || local)
      MoreMenu->addSeparator();
    auto *sizes = MoreMenu->addMenu(chatIcon("font", ink), tr("Text size"));
    action("larger", sizes);
    action("smaller", sizes);
    action("resetzoom", sizes);
    if (QueueControls) {
      auto *enter = MoreMenu->addMenu(
          chatIcon("keyboard", ink),
          QCoreApplication::translate("WorkspaceSettings",
                                      "Enter while a task is running"));
      enter->setObjectName("NeverDHarnessEnterMenu");
      const auto choice = [this, enter](const QString &mode,
                                        const QString &title) {
        auto *item = enter->addAction(title, this, [this, mode] {
          QSettings().setValue(FollowUpKey, mode);
          SteerOnEnter = mode == "steer";
          updateControls();
        });
        item->setObjectName("NeverDHarnessEnter:" + mode);
        item->setCheckable(true);
        item->setChecked(SteerOnEnter == (mode == "steer"));
      };
      choice("queue", QCoreApplication::translate("Conversation",
                                                  "Queue for the next round"));
      choice("steer", QCoreApplication::translate("Conversation",
                                                  "Add to the current task"));
    }
    action("help");
    if (PromptControls)
      action("prompt");
    action("settings");
    MoreMenu->addSeparator();
    const bool detached = Panel->isWindow();
    auto *toggle = MoreMenu->addAction(
        chatIcon(detached ? "dock_back" : "float", color(JumpIcon.Ink)),
        detached ? tr("Return chat to the workbench")
                 : tr("Open chat in a separate window"),
        this, [this] {
          if (Panel->isWindow())
            dockPanel();
          else
            floatPanel(QRect(Panel->mapToGlobal(QPoint{}), Panel->size()));
        });
    toggle->setObjectName("NeverDHarnessFloat");
    auto *reset = MoreMenu->addAction(chatIcon("zoom_reset", ink),
                                      tr("Reset chat position"), this,
                                      &FloatingChat::resetChatPlace);
    reset->setObjectName("NeverDHarnessResetPosition");
    const int x = MoreButton->layoutDirection() == Qt::RightToLeft
                      ? 0
                      : MoreButton->width() - MoreMenu->sizeHint().width();
    MoreMenu->popup(
        MoreButton->mapToGlobal(QPoint(x, MoreButton->height() + 4)));
  }

  void showChats(const QJsonArray &items, bool pinned) {
    if (!Panel->isVisible())
      return;
    ChatMenu->clear();
    const Colors color(Appearance);
    const auto ink = color("SecondaryText");
    const int nameWidth = std::clamp(Panel->width() - 100, 180, 360);
    const auto metrics = ChatMenu->fontMetrics();
    bool section = false;
    QJsonArray ids;
    for (const auto &value : items) {
      const auto entry = value.toObject();
      const auto id = entry["id"].toString();
      auto name = entry["title"].toString().simplified();
      if (name.isEmpty())
        name = tr("New chat %1").arg(entry["number"].toInt());
      if (entry["pinned"].toBool() != section) {
        section = !section;
        ChatMenu->addSection(section ? tr("Pinned") : tr("Recent chats"));
      }
      const auto label = metrics.elidedText(name, Qt::ElideRight, nameWidth);
      auto *choice = ChatMenu->addAction(QString(label).replace("&", "&&"));
      choice->setObjectName("NeverDHarnessSession:" + id);
      choice->setData(id);
      choice->setProperty("chatName", name);
      choice->setProperty("pinned", entry["pinned"].toBool());
      ids.append(id);
      choice->setCheckable(true);
      choice->setChecked(id == ActiveChat);
      connect(choice, &QAction::triggered, this, [this, id] {
        if (id != ActiveChat)
          requestChat("switchChat", {ActiveChat, id});
      });
    }
    if (!items.isEmpty()) {
      ChatMenu->addSeparator();
      auto *rename =
          ChatMenu->addAction(RenameIcon.icon(color), tr("Rename chat"));
      rename->setObjectName("NeverDHarnessRenameChat");
      connect(rename, &QAction::triggered, this,
              [this] { showCommand(Command::Rename); });
      auto *pin = ChatMenu->addAction(
          PinIcon.icon(color), pinned ? tr("Unpin chat") : tr("Pin chat"));
      pin->setObjectName("NeverDHarnessPinChat");
      connect(pin, &QAction::triggered, this, [this, pinned] {
        requestChat("pinChat", {ActiveChat, !pinned});
      });
    }
    if (!History->empty()) {
      ChatMenu->addSeparator();
      auto *search = ChatMenu->addAction(
          SearchIcon.icon(color), tr("Find in chat") + "\t" +
                                      QKeySequence(QKeySequence::Find)
                                          .toString(QKeySequence::NativeText));
      search->setObjectName("NeverDHarnessFindChat");
      connect(search, &QAction::triggered, this, [this] { showFind(); });
      auto *copy = ChatMenu->addAction(chatIcon("copy", ink),
                                       tr("Copy chat as Markdown"));
      copy->setObjectName("NeverDHarnessCopyChat");
      connect(copy, &QAction::triggered, this, [this] {
        QGuiApplication::clipboard()->setText(History->markdown());
      });
    }
    if (ArchiveControls) {
      ChatMenu->addSeparator();
      auto *archived = ChatMenu->addAction(
          ArchiveIcon.icon(color), tr("Archived chats"), this,
          [this] { requestChat("listArchivedChats"); });
      archived->setObjectName("NeverDHarnessArchivedChats");
    }
    if (HistoryControls && !ids.isEmpty()) {
      ChatMenu->addSeparator();
      auto *clear =
          ChatMenu->addAction(chatIcon("output_clear", color("IconError")),
                              tr("Clear chat history…"), this,
                              [this, ids] { confirmRemoval(ids); });
      clear->setObjectName("NeverDHarnessClearChats");
    }
    if (ChatMenu->isEmpty())
      return;
    const int x = ChatsButton->layoutDirection() == Qt::RightToLeft
                      ? 0
                      : ChatsButton->width() - ChatMenu->sizeHint().width();
    ChatMenu->popup(
        ChatsButton->mapToGlobal(QPoint(x, ChatsButton->height() + 4)));
  }

  void updateGoalButton() {
    GoalButton->setVisible(!GoalStatus.isEmpty() && GoalStatus != "none");
    if (GoalButton->isHidden())
      return;
    const auto title = QCoreApplication::translate("GoalStrip", "Goal");
    const auto label =
        GoalStatus == "active" ? title
        : GoalStatus == "completed"
            ? QCoreApplication::translate("GoalStrip", "Completed")
        : GoalStatus == "paused"
            ? QCoreApplication::translate("GoalStrip", "Paused")
            : QCoreApplication::translate("GoalStrip", "Needs attention");
    GoalButton->setText(label + " · " + GoalRounds);
    GoalButton->setIcon(
        chatIcon("bookmark", Colors(Appearance)("RowIconTransform")));
    hint(GoalButton,
         QCoreApplication::translate("GoalEditor", "Persistent goal") + " · " +
             GoalButton->text());
  }

  void receiveGoalStatus(const QJsonObject &message) {
    const auto status = message["goalStatus"].toString();
    if (status.isEmpty() && GoalStatus.isEmpty())
      return;
    const auto rounds = QStringLiteral("%1/%2")
                            .arg(message["goalRounds"].toInt())
                            .arg(message["goalLimit"].toInt());
    if (status == GoalStatus && rounds == GoalRounds)
      return;
    GoalStatus = status;
    GoalRounds = rounds;
    updateGoalButton();
  }

  // Only the CLI may open a goal, resolve a configured advisor or start a
  // request. The two sheets live alongside the chat, never in its draft.
  void requestTask(const QString &action, const QJsonArray &args) {
    if (!invoke(action, args))
      return disconnected(tr("Could not initialize NeverD Harness CLI."), true);
    TaskAction = action;
    TaskRequest = RequestId;
    updateControls();
  }

  void showTask(bool goal, const QString &text) {
    TaskPrefill = text;
    requestTask(goal ? "chatGoal" : "chatAdvisor", {ActiveChat});
  }

  void closeTask() {
    // A goal write needs its receipt. An independent opinion, including
    // one still waiting for preparation, can always be cancelled.
    if (TaskAction == "askAdvisor" || Pending.value("task") == "askAdvisor") {
      Pending = {};
      TaskRequest = 0;
      TaskAction.clear();
      setStatus({});
    }
    if (TaskRequest || !Pending.isEmpty())
      return;
    if (!AdvisorRequest.isEmpty())
      invoke("cancelAdvisor", {std::exchange(AdvisorRequest, {})});
    Task->hide();
    Body->show();
    updateControls();
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  void applyTask(const QString &action, const QJsonObject &values) {
    if (action == "pauseGoal")
      return requestTask(action, {ActiveChat, values});
    if (AwaitingSettings)
      settingsReturned();
    // Reuse the same live binding and preparation as a resend. Do not
    // capture the selection, unsent images or text for either operation.
    Pending = {{"context", Binding}, {"task", action}, {"values", values}};
    updateControls();
    preparePending();
  }

  void receiveTask(const QJsonObject &message) {
    const auto action = std::exchange(TaskAction, {});
    TaskRequest = 0;
    const auto result = message["result"].toObject();
    const auto error = message["error"].toString(result["error"].toString());
    if (action == "chatGoal" || action == "chatAdvisor") {
      const auto prefill = std::exchange(TaskPrefill, {});
      auto form = result["form"].toObject();
      if (!error.isEmpty()) {
        if (!prefill.isEmpty() && Prompt->document()->isEmpty())
          Prompt->setPlainText((action == "chatGoal" ? "/goal " : "/advisor ") +
                               prefill);
        setStatus(error);
      } else if (Panel->isVisible()) {
        if (action == "chatAdvisor") {
          QJsonArray models = SessionModel["models"].toArray();
          for (const auto &name :
               {form.value("advisorModel"), ModelOptions.value("model"),
                form.value("model")})
            if (!name.toString().isEmpty() && !models.contains(name))
              models.append(name);
          form["models"] = models;
        }
        Body->hide();
        Task->open(action == "chatGoal", prefill, form,
                   action == "chatAdvisor" ? History->latestReply()
                                           : QString{});
      }
    } else if (!error.isEmpty()) {
      AdvisorRequest.clear();
      Task->showAnswer({}, error);
    } else if (action != "askAdvisor") {
      closeTask();
      History->scrollToTail();
    }
    updateControls();
  }

  void closePreferences() {
    if (!PendingChat.isEmpty())
      return;
    Preferences->hide();
    Body->show();
    updateTitle();
    updateControls();
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  void receivePrompts(const QJsonObject &message) {
    if (PendingChat.isEmpty() || PendingChat != message["action"].toString() ||
        message["session"] != ActiveChat ||
        message["target"].toString(ActiveChat) != PromptTarget)
      return;
    const auto action = std::exchange(PendingChat, {});
    if (action == "setChatPrompts") {
      closePreferences();
    } else if (Panel->isVisible()) {
      Body->hide();
      Preferences->open(message["layers"].toObject(), PromptTitle);
      updateTitle();
    }
    updateControls();
  }

  void receiveChats(const QJsonObject &message) {
    if (message["action"] != PendingChat || PendingChat.isEmpty())
      return;
    const auto action = std::exchange(PendingChat, {});
    const auto next = message["active"].toString();
    const auto applied = std::exchange(ChatApplied, {});
    if (action == "listRelatedChats") {
      // This is a subset, not the chat index: don't replace the title,
      // pin state, or draft with fields from the first related chat.
      updateControls();
      if (applied && next == ActiveChat)
        applied(message["items"].toArray());
      return;
    }
    if (action == "listArchivedChats") {
      updateControls();
      if (Panel->isVisible())
        browseChats(message["items"].toArray(), {}, true);
      return;
    }
    HasSavedDraft = message["hasSavedDraft"].toBool();
    if (next != ActiveChat || action == "editAndResend" ||
        action == "selectReplyVersion") {
      // A different continuation can remove the evidence being previewed,
      // even though the workbench session and the file stayed the same.
      closePassage();
      closeEvidence();
      History->clearPassage();
      UsageRequest = 0;
    }
    if (next != ActiveChat) {
      Meter->reset();
      Drafts.insert(ActiveChat, draft());
      ActiveChat = next;
      receiveGoalStatus(message);
      if (!CommandBar->isHidden())
        closeCommand();
      restoreDraft(Drafts.take(ActiveChat));
      History->scrollToTail();
    } else if (action == "editMessage" || action == "editAndResend") {
      endEdit();
      // Only a confirmed resend makes the edited turn the new end. Keep
      // the reading position on Save or when browsing an older version.
      if (action == "editAndResend")
        History->scrollToTail();
    } else if (action == "renameChat") {
      closeCommand();
    }
    const auto items = message["items"].toArray();
    MultipleChats = items.size() > 1;
    bool pinned = false;
    ActiveTitle.clear();
    for (const auto &value : items) {
      const auto entry = value.toObject();
      if (entry["id"] == ActiveChat) {
        ActiveTitle = entry["title"].toString().simplified();
        ActiveNumber = entry["number"].toInt();
        pinned = entry["pinned"].toBool();
        break;
      }
    }
    if (message.contains("options"))
      receiveOptions(message);
    updateTitle();
    updateControls();
    Pinned = pinned;
    if (action != "listChats")
      setStatus({});
    if (applied)
      applied(items);
    else if (action == "listChats" && Body->isVisible())
      showChats(items, pinned);
  }

  void updateSuggestions() {
    const QString suggestions[SuggestionCount] = {
        Document ? tr("Explain this code in context")
                 : tr("Explain what this function does"),
        Document ? tr("What inputs and outputs can you verify?")
                 : tr("Who calls this function, and with what arguments?"),
        Document ? tr("Show the relevant lines and explain the control flow")
                 : tr("Suggest names and types for its variables")};
    for (int index = 0; index < SuggestionCount; ++index) {
      Suggestions[index]->setDocument(Document);
      Suggestions[index]->setText(suggestions[index]);
      Suggestions[index]->setToolTip(suggestions[index]);
    }
  }

  void updateContext(const QJsonObject &context) {
    const bool wasLoaded = HasProject;
    HasProject = context.value("loaded").toBool();
    if (!EvidenceRevision.isEmpty() && !currentEvidence(context))
      staleEvidence();
    const auto function = context.value("function_address").toString();
    const auto address = context.value("address").toString();
    const bool document = HasProject && context.contains("document");
    if (document != Document) {
      Document = document;
      updatePromptHint();
      updateSuggestions();
    }
    QString caption, subject;
    if (Document) {
      const auto position = context["document_selection"].toObject();
      subject = QFileInfo(context["input_path"].toString()).fileName();
      const auto member = position["component_name"].toString();
      caption = member.isEmpty() ? subject : member;
      const auto name = position["name"].toString();
      if (!name.isEmpty() && name != caption)
        caption += QStringLiteral(" · ") + name;
      if (position.contains("offset")) {
        const auto row = position["original_line"].toInteger(
            position["offset"].toInteger() + 1);
        caption +=
            QStringLiteral(" · ") +
            ChatEvidence::documentRow(position["view"] == "instructions", row);
      }
      if (position.contains("pc"))
        caption += QStringLiteral(" · PC %1").arg(position["pc"].toInteger());
    } else {
      subject = !function.isEmpty() ? function : address;
      caption = !function.isEmpty()  ? tr("Current function · %1").arg(function)
                : !address.isEmpty() ? tr("Current address · %1").arg(address)
                                     : tr("Current workbench project");
    }
    IncludeContext->setText(caption);
    IncludeContext->setAccessibleDescription(caption);
    IncludeContext->setToolTip(
        Document ? Qt::convertFromPlainText(IncludeContext->accessibleName() +
                                            u'\n' + caption)
                 : IncludeContext->accessibleName());
    Ball->setSubject(HasProject ? subject : QString());
    updateControls();
    if (wasLoaded != HasProject)
      fitWelcome();
    if (!wasLoaded && HasProject && Panel->isVisible())
      openConversation(context);
    maybeTeach();
  }

  void fitWelcome() {
    // Keep the shortcuts within reach as the window narrows or the
    // editor grows. Collapse the illustration before the introduction.
    const int measure =
        WelcomeText->fontMetrics().averageCharWidth() * WelcomeMeasure;
    const auto *layout = WelcomeContent->layout();
    const auto margins = layout->contentsMargins();
    const int width =
        std::max(1, Welcome->width() - margins.left() - margins.right());
    const int side = std::max(0, (width - measure) / 2);
    WelcomeText->setContentsMargins(side, 0, side, 0);
    const int gap = layout->spacing();
    int room = Welcome->height() - margins.top() - margins.bottom();
    if (HasProject) {
      room -= (SuggestionCount - 1) * gap;
      for (auto *suggestion : Suggestions)
        room -= suggestion->sizeHint().height();
    }
    room -= WelcomeTitle->heightForWidth(width) + gap;
    WelcomeTitle->setVisible(room >= 0);
    room -= WelcomeText->heightForWidth(width) + gap;
    WelcomeText->setVisible(room >= 0);
    WelcomeMark->setVisible(room >= WelcomeMarkSize + gap);
  }

  void showConversation(bool hasMessages) {
    if (!hasMessages)
      closeEvidence();
    Welcome->setVisible(!hasMessages);
    History->setVisible(hasMessages);
  }

  QString currentEffort() const {
    return SelectedEffort.value_or(ModelOptions.value("effort").toString());
  }

  void updateModelLabels() {
    const auto model = ModelOptions.value("model").toString();
    SettingsButton->setText(model.isEmpty() ? tr("Model settings…") : model);
    SettingsButton->setDropdown(SessionModelControls && HasProject &&
                                !model.isEmpty());
    const auto hint = model.isEmpty() ? tr("Model settings…")
                                      : tr("Model settings… · %1").arg(model);
    SettingsButton->setAccessibleName(hint);
    SettingsButton->setToolTip(
        Qt::mightBeRichText(hint) ? Qt::convertFromPlainText(hint) : hint);
    const bool known = ModelState == Options::Loaded;
    Effort->setText(known ? tr("Effort: %1").arg(effortLabel(currentEffort()))
                          : tr("Reasoning effort"));
    Effort->setCompactText(known ? effortLabel(currentEffort()) : QString{});
    Effort->setAccessibleName(tr("Reasoning effort"));
    Effort->setToolTip(known ? Effort->text() : Effort->accessibleName());
    Effort->setAccessibleDescription(Effort->toolTip());
    Effort->setVisible(ModelState != Options::Unavailable && HasProject &&
                       (!known || !model.isEmpty()));
  }

  void requestOptions() {
    if (ModelState == Options::Unavailable || ModelState == Options::Loading ||
        Running)
      return;
    if (invoke("modelOptions"))
      ModelState = Options::Loading;
    else
      disconnected(tr("Could not initialize NeverD Harness CLI."), true);
  }

  void settingsReturned() {
    AwaitingSettings = false;
    RefreshModel = AnalysisReady && ModelState != Options::Unavailable;
    requestOptions();
  }

  void openGlobalSettings() {
    const auto program = harness::findHarnessGuiExecutable();
    if (program.isEmpty() ||
        !QProcess::startDetached(program, {"--show-settings"})) {
      setStatus(tr("The standalone NeverD Harness is not available."));
      return;
    }
    AwaitingSettings = true;
  }

  void setChatModel(const QString &id) {
    auto overrides = SessionModel["overrides"].toObject();
    if (id.isEmpty())
      overrides.remove("model");
    else
      overrides["model"] = id;
    requestChat("setSessionModel", {ActiveChat, overrides});
  }

  void showModelMenu() {
    const auto current = ModelOptions["model"].toString();
    if (current.isEmpty()) {
      openGlobalSettings();
      return;
    }
    ModelMenu->clear();
    const bool inherited =
        !SessionModel["overrides"].toObject().contains("model");
    const auto label = [&](const QString &text) {
      return ModelMenu->fontMetrics()
          .elidedText(text, Qt::ElideMiddle, 340)
          .replace("&", "&&");
    };
    auto *follow = ModelMenu->addAction(
        label(tr("Follow global · %1")
                  .arg(SessionModel["globalModel"].toString())),
        this, [this] { setChatModel({}); });
    follow->setObjectName("NeverDHarnessFollowModel");
    follow->setCheckable(true);
    follow->setChecked(inherited);
    for (const auto &entry : SessionModel["models"].toArray()) {
      const auto id = entry.toString();
      auto *pick = ModelMenu->addAction(label(id), this,
                                        [this, id] { setChatModel(id); });
      pick->setCheckable(true);
      pick->setChecked(!inherited && current == id);
    }
    const Colors color(Appearance);
    auto *choose = ModelMenu->addAction(
        RenameIcon.icon(color), tr("Set model for this chat…"), this,
        [this] { showCommand(Command::Model); });
    choose->setObjectName("NeverDHarnessSetChatModel");
    ModelMenu->addSeparator();
    ModelMenu->addAction(ModelIcon.icon(color), tr("Global model settings…"),
                         this, &FloatingChat::openGlobalSettings);
    const auto box = ModelMenu->sizeHint();
    const int x = SettingsButton->layoutDirection() == Qt::RightToLeft
                      ? SettingsButton->width() - box.width()
                      : 0;
    ModelMenu->popup(SettingsButton->mapToGlobal(QPoint(x, -box.height() - 4)));
  }

  bool hasPinnedEffort() const {
    return SessionModelControls &&
           SessionModel["overrides"].toObject().contains("effort");
  }

  void pickEffort(const QVariant &level) {
    if (SessionModelControls) {
      auto overrides = SessionModel["overrides"].toObject();
      if (level.isValid())
        overrides["effort"] = level.toString();
      else
        overrides.remove("effort");
      requestChat("setSessionModel", {ActiveChat, overrides});
    } else {
      SelectedEffort = level.toString();
      updateModelLabels();
    }
    Prompt->setFocus(Qt::OtherFocusReason);
  }

  // Advertise the effective inherited level for this ID, not a global
  // value that the runtime would have to replace with Auto.
  QString inheritedEffort(const QJsonArray &levels) const {
    const auto level = SessionModel["globalEffort"].toString();
    return levels.contains(level) ? level : QString{};
  }

  void updateModelEffort() {
    if (!ChatModelList)
      return;
    const auto pick = ModelId->effort();
    const auto label = effortLabel(
        pick.isValid() ? pick.toString() : inheritedEffort(ModelId->levels()));
    ModelEffort->setCompactText(label);
    ModelEffort->setText(tr("Effort: %1").arg(label));
    const auto description =
        pick.isValid() ? label : tr("Follow global · %1").arg(label);
    hint(ModelEffort, tr("Reasoning effort") + " · " + description);
  }

  void showEffortMenu(bool draft = false) {
    auto *anchor = draft ? ModelEffort : Effort;
    if (!anchor->isVisible() || !anchor->isEnabled())
      return;
    auto *menu = draft ? ModelEffortMenu : EffortMenu;
    const auto levels =
        draft ? ModelId->levels() : ModelOptions["levels"].toArray();
    const QVariant current =
        draft ? ModelId->effort() : QVariant(currentEffort());
    menu->clear();
    for (const auto &entry : levels) {
      const auto level = entry.toString();
      auto *choice = menu->addAction(effortLabel(level));
      choice->setData(level);
      choice->setCheckable(true);
      choice->setChecked(current.isValid() && level == current.toString());
    }
    if (draft || hasPinnedEffort()) {
      menu->addSeparator();
      auto *follow = menu->addAction(
          tr("Follow global · %1").arg(effortLabel(inheritedEffort(levels))));
      if (draft) {
        follow->setCheckable(true);
        follow->setChecked(!current.isValid());
      } else
        follow->setObjectName("NeverDHarnessFollowEffort");
    }
    if (menu->isEmpty())
      return;
    menu->setMinimumWidth(
        std::max(anchor->width(),
                 menu->fontMetrics().horizontalAdvance(tr("Reasoning effort")) +
                     2 * menu->style()->pixelMetric(QStyle::PM_SmallIconSize)));
    const auto box = menu->sizeHint();
    const int x = anchor->isRightToLeft() ? anchor->width() - box.width() : 0;
    const int y = draft ? anchor->height() + 4 : -box.height() - 4;
    menu->popup(anchor->mapToGlobal(QPoint(x, y)));
  }

  void receiveOptions(const QJsonObject &message) {
    const auto next = message.value("options").toObject();
    const bool saved = message["action"] == "setSessionModel";
    if (saved) {
      PendingChat.clear();
      if (ModelId->isVisible())
        closeCommand();
      setStatus({});
      Meter->hide();
    }
    SessionModel = message["sessionModel"].toObject();
    if (AnalysisReady && message["refreshModel"].toBool())
      RefreshModel = true;
    if (!saved && message.value("type") == "model_options" &&
        ModelOptions != next) {
      // Do not lose a conversation-only pick if the dialog was canceled.
      SelectedEffort.reset();
      Meter->hide();
      RefreshModel = AnalysisReady;
    }
    ModelOptions = next;
    ModelState = Options::Loaded;
    updateModelLabels();
    Picker->refreshCommands();
    updateControls();
    if (std::exchange(OpenModel, false) && SettingsButton->isVisible())
      showModelMenu();
    if (std::exchange(OpenEffort, false))
      showEffortMenu();
  }

  void updateControls() {
    if (!Panel)
      return;
    const bool editing = Editing != Edit::None;
    const bool renaming = !CommandBar->isHidden() && Search->isHidden();
    const bool pending = !PendingChat.isEmpty() || QueueRequest ||
                         !Pending.isEmpty() || TaskRequest;
    const bool body = Preferences->isHidden() && Task->isHidden();
    const bool idle =
        body && !Running && !pending && !editing && !renaming && Queue->empty();
    MoreButton->setEnabled(body && !pending);
    GoalButton->setEnabled(body && !pending && !editing && !renaming &&
                           (idle || GoalStatus == "active"));
    CommandsButton->setEnabled(!editing && !renaming && !pending);
    if (!CommandsButton->isEnabled() && !Picker->suggesting())
      Picker->dismiss(false);
    for (auto *suggestion : Suggestions) {
      suggestion->setVisible(HasProject);
      suggestion->setEnabled(HasProject && idle);
    }
    for (auto *command : {NewButton, ChatsButton}) {
      command->setVisible(!Ready || ChatControls);
      command->setEnabled(idle && ChatControls && Ready && HasProject);
    }
    ChatName->setReadOnly(pending);
    ModelId->setReadOnly(pending);
    ModelEffort->setEnabled(!pending && !ModelId->text().trimmed().isEmpty());
    ApplyName->setEnabled(!pending &&
                          !(ModelId->isHidden() ? ChatName : ModelId)
                               ->text()
                               .trimmed()
                               .isEmpty());
    History->setCommandState(idle,
                             Editing == Edit::Resend ? EditingKey : QString{});
    const bool canQuote = body && !pending && !editing && !renaming;
    History->setQuoteEnabled(canQuote);
    Passage->setQuoteEnabled(canQuote);
    Prompt->setReadOnly(pending);
    const bool supportsImages = HasProject && Ready && ImageInputs && !editing;
    AddImages->setVisible(supportsImages);
    Prompt->ImagesEnabled = supportsImages && !pending && !renaming;
    AddImages->setEnabled(Prompt->ImagesEnabled);
    Images->setEnabled(!pending && !renaming);
    Quotes->setEnabled(!pending && !renaming);
    IncludeContext->setVisible(!editing && HasProject);
    NoBinary->setVisible(!editing && !HasProject);
    EditingLabel->setVisible(editing);
    SaveEdit->setVisible(Editing == Edit::Resend);
    CancelEdit->setVisible(editing);
    CancelEdit->setEnabled(!pending);
    const bool saved = !editing && Stashed.contains(ActiveChat);
    const bool local = !saved && !editing && DraftControls && HasSavedDraft &&
                       Prompt->document()->isEmpty() && Images->empty() &&
                       Quotes->quotes().isEmpty();
    if (saved || local) {
      RestoreDraft->setEnabled(saved ? !pending && !renaming : idle);
      const auto label = local ? tr("Load local draft") : draftLabel();
      RestoreDraft->setText(label);
      RestoreDraft->setAccessibleName(label);
      RestoreDraft->setToolTip(
          local ? label
                : label + "  " +
                      QKeySequence(QKeySequence::Save)
                          .toString(QKeySequence::NativeText));
    }
    RestoreDraft->setVisible(saved || local);
    if (Transfer)
      Transfer->setVisible(!editing && HasProject && !Document);
    SettingsButton->setEnabled(idle);
    Effort->setEnabled(idle);
    if (!idle && EffortMenu->isVisible())
      EffortMenu->close();
    const auto text = Prompt->toPlainText().trimmed();
    const bool stop = Running && !editing;
    const bool saving = editing && Editing != Edit::Resend;
    const bool hasInput = Images->empty() ? !text.isEmpty() : supportsImages;
    const bool followUp = canFollowUp();
    Queue->display(
        Running && followUp,
        followUp && !editing && hasInput && !ChatPicker::isCommand(text),
        !pending && !editing && !renaming, Images->empty(), SteerOnEnter);
    Prompt->setToolTip(saving ? tr("Enter to save · Esc to cancel")
                       : followUp && !Queue->enterSteers()
                           ? tr("%1 to queue · Shift+Enter for a new line")
                                 .arg(QKeySequence("Return").toString(
                                     QKeySequence::NativeText))
                           : tr("Enter to send · Shift+Enter for a new line"));
    Send->setAction(stop, saving);
    Send->setText(stop ? tr("Stop")
                  : Editing == Edit::Resend
                      ? ChatTranscript::tr("Send from here")
                  : saving ? tr("Save")
                           : tr("Send"));
    Send->setToolTip(stop ? tr("Stop the current response")
                          : Prompt->toolTip());
    const bool available = editing
                               ? ChatControls && Ready && !EditingKey.isEmpty()
                               : Queue->empty();
    Send->setEnabled(stop ||
                     (!pending && !renaming && HasProject && available &&
                      hasInput && !Picker->blocksSubmission()));
    SaveEdit->setEnabled(Editing == Edit::Resend && Send->isEnabled());
    Ball->setBusy(Running);
  }

  void fitStatus() {
    const auto full = Status->accessibleName();
    const auto label = Status->wordWrap()
                           ? full
                           : Status->fontMetrics().elidedText(
                                 full.simplified(), Qt::ElideMiddle,
                                 Status->contentsRect().width());
    Status->setText(label);
    Status->setToolTip(label == full ? QString{}
                                     : Qt::convertFromPlainText(full));
  }
  void setStatus(const QString &text) {
    if (!Panel)
      return;
    // Live activity gets one line. Keep full diagnostics after the turn.
    Status->setAccessibleName(text);
    Status->setWordWrap(!Running);
    fitStatus();
    Status->setVisible(!text.isEmpty());
  }

  bool invoke(const QString &method, const QJsonArray &args = {}) {
    return Process.send(harness::wire::invoke(++RequestId, method, args));
  }

  QJsonObject questionContext() const {
    auto context = Host.captureContext();
    if (!IncludeContext->isChecked()) {
      context.remove("address");
      context.remove("function_address");
      context.remove("document_selection");
      context.remove("selection_text");
    }
    return context;
  }

  bool canFollowUp() const {
    return QueueControls && HasProject && AnalysisReady && Pending.isEmpty() &&
           (Running || Queue->paused());
  }

  bool sendPictures(const ChatPictures &pictures, const QString &mode,
                    const QString &text, const QJsonObject &context,
                    const std::optional<QString> &effort = {}) {
    if (!ImageInputs)
      return false;
    const auto batch = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (qsizetype i = 0; i < pictures.size(); ++i) {
      const auto &picture = pictures.at(i);
      if (!invoke("stageImage", {ActiveChat, batch, i, picture.Title,
                                 QString::fromLatin1(picture.Png.toBase64())}))
        return false;
    }
    return invoke("sendImages",
                  {ActiveChat, batch, pictures.size(), mode, text, context,
                   effort ? QJsonValue(*effort) : QJsonValue{}});
  }

  void followUp(const QString &mode) {
    const auto text = Prompt->toPlainText().trimmed();
    if (!canFollowUp() || QueueRequest || Prompt->isReadOnly() ||
        Prompt->composing() || Editing != Edit::None ||
        (text.isEmpty() && Images->empty()) ||
        (!Images->empty() && mode != "queue") || ChatPicker::isCommand(text) ||
        (mode == "steer" && !Running))
      return;
    auto context = questionContext();
    if (!Quotes->quotes().isEmpty())
      context["quotedPassages"] = Quotes->quotes();
    if (!context.value("loaded").toBool())
      return;
    if (!Images->empty()) {
      if (!sendPictures(Images->pictures(), mode, text, context)) {
        disconnected(tr("The question could not be delivered."), true);
        return;
      }
      QueueRequest = RequestId;
      QueueOperation = mode;
      updateControls();
      return;
    }
    QJsonArray args{ActiveChat, mode, text, context};
    if (mode == "steer" && SteeringControls) {
      if (Queue->turn().isEmpty())
        return;
      args.append(Queue->turn());
    }
    submitQueueAction("followUp", args, mode);
  }

  void editQueued(const QString &key) {
    const auto text = Queue->message(key);
    if (text.isEmpty() || !Queue->paused())
      return;
    BeforeEdit = draft();
    Quotes->setQuotes({});
    Images->setPictures({});
    Editing = Edit::Queue;
    EditingKey = key;
    updatePromptHint();
    Prompt->setPlainText(text);
    Prompt->moveCursor(QTextCursor::End);
    Prompt->setFocus(Qt::ShortcutFocusReason);
    updateControls();
  }

  void changeQueue(const QString &key, QString operation,
                   const QString &text = {}) {
    if (QueueRequest || !Queue->contains(key))
      return;
    if (operation == "edit" && Editing != Edit::Queue) {
      if (Queue->paused())
        return editQueued(key);
      PausingToEdit = key;
      operation = "pause";
    }
    submitQueueAction("changeQueue", {ActiveChat, operation, key, text},
                      operation);
  }

  void stageInput(const QString &text, bool steering) {
    OutgoingDraft = draft();
    History->stageInput(text, steering, OutgoingDraft.Pictures,
                        OutgoingDraft.Passages);
    Quotes->setQuotes({});
    Images->setPictures({});
    showConversation(true);
    Prompt->clear();
  }

  void finishInput(bool accepted = false) {
    // The CLI publishes its transcript before the response. If the row
    // was already adopted, never restore it as a duplicate on disconnect.
    const auto saved = std::exchange(OutgoingDraft, {});
    if (!Panel || !History->retractInput())
      return;
    showConversation(!History->empty());
    if (!accepted)
      restoreDraft(saved);
  }

  void submitQueueAction(const QString &method, const QJsonArray &args,
                         const QString &operation) {
    if (!invoke(method, args)) {
      disconnected(tr("The question could not be delivered."), true);
      return;
    }
    QueueRequest = RequestId;
    QueueOperation = operation;
    if (method == "followUp" && operation == "steer")
      stageInput(args.at(2).toString(), true);
    updateControls();
  }

  void queueReply(const QJsonObject &message) {
    QueueRequest = 0;
    const auto action = std::exchange(QueueOperation, {});
    const auto key = std::exchange(PausingToEdit, {});
    // An initial send has a void receipt: only a confirmed transcript
    // row consumes its draft. A follow-up can also land in the queue.
    if (action == "send" && message["result"] == false)
      Running = false;
    if (action == "send" || action == "steer")
      finishInput(message["result"].toBool());
    if (message["result"].toBool()) {
      if (action == "queue") {
        Quotes->setQuotes({});
        Images->setPictures({});
        Prompt->clear();
      } else if (action == "edit")
        endEdit();
      else if (!key.isEmpty())
        editQueued(key);
    } else if (message.contains("error")) {
      setStatus(message["error"].toString());
    }
    updateControls();
  }

  void saveEdit() {
    if (Prompt->composing())
      return;
    if (Editing == Edit::Queue)
      changeQueue(EditingKey, "edit", Prompt->toPlainText());
    else
      requestChat("editMessage",
                  {ActiveChat, EditingKey, Prompt->toPlainText()});
  }

  void sendOrStop() {
    if (!Send->isEnabled())
      return;
    if (Editing != Edit::None) {
      if (Editing != Edit::Resend)
        return saveEdit();
      if (Prompt->composing())
        return;
      // A version replaces a suffix in place. Don't append a local echo,
      // capture the hidden selection or consume either draft before a receipt.
      if (AwaitingSettings)
        settingsReturned();
      Pending = {{"text", Prompt->toPlainText()}, {"context", Binding}};
      updateControls();
      preparePending();
      return;
    }
    if (Running) {
      if (!Pending.isEmpty()) {
        Pending = {};
        Running = false;
        finishInput();
        setStatus(Ready ? QString{} : tr("Loading saved conversation…"));
        updateControls();
      } else if (Ready) {
        invoke("stop");
      }
      return;
    }
    if (Picker->completing() || Picker->complete()) {
      Picker->accept();
      return;
    }
    const auto context = questionContext();
    const auto text = Prompt->toPlainText().trimmed();
    if (!context.value("loaded").toBool() ||
        (text.isEmpty() && Images->empty()))
      return;
    if (AwaitingSettings)
      settingsReturned();
    Pending = {{"text", text}, {"context", context}};
    Running = true;
    stageInput(text, false);
    updateControls();
    if (Ready) {
      preparePending();
      return;
    }
    openConversation(context);
  }

  void openConversation(const QJsonObject &context) {
    if (Ready || Process.active() || !context.value("loaded").toBool())
      return;
    Binding = {};
    for (const auto *field : {"loaded", "epoch", "project_id", "input_path",
                              "project_path", "document", "sha256"})
      Binding.insert(field, context.value(field));
    QString error;
    if (!Process.start({}, LoadedLanguage, error)) {
      disconnected(error, true);
      return;
    }
    setStatus(tr("Loading saved conversation…"));
    if (!Process.initialize("workbench", {{"context", Binding}}))
      disconnected(tr("Could not initialize NeverD Harness CLI."), true);
  }

  void preparePending() {
    if (AnalysisReady && RefreshModel) {
      RefreshModel = false;
      AnalysisReady = false;
      if (!invoke("refreshModel"))
        disconnected(tr("Could not prepare NeverD Harness analysis."), true);
      return;
    }
    if (AnalysisReady) {
      submit();
      return;
    }
    QString error;
    const auto attachment =
        Host.attachSession(Pending.value("context").toObject(), error);
    if (attachment.isEmpty()) {
      const auto task = Pending["task"].toString();
      Pending = {};
      if (task == "passageThread")
        Passage->receive({}, error);
      else if (!task.isEmpty()) {
        Task->showAnswer({}, error);
      } else {
        Running = false;
        finishInput();
        setStatus(error);
      }
      updateControls();
      return;
    }
    if (!invoke("prepare", {attachment})) {
      disconnected(tr("Could not prepare NeverD Harness analysis."), true);
      return;
    }
    setStatus(tr("Preparing analysis…"));
  }

  void submit() {
    const auto request = std::exchange(Pending, {});
    if (Editing == Edit::Resend || request.contains("task")) {
      // Preparation is asynchronous. Recheck the mounted analysis even
      // when it was already attached, but never forward its live selection.
      const auto current = Host.captureContext();
      const auto bound = request["context"].toObject();
      if (!current["loaded"].toBool() || current["epoch"] != bound["epoch"] ||
          current["project_id"] != bound["project_id"] ||
          current["document"] != bound["document"] ||
          current["sha256"] != bound["sha256"] || Running || !Queue->empty()) {
        const auto error = tr("The question could not be delivered.");
        if (request["task"] == "passageThread")
          Passage->receive({}, error);
        else if (request.contains("task"))
          Task->showAnswer({}, error);
        else
          setStatus(error);
        updateControls();
        return;
      }
      if (request.contains("task")) {
        auto values = request["values"].toObject();
        const auto action = request["task"].toString();
        if (action == "passageThread") {
          setStatus({});
          issuePassage(values);
          updateControls();
          return;
        }
        if (action == "askAdvisor") {
          AdvisorRequest = QUuid::createUuid().toString(QUuid::WithoutBraces);
          values["requestId"] = AdvisorRequest;
        }
        setStatus({});
        return requestTask(action, {ActiveChat, values});
      }
      requestChat("editAndResend", {ActiveChat, EditingKey, request["text"]});
      return;
    }
    auto context = request.value("context").toObject();
    if (!OutgoingDraft.Passages.isEmpty())
      context["quotedPassages"] = OutgoingDraft.Passages;
    QJsonArray arguments{request.value("text"), context};
    if (SelectedEffort) {
      if (!ModelOptions.value("levels").toArray().contains(*SelectedEffort)) {
        // Settings changed between the preview and the binding. Let the
        // user choose again rather than sending with a different policy.
        Running = false;
        finishInput();
        SelectedEffort.reset();
        updateModelLabels();
        updateControls();
        setStatus(tr("The model changed. Choose the reasoning effort again."));
        return;
      }
      arguments.append(*SelectedEffort);
    }
    if (!(OutgoingDraft.Pictures.isEmpty()
              ? invoke("send", arguments)
              : sendPictures(OutgoingDraft.Pictures, "send",
                             arguments.at(0).toString(),
                             arguments.at(1).toObject(), SelectedEffort))) {
      disconnected(tr("The question could not be delivered."), true);
      return;
    }
    QueueRequest = RequestId;
    QueueOperation = "send";
    updateControls();
    setStatus(tr("Analyzing the captured selection…"));
  }

  void receive(const QJsonObject &message) {
    const auto type = message.value("type").toString();
    if (type == "ready") {
      if (message.value("protocol").toInt() != harness::wire::kVersion) {
        disconnected(tr("Incompatible NeverD Harness CLI protocol."), true);
        return;
      }
      Ready = true;
      ChatControls = message.value("chatControls").toBool();
      RelatedChats = message.value("relatedChats").toBool();
      ImageInputs = message.value("imageInputs").toBool();
      ArchiveControls = message.value("archiveControls").toBool();
      UsageControls = message.value("usageControls").toBool();
      GoalControls = message.value("goalControls").toBool();
      AdvisorControls = message.value("advisorControls").toBool();
      EvidencePreview = message.value("evidencePreview").toBool();
      Meter->setAvailable(UsageControls);
      History->setPassageControls(message.value("passageThreads").toBool());
      History->setThreadControls(message.value("threadControls").toBool());
      History->setReplyControls(message.value("replyControls").toBool());
      QueueControls = message.value("queueControls").toBool();
      SteeringControls = message.value("steeringControls").toBool();
      Queue->setTurn({}, !SteeringControls);
      PromptControls = message.value("localPromptControls").toBool();
      ChatRowControls = message.value("chatRowControls").toBool();
      DraftControls = message.value("localDraftControls").toBool();
      HasSavedDraft = message.value("hasSavedDraft").toBool();
      Pinned = message.value("pinned").toBool();
      HistoryControls = message.value("historyControls").toBool();
      SessionModelControls = message.value("sessionModelControls").toBool();
      ChatModelList = message.value("chatModelList").toBool();
      ActiveChat = message.value("session").toString();
      receiveGoalStatus(message);
      MultipleChats = message.value("multipleChats").toBool();
      ActiveTitle = message.value("title").toString().simplified();
      ActiveNumber = message.value("number").toInt(1);
      updateTitle();
      updateControls();
      ModelState = message.value("modelControls").toBool()
                       ? Options::Deferred
                       : Options::Unavailable;
      if (ModelState == Options::Deferred && message.contains("options"))
        receiveOptions(message);
      else {
        updateModelLabels();
        if (!Prompt->toPlainText().isEmpty())
          requestOptions();
      }
      if (Pending.isEmpty())
        setStatus({});
      else
        preparePending();
      Picker->refreshCommands();
      if (Picker->completing())
        updateControls();
    } else if (type == "passage_updated") {
      const auto thread = message["thread"].toObject();
      if (!Passage->isHidden() && !Passage->id().isEmpty() &&
          thread["id"] == Passage->id())
        Passage->receive(thread);
    } else if (type == "response" &&
               PassageSaves.remove(message["id"].toInteger())) {
      // Saving does not load a draft. More keystrokes may already be visible.
      const auto error = message["error"].toString(
          message["result"].toObject()["error"].toString());
      if (!error.isEmpty())
        setStatus(error);
    } else if (type == "response" && PassageRequest &&
               message["id"].toInteger() == PassageRequest) {
      PassageRequest = 0;
      const bool opening = Passage->id().isEmpty();
      Passage->receive(message["result"].toObject(),
                       message["error"].toString(
                           message["result"].toObject()["error"].toString()));
      if (opening && !Passage->id().isEmpty()) {
        Body->layout()->activate();
        History->jumpToPassage(Passage->anchor(), true);
      }
    } else if (type == "response" && TaskRequest &&
               message["id"].toInteger() == TaskRequest) {
      receiveTask(message);
    } else if (type == "advisor_resolved" && !AdvisorRequest.isEmpty() &&
               message["requestId"] == AdvisorRequest) {
      AdvisorRequest.clear();
      Task->showAnswer(message["answer"].toString(),
                       message["text"].toString());
    } else if (type == "chat_draft") {
      receiveDraft(message);
    } else if (type == "chats") {
      receiveChats(message);
    } else if (type == "queue") {
      Queue->replace(message["entries"].toArray(), message["paused"].toBool());
      updatePromptHint();
      Picker->refreshCommands();
      updateControls();
    } else if (type == "response" &&
               ((PreviewRequest &&
                 message["id"].toInteger() == PreviewRequest) ||
                (LocateRequest &&
                 message["id"].toInteger() == LocateRequest))) {
      receiveEvidence(message["result"].toObject());
    } else if (type == "response" &&
               ImageReaders.contains(message["id"].toInteger())) {
      const auto receive = ImageReaders.take(message["id"].toInteger());
      const auto result = message["result"].toObject();
      if (!result["error"].toString().isEmpty())
        setStatus(result["error"].toString());
      receive(QByteArray::fromBase64(result["png"].toString().toLatin1()));
    } else if (type == "response" && UsageRequest &&
               message["id"].toInteger() == UsageRequest) {
      UsageRequest = 0;
      const auto result = message["result"].toObject();
      if (Body->isVisible() && PendingChat.isEmpty() &&
          result["session"] == ActiveChat)
        Meter->showTotals(result["totals"].toObject(), MoreButton);
    } else if (type == "response" && QueueRequest &&
               message["id"].toInteger() == QueueRequest) {
      queueReply(message);
    } else if (type == "chat_prompts") {
      receivePrompts(message);
    } else if (type == "chat_models") {
      ModelId->receive(message);
    } else if (type == "model_options") {
      receiveOptions(message);
    } else if (type == "analysis_ready") {
      AnalysisReady = true;
      if (ModelState != Options::Unavailable)
        receiveOptions(message);
      if (!Pending.isEmpty())
        submit();
    } else if (type == "messages") {
      const auto first = message.value("from").toInteger(-1);
      // Streaming text must not reset a list that the reader has scrolled.
      // While running, only the first message or log unlocks extra commands.
      const bool browsing = Running && Picker->isVisible();
      const bool wasEmpty = History->empty();
      const bool hadRuns = browsing && History->hasRuns();
      History->replaceTail(first, message.value("entries").toArray(),
                           QueueRequest != 0);
      if (!Find->text().isEmpty())
        findMatch(0, first);
      showConversation(!History->empty());
      if (!Running || (browsing && (wasEmpty != History->empty() ||
                                    hadRuns != History->hasRuns()))) {
        Picker->refreshCommands();
        if (Picker->completing())
          updateControls();
      }
    } else if (type == "execution") {
      History->updateExecution(message.value("runId").toString(),
                               message.value("from").toInteger(-1),
                               message.value("rows").toArray());
    } else if (type == "error" && message.value("fatal").toBool()) {
      disconnected(message.value("text").toString(), true);
    } else if (type == "response" && message.contains("error")) {
      PendingChat.clear();
      ChatApplied = {};
      updateControls();
      setStatus(message.value("error").toString());
    } else if (type == "state" || type == "error") {
      if (type == "error") {
        ChatApplied = {};
        if (PendingChat == "setChatPrompts")
          Preferences->reportError(message.value("text").toString());
        PendingChat.clear();
      }
      if (!Pending.isEmpty()) {
        if (type == "state")
          return;
        if (Pending["task"] == "passageThread") {
          Pending = {};
          Passage->receive({}, message.value("text").toString());
          updateControls();
          return;
        }
        if (Ready && Editing != Edit::Resend &&
            !message.value("fatal").toBool()) {
          setStatus(message.value("text").toString());
          return;
        }
        Pending = {};
        finishInput();
      }
      if (Running && !message.value("running").toBool() && !Panel->isVisible())
        Ball->setUnread(true);
      const bool wasRunning = Running;
      const bool wasGoal = GoalStatus == "active";
      Running = message.value("running").toBool();
      if (type == "state")
        receiveGoalStatus(message);
      if (type == "state" || !Running) {
        Queue->setTurn(message.value("steerRun").toString(), !SteeringControls);
        History->setProgress(message);
      }
      updatePromptHint();
      if (type == "state" && !Running) {
        const auto tokens = message.value("tokens").toInteger();
        const auto trigger = message.value("trigger").toInteger();
        Meter->setUsage(tokens, trigger);
        const auto hint = message.value("estimated").toBool()
                              ? tr("%1 / %2 tokens · Estimated")
                              : tr("%1 / %2 tokens");
        Meter->setToolTip(
            hint.arg(QLocale().toString(tokens), QLocale().toString(trigger)));
        Meter->setAccessibleName(Meter->toolTip());
      }
      setStatus(type == "error" ? message.value("text").toString()
                : Running       ? message.value("activity").toString()
                                : QString{});
      if (wasRunning != Running || wasGoal != (GoalStatus == "active"))
        Picker->refreshCommands();
      updateControls();
    } else if (type == "navigate" && !EvidencePreview && Body->isVisible()) {
      // Older CLIs only offer a direct jump.
      openEvidence(message);
    }
  }

  void fitPassage() {
    // Keep both fields visible whenever possible. In a short card, yield
    // the main composer rather than obscuring the follow-up or its Stop.
    auto *composer = Prompt->parentWidget();
    const int needed = composer->sizeHint().height() +
                       Passage->minimumSizeHint().height() +
                       5 * History->fontMetrics().lineSpacing() +
                       2 * Body->layout()->spacing();
    composer->setVisible(Body->height() >= needed || Running);
  }

  void openPassage(const QJsonObject &anchor, bool archived = false) {
    if (!Ready || !PendingChat.isEmpty() || !Pending.isEmpty())
      return;
    closeEvidence();
    if (Passage->isHidden())
      PassageFocus = QApplication::focusWidget();
    History->closePassagePreview();
    Passage->flush();
    PassageRequest = 0;
    if (archived)
      Passage->archive(anchor);
    else
      Passage->open(anchor);
    fitPassage();
  }

  void closePassage() {
    if (Passage->isHidden())
      return;
    const bool focused = Passage->isAncestorOf(QApplication::focusWidget());
    Passage->flush();
    PassageRequest = 0;
    History->closePassagePreview();
    Passage->hide();
    Prompt->parentWidget()->show();
    if (focused) {
      if (PassageFocus && PassageFocus->isVisible())
        PassageFocus->setFocus(Qt::ShortcutFocusReason);
      else
        Prompt->setFocus(Qt::ShortcutFocusReason);
    }
    PassageFocus.clear();
  }

  void jumpToQuote(const QJsonObject &anchor) {
    closeEvidence();
    if (!History->jumpToPassage(anchor))
      openPassage(anchor, true);
  }

  void issuePassage(const QJsonObject &values) {
    if (!invoke("passageThread", {ActiveChat, values})) {
      Passage->receive({}, tr("The question could not be delivered."));
      return;
    }
    if (values["action"] == "save")
      PassageSaves.insert(RequestId);
    else if (!Passage->isHidden())
      PassageRequest = RequestId;
  }

  void passageRequest(const QJsonObject &values) {
    if (values["action"] != "send")
      return issuePassage(values);
    if (AwaitingSettings)
      settingsReturned();
    if (AnalysisReady && (Running || !RefreshModel))
      return issuePassage(values);
    if (!Pending.isEmpty() || !PendingChat.isEmpty() || Running) {
      Passage->receive({}, tr("The question could not be delivered."));
      return;
    }
    // Only an explicit send prepares the CLI. Never capture the current
    // workbench selection, main prompt, attachments, or effort override.
    Pending = {
        {"context", Binding}, {"task", "passageThread"}, {"values", values}};
    updateControls();
    preparePending();
  }

  void closeEvidence() {
    PreviewRequest = LocateRequest = 0;
    EvidenceId.clear();
    EvidenceRevision.clear();
    EvidenceAddress.clear();
    EvidenceDocument = {};
    const bool focused = Evidence->isAncestorOf(QApplication::focusWidget());
    History->clearCitation();
    Evidence->hide();
    if (focused)
      History->setFocus(Qt::OtherFocusReason);
  }

  void previewEvidence(const QUrl &url, QTextBrowser *source) {
    closePassage();
    const auto id = url.host();
    if (!EvidencePreview) {
      invoke("evidence", {id});
      return;
    }
    if (id == EvidenceId)
      return closeEvidence();
    if (PendingChat.isEmpty() && invoke("previewEvidence", {ActiveChat, id})) {
      LocateRequest = 0;
      PreviewRequest = RequestId;
      EvidenceId = id;
      History->markCitation(source, url);
    }
  }

  bool currentEvidence(const QJsonObject &context) const {
    return context["loaded"].toBool() && context["epoch"] == Binding["epoch"] &&
           context["project_id"] == Binding["project_id"] &&
           context["revision"] == EvidenceRevision;
  }

  void staleEvidence() {
    LocateRequest = 0;
    EvidenceRevision.clear();
    Evidence->unavailable(
        tr("The evidence belongs to a closed analysis session."));
  }

  void receiveEvidence(const QJsonObject &result) {
    const bool open = LocateRequest != 0;
    PreviewRequest = LocateRequest = 0;
    if (!Body->isVisible() || !PendingChat.isEmpty())
      return closeEvidence();
    if (const auto error = result["error"].toString(); !error.isEmpty()) {
      if (open) {
        EvidenceRevision.clear();
        Evidence->unavailable(error);
      } else {
        closeEvidence();
        setStatus(error);
      }
      return;
    }
    if (open) {
      if (result["address"].toString() != EvidenceAddress ||
          result["documentLocation"].toObject() != EvidenceDocument ||
          result["revision"] != EvidenceRevision)
        return staleEvidence();
      return openEvidence(result);
    }
    EvidenceRevision = result["revision"].toString();
    EvidenceAddress = result["address"].toString();
    EvidenceDocument = result["documentLocation"].toObject();
    Evidence->present(result, History->citationNumber());
    Body->layout()->activate();
    History->revealCitation();
    if ((!EvidenceAddress.isEmpty() || !EvidenceDocument.isEmpty()) &&
        !currentEvidence(Host.captureContext()))
      staleEvidence();
  }

  void openEvidence(const QJsonObject &target) {
    auto binding = Binding;
    binding["revision"] = target["revision"].toString();
    const auto position = target["documentLocation"].toObject();
    if (!position.isEmpty()) {
      auto *documents = dynamic_cast<DocumentContext *>(&Host);
      if (!documents || binding["revision"].toString().isEmpty())
        return staleEvidence();
      // Keep the preview and draft visible while another member is loaded.
      // A late reply must not hide a different citation or conversation.
      documents->navigateDocument(position, binding)
          .then(this, [this, id = EvidenceId, chat = ActiveChat,
                       position](bool shown) {
            if (!Body->isVisible() || id != EvidenceId || chat != ActiveChat ||
                position != EvidenceDocument)
              return;
            // The reader already activated its destination, which may be
            // a floating pane separate from the window holding the button.
            finishEvidenceNavigation(shown, nullptr);
          });
      return;
    }
    finishEvidenceNavigation(
        !binding["revision"].toString().isEmpty() &&
            Host.navigate(target["address"].toString(), binding),
        Ball->window());
  }

  void finishEvidenceNavigation(bool shown, QWidget *window) {
    if (!shown) {
      if (EvidencePreview)
        return staleEvidence();
      return setStatus(
          tr("The evidence belongs to a closed analysis session."));
    }
    // Do not restore FocusBefore over the newly selected workbench view.
    // Leave the mounted conversation, its draft and its geometry intact.
    closeEvidence();
    Panel->hide();
    Ball->setReturning(true);
    Ball->show();
    if (!window)
      return;
    if (window->isMinimized())
      window->showNormal();
    window->raise();
    window->activateWindow();
  }

  void disconnected(const QString &text, bool replaceStatus = false) {
    Process.close();
    closeEvidence();
    EvidencePreview = false;
    const bool wasRunning = Running;
    Running = Ready = AnalysisReady = false;
    ImageInputs = false;
    ImageReaders.clear();
    ChatControls = HistoryControls = SessionModelControls = ChatModelList =
        false;
    DraftControls = HasSavedDraft = false;
    ChatRowControls = ArchiveControls = PromptControls = QueueControls =
        SteeringControls = false;
    UsageRequest = 0;
    UsageControls = false;
    GoalControls = AdvisorControls = false;
    TaskRequest = 0;
    TaskAction.clear();
    TaskPrefill.clear();
    AdvisorRequest.clear();
    GoalStatus.clear();
    ChatApplied = {};
    QueueRequest = 0;
    QueueOperation.clear();
    finishInput();
    PausingToEdit.clear();
    RelatedChats = false;
    MultipleChats = false;
    SessionModel = {};
    OpenModel = false;
    PendingChat.clear();
    Pending = {};
    ModelOptions = {};
    SelectedEffort.reset();
    ModelState = Options::Unavailable;
    OpenEffort = false;
    AwaitingSettings = RefreshModel = false;
    if (Panel) {
      PassageRequest = 0;
      PassageSaves.clear();
      Passage->reset();
      History->clearPassage();
      Prompt->parentWidget()->show();
      PassageFocus.clear();
      History->setPassageControls(false);
      History->setThreadControls(false);
      History->setReplyControls(false);
      Picker->dismiss(false);
      if (!ModelId->isHidden()) {
        ModelId->finish();
        CommandBar->hide();
      }
      MoreMenu->close();
      Preferences->hide();
      Task->hide();
      GoalButton->hide();
      Body->show();
      Meter->reset();
      Queue->setTurn({}, false);
      Queue->replace({}, false);
      History->setProgress({});
      if (Editing == Edit::Queue)
        endEdit();
      // Edit handles expire with the CLI. Keep the text and Cancel, but
      // never reuse a stale handle or infer a new one from matching text.
      EditingKey.clear();
      updatePromptHint();
      ChatMenu->close();
      ModelMenu->close();
      EffortMenu->close();
      updateModelLabels();
    }
    if (Panel && (replaceStatus || wasRunning || Status->text().isEmpty()))
      setStatus(text);
    updateControls();
  }

  Context &Host;
  const AppearanceContext *Appearance;
  QTranslator Translator;
  QString LoadedLanguage;
  QPointer<Launcher> Ball;
  QPointer<FloatingCard> Panel;
  QPointer<QWidget> Teaching;
  QPointer<QWidget> FocusBefore;
  // The window that holds the views, whose resizes move them.
  QPointer<QWidget> Surface;
  QAction *OpenAction = nullptr;
  QAction *LauncherAction = nullptr;
  QLabel *Title = nullptr;
  QLabel *Status = nullptr;
  QWidget *Welcome = nullptr;
  QWidget *WelcomeContent = nullptr;
  QWidget *WelcomeMark = nullptr;
  QLabel *WelcomeTitle = nullptr;
  QLabel *WelcomeText = nullptr;
  std::array<SuggestionButton *, SuggestionCount> Suggestions{};
  QLabel *TeachingTitle = nullptr;
  QLabel *TeachingText = nullptr;
  QPushButton *TeachingDone = nullptr;
  GlyphButton *SettingsButton = nullptr;
  QMenu *ModelMenu = nullptr;
  ChatModelField *ModelId = nullptr;
  GlyphButton *ModelEffort = nullptr;
  QMenu *ModelEffortMenu = nullptr;
  bool ChatModelList = false;
  QJsonObject SessionModel;
  bool SessionModelControls = false;
  bool OpenModel = false;
  GlyphButton *Effort = nullptr;
  QMenu *EffortMenu = nullptr;
  ChatUsage *Meter = nullptr;
  bool UsageControls = false;
  qint64 UsageRequest = 0;
  GlyphButton *NewButton = nullptr;
  GlyphButton *ChatsButton = nullptr;
  QMenu *ChatMenu = nullptr;
  QPointer<QAction> PressedChat;
  QWidget *CommandBar = nullptr;
  ChatFind *Search = nullptr;
  QLineEdit *Find = nullptr;
  QLineEdit *ChatName = nullptr;
  GlyphButton *Previous = nullptr;
  GlyphButton *Next = nullptr;
  GlyphButton *ApplyName = nullptr;
  GlyphButton *CloseCommand = nullptr;
  GlyphButton *MoreButton = nullptr;
  QMenu *MoreMenu = nullptr;
  CaptionClose *CloseButton = nullptr;
  ChatTranscript *History = nullptr;
  ChatEvidence *Evidence = nullptr;
  ChatPassage *Passage = nullptr;
  ChatQuotes *Quotes = nullptr;
  QPointer<QWidget> PassageFocus;
  qint64 PassageRequest = 0;
  QSet<qint64> PassageSaves;
  bool EvidencePreview = false;
  qint64 PreviewRequest = 0, LocateRequest = 0;
  QString EvidenceId, EvidenceRevision, EvidenceAddress;
  QJsonObject EvidenceDocument;
  QWidget *Body = nullptr;
  ChatPrompts *Preferences = nullptr;
  ChatTask *Task = nullptr;
  QToolButton *GoalButton = nullptr;
  qint64 TaskRequest = 0;
  QString TaskAction, TaskPrefill, AdvisorRequest;
  QString GoalStatus, GoalRounds;
  bool GoalControls = false;
  bool AdvisorControls = false;
  ChatQueue *Queue = nullptr;
  bool QueueControls = false;
  bool SteeringControls = false;
  bool SteerOnEnter = QSettings().value(FollowUpKey).toString() == "steer";
  qint64 QueueRequest = 0;
  QString QueueOperation, PausingToEdit;
  enum class Edit { None, Message, Resend, Queue };
  Edit Editing = Edit::None;
  bool PromptControls = false;
  bool ChatRowControls = false;
  bool DraftControls = false;
  bool HasSavedDraft = false;
  QString RenameTarget, PromptTarget, PromptTitle;
  bool ArchiveControls = false;
  ChatPicker *Picker = nullptr;
  GlyphButton *CommandsButton = nullptr;
  bool Restoring = false;
  PromptEdit *Prompt = nullptr;
  GlyphButton *AddImages = nullptr;
  ChatImages *Images = nullptr;
  QHash<qint64, ReceiveImage> ImageReaders;
  bool ImageInputs = false;
  ContextChip *IncludeContext = nullptr;
  QLabel *NoBinary = nullptr;
  QLabel *EditingLabel = nullptr;
  QToolButton *SaveEdit = nullptr;
  GlyphButton *CancelEdit = nullptr;
  GlyphButton *RestoreDraft = nullptr;
  bool ChatControls = false;
  bool RelatedChats = false;
  bool HistoryControls = false;
  QString ActiveChat, ActiveTitle, PendingChat, EditingKey;
  std::function<void(const QJsonArray &)> ChatApplied;
  int ActiveNumber = 1;
  Draft BeforeEdit;
  Draft OutgoingDraft;
  QHash<QString, Draft> Drafts;
  QHash<QString, Draft> Stashed;
  bool MultipleChats = false;
  bool Pinned = false;
  QToolButton *Transfer = nullptr;
  SendButton *Send = nullptr;
  harness::HarnessProcess Process;
  QJsonObject Binding, Pending, ModelOptions;
  std::optional<QString> SelectedEffort;
  // Legacy CLIs have no picker. A restored transcript deliberately defers
  // reading even the public options until the user touches its composer.
  enum class Options { Unavailable, Deferred, Loading, Loaded };
  Options ModelState = Options::Unavailable;
  bool OpenEffort = false;
  bool AwaitingSettings = false;
  bool RefreshModel = false;
  qint64 RequestId = 0;
  std::optional<QPointF> PressPosition;
  std::optional<QPoint> LauncherOffset;
  std::optional<QPointF> ChatPlace;
  QPoint LauncherOrigin;
  bool HasProject = false;
  bool Document = false;
  bool Ready = false;
  bool AnalysisReady = false;
  bool Running = false;
  bool Dragging = false;
};
} // namespace

class HarnessUiPlugin final : public QObject, public Module {
  Q_OBJECT
  Q_PLUGIN_METADATA(IID NEVERD_GUI_PLUGIN_UI_IID)
  Q_INTERFACES(neverd::gui::pluginui::Module)

public:
  bool activate(Context &context, QObject &lifetime, QString &error) override {
    return (new FloatingChat(context, lifetime))->mount(error);
  }
};
} // namespace neverd::gui::pluginui

#include "HarnessUiPlugin.moc"

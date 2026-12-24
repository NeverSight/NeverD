//===- HarnessUiPlugin.cpp - Floating Harness conversation
//--------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The workbench's Harness entry: an "Ask Harness" button at the workbench's
/// corner, as Office places its Copilot button, and a conversation window
/// that opens at the golden section across the workbench, on the side a
/// line starts from, moves by its title as VS Code's quick input does, and
/// resizes by its edges. Both remember where they were left, and both go
/// wherever the host puts its views, such as focus mode's workspace.
///
//===----------------------------------------------------------------------===//

#include "ChatTranscript.h"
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
#include <QEvent>
#include <QFile>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QStyle>
#include <QStyleHints>
#include <QSvgRenderer>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QVBoxLayout>
#include <QVariant>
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
constexpr QSize ChatSize{480, 560};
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
// A conversation moved this close to where it opens, on either axis, snaps
// there; VS Code snaps its quick input to the horizontal center within the
// same distance.
constexpr int RestSnap = 20;
constexpr int TeachingWidth = 320;
constexpr int SuggestionCount = 3;
// The introductory mark and description collapse to fit short panels.
constexpr int WelcomeMarkSize = 52;
// The welcome's message keeps to about this many average characters a line,
// a short centered measure as VS Code keeps its chat welcome's message.
constexpr int WelcomeMeasure = 48;
// The prompt grows with its lines between these, then scrolls.
constexpr int PromptLeastLines = 2;
constexpr int PromptMostLines = 8;
constexpr int SpinnerStepMs = 80;
constexpr int SpinnerStepDegrees = 30;
// Leave more space around text on a card than on a tool button.
constexpr int CardRadius = 16;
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
constexpr auto TeachingKey = "guiPlugins/neverd.harness-ui/teachingShown";
constexpr auto OpenShortcut = "Ctrl+Alt+I";

// The workbench's color roles: the host's theme when it offers one, else the
// application palette's nearest roles, which the workbench also sets.
class Colors {
public:
  explicit Colors(const AppearanceContext *appearance = nullptr)
      : Appearance(appearance) {}
  QColor operator()(const char *role) const {
    if (Appearance)
      if (const auto color = Appearance->themeColor(QLatin1String(role));
          color.isValid())
        return color;
    const auto palette = QGuiApplication::palette();
    const QLatin1StringView name(role);
    const auto is = [&name](const char *other) {
      return name == QLatin1StringView(other);
    };
    if (is("IconNavigation") || is("Link"))
      return palette.color(QPalette::Link);
    if (is("Menu"))
      return palette.color(QPalette::Window);
    if (is("Button"))
      return palette.color(QPalette::Button);
    if (is("ButtonHover") || is("ToolBarHover"))
      return palette.color(QPalette::Midlight);
    if (is("ButtonText"))
      return palette.color(QPalette::ButtonText);
    if (is("SecondaryText"))
      return palette.color(QPalette::PlaceholderText);
    if (is("ButtonPrimary") || is("ButtonPrimaryBorder") || is("Accent") ||
        is("Focus"))
      return palette.color(QPalette::Accent);
    if (is("ButtonPrimaryHover"))
      return palette.color(QPalette::Accent).lighter(115);
    if (is("ButtonPrimaryText"))
      return palette.color(QPalette::HighlightedText);
    if (is("Border") || is("FloatingWindowBorder") || is("InputBorder"))
      return palette.color(QPalette::Mid);
    if (is("Base") || is("Input") || is("ChatInput"))
      return palette.color(QPalette::Base);
    if (is("ToolBarHoverBorder") || is("ButtonHoverBorder"))
      return Qt::transparent;
    if (is("ToolButtonChecked"))
      return palette.color(QPalette::Midlight);
    if (is("ToolButtonCheckedText"))
      return palette.color(QPalette::ButtonText);
    return palette.color(QPalette::Text);
  }

  bool highContrast() const { return (*this)("ButtonHoverBorder").alpha() > 0; }

private:
  const AppearanceContext *Appearance;
};

// A single, opaque surface: text underneath a floating launcher must not
// show through. Both endpoints come from the active workbench theme.
QColor mix(QColor base, QColor ink, float fraction) {
  return QColor::fromRgbF(std::lerp(base.redF(), ink.redF(), fraction),
                          std::lerp(base.greenF(), ink.greenF(), fraction),
                          std::lerp(base.blueF(), ink.blueF(), fraction));
}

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
  const auto surface = color("Base");
  const auto bubble = color.highContrast() ? color("Button")
                                           : mix(surface, color("Text"), 0.09f);
  const auto outline =
      color.highContrast() ? color("Border") : QColor(Qt::transparent);
  return QStringLiteral(R"css(
QFrame#NeverDHarnessChat, QFrame#NeverDHarnessTeaching {
  background: %1; border: 1px solid %2; border-radius: %3px;
}
QFrame#NeverDHarnessChat:window { border-radius: 0; }
QLabel#NeverDHarnessEditing, QLabel#NeverDHarnessStatus, QLabel#NeverDHarnessSpeaker, QLabel#NeverDHarnessNoBinary,
QLabel#NeverDHarnessExecutionLatest, QLabel#NeverDHarnessTeachingText {
  color: %4;
}
QLabel#NeverDHarnessTitle { font-size: %11px; font-weight: 600; }
QLabel#NeverDHarnessSpeaker { font-size: %12px; font-weight: 600; }
QLabel#NeverDHarnessWelcomeText { font-weight: normal; }
QToolButton#NeverDHarnessExecutionToggle {
  color: %4; background: transparent; border: 1px solid transparent;
  border-radius: 6px; padding: 3px 6px;
}
QToolButton#NeverDHarnessExecutionToggle:hover { background: %7; }
QToolButton#NeverDHarnessExecutionToggle:focus { border-color: %8; }
QScrollArea#NeverDHarnessTranscript, QWidget#NeverDHarnessMessages,
QScrollArea#NeverDHarnessWelcomeArea, QWidget#NeverDHarnessWelcome {
  background: transparent; border: none;
}
QFrame#NeverDHarnessUserMessage {
  background: %5; border: %6px solid %9; border-radius: %3px;
}
QFrame#NeverDHarnessReply {
  background: transparent; border: 1px solid %9; border-radius: %3px;
}
QTextBrowser#NeverDHarnessMessageText {
  background: transparent; border: none; padding: 0; font: %10;
}
QTreeWidget#NeverDHarnessExecutionRows { border: none; }
QLabel#NeverDHarnessWelcomeText { color: %4; }
QLineEdit#NeverDHarnessFind, QLineEdit#NeverDHarnessChatName, QLineEdit#NeverDHarnessModelId {
  background: %5; border: 1px solid %9; border-radius: 8px; padding: 5px 9px;
  font: %10;
}
QPlainTextEdit#NeverDHarnessPrompt { font: %10; }
QPlainTextEdit#NeverDHarnessPrompt, QPushButton#NeverDHarnessSend {
  background: transparent; border: none; padding: 0;
}
QPushButton#NeverDHarnessTeachingDone { border-radius: 8px; padding: 4px 12px; }
)css")
      .arg(surface.name(QColor::HexArgb), hex("FloatingWindowBorder"),
           QString::number(CardRadius), hex("SecondaryText"),
           bubble.name(QColor::HexArgb), QString::number(BubbleBorderWidth),
           hex("ToolBarHover"), hex("Focus"), outline.name(QColor::HexArgb))
      .arg(promptFont, QString::number(qRound(pixels * 1.16)),
           QString::number(qRound(pixels * 0.94)));
}

// The same 16-unit Microsoft Codicon as the standalone chat command. Keep
// the path at vector resolution; only a change of ink needs a new renderer.
class ConversationIcon {
public:
  void paint(QPainter &painter, const QRectF &box, const QColor &ink) {
    if (Ink != ink) {
      QFile file(":/neverd-harness-ui/icons/comment.svg");
      if (!file.open(QIODevice::ReadOnly) ||
          !Renderer.load(
              file.readAll().replace("currentColor", ink.name().toLatin1())))
        return;
      Ink = ink;
    }
    Renderer.render(&painter, box);
  }

private:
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

/// The workbench's "Ask Harness" button, or its mark alone when docked.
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
    const bool hover = underMouse() || isDown();
    const bool open = isChecked();
    const bool contrast = Color.highContrast();
    const auto ink = Color(contrast && open ? "ToolButtonCheckedText" : "Text");
    const auto markInk = Color("IconNavigation");
    // Leave the identity on the small mark, not a blue tint over the label.
    const auto face = contrast ? Color(open ? "ToolButtonChecked" : "Menu")
                               : mix(Color("Menu"), ink,
                                     open    ? 0.14f
                                     : hover ? 0.10f
                                             : 0.055f);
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
  ConversationIcon Icon;

  QFont labelFont() const {
    auto result = font();
    result.setWeight(QFont::Medium);
    return result;
  }
  int horizontalPadding() const { return std::max(14, buttonHeight() / 3); }

  int buttonHeight() const { return std::max(44, fontMetrics().height() + 20); }
  QString label() const { return Busy ? tr("Working…") : tr("Ask Harness"); }
  void retranslate() {
    const auto shortcut = QKeySequence(QString::fromLatin1(OpenShortcut))
                              .toString(QKeySequence::NativeText);
    setAccessibleName(tr("Ask NeverD Harness"));
    setToolTip(
        Subject.isEmpty()
            ? tr("Ask NeverD Harness (%1)").arg(shortcut)
            : tr("Ask NeverD Harness about %1 (%2)").arg(Subject, shortcut));
    updateGeometry();
    update();
  }

  Colors Color;
  QTimer Spin;
  QString Subject;
  int Angle = 0;
  bool Docked = false;
  bool Busy = false;
  bool Unread = false;
  bool FocusByKeyboard = false;
};

// Pointer feedback stays local and neutral. Tab focus and high contrast
// have an independent cue even when the two surfaces are identical.
QColor chipOutline(const QWidget &chip, const Colors &color) {
  if (chip.hasFocus())
    return color("Focus");
  if (color.highContrast())
    return color(chip.underMouse() && chip.isEnabled() ? "ButtonHoverBorder"
                                                       : "Border");
  return Qt::transparent;
}

/// A click on the box away from its controls puts the cursor in the prompt.
class ComposerBox final : public QFrame {
public:
  ComposerBox(const AppearanceContext *appearance, QWidget *parent)
      : QFrame(parent), Color(appearance) {
    setObjectName("NeverDHarnessComposer");
  }
  void setField(QWidget *field) {
    Field = field;
    field->installEventFilter(this);
  }
  QColor surface() const {
    const bool focused = Field && Field->hasFocus();
    if (Color.highContrast())
      return Color("ChatInput");
    if (Color("Text").lightnessF() > 0.5)
      return Color(focused ? "ChatInput" : "Input");
    return mix(Color("ChatInput"), Color("Text"), focused ? 0.085f : 0.055f);
  }

protected:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (object == Field &&
        (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut))
      update();
    return QFrame::eventFilter(object, event);
  }
  void mousePressEvent(QMouseEvent *event) override {
    if (Field && event->button() == Qt::LeftButton) {
      Field->setFocus(Qt::MouseFocusReason);
      event->accept();
      return;
    }
    QFrame::mousePressEvent(event);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool focused = Field && Field->hasFocus();
    painter.setPen(Color.highContrast()
                       ? QPen(Color(focused ? "Focus" : "InputBorder"))
                       : QPen(Qt::NoPen));
    painter.setBrush(surface());
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                            CardRadius, CardRadius);
  }

private:
  Colors Color;
  QPointer<QWidget> Field;
};

class GlyphButton final : public QToolButton {
public:
  enum class Glyph {
    Close,
    Settings,
    Effort,
    Transfer,
    PopOut,
    Dock,
    Add,
    Chats,
    Copy,
    Edit,
    Reuse,
    Quote,
    Previous,
    Next,
    Check
  };
  GlyphButton(Glyph glyph, const AppearanceContext *appearance, QWidget *parent)
      : QToolButton(parent), Shape(glyph), Color(appearance) {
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
    return {
        side +
            (hasLabel()
                 ? qCeil(QFontMetricsF(font()).horizontalAdvance(text())) + Gap
                 : 0),
        side};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    if (const auto *composer = dynamic_cast<ComposerBox *>(parentWidget()))
      painter.fillRect(rect(), composer->surface());
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF face = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const bool hover = isEnabled() && (underMouse() || isDown());
    painter.setPen(QPen(chipOutline(*this, Color)));
    auto fill = Color("ToolBarHover");
    if (Shape != Glyph::Close && !Color.highContrast())
      fill = mix(Color("ChatInput"), Color("Text"), 0.10f);
    painter.setBrush(hover ? fill : QColor(Qt::transparent));
    painter.drawRoundedRect(face, ToolRadius, ToolRadius);

    const auto ink =
        Color(!isEnabled()                                   ? "DisabledText"
              : hover || hasFocus() || Shape == Glyph::Close ? "Text"
                                                             : "SecondaryText");
    const auto side = minimumSizeHint().height();
    const bool effort = Shape == Glyph::Effort;
    const auto space = width() - side - Gap;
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
    const int x = !caption ? (width() - side) / 2 : effort ? width() - side : 0;
    const auto mark = QStyle::visualRect(layoutDirection(), rect(),
                                         QRect(x, 0, side, height()));
    painter.translate(QRectF(mark).center());
    painter.setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    switch (Shape) {
    case Glyph::Add:
      painter.drawLine(QPointF(0, -6), QPointF(0, 6));
      painter.drawLine(QPointF(-6, 0), QPointF(6, 0));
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
    case Glyph::Check:
      painter.drawPolyline(QPolygonF{{-5, 0}, {-1, 4}, {6, -4}});
      break;
    case Glyph::PopOut:
    case Glyph::Dock: {
      painter.setBrush(Qt::NoBrush);
      painter.drawPolyline(
          QPolygonF{{0, -5}, {-6, -5}, {-6, 6}, {5, 6}, {5, 0}});
      if (Shape == Glyph::Dock) {
        painter.drawLine(QPointF(6, -6), QPointF(-2, 2));
        painter.drawPolyline(QPolygonF{{-2, -2}, {-2, 2}, {2, 2}});
      } else {
        painter.drawLine(QPointF(-1, 1), QPointF(6, -6));
        painter.drawPolyline(QPolygonF{{2, -6}, {6, -6}, {6, -2}});
      }
      break;
    }
    case Glyph::Close:
      painter.drawLine(QPointF(-4, -4), QPointF(4, 4));
      painter.drawLine(QPointF(4, -4), QPointF(-4, 4));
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
  bool hasLabel() const {
    return Shape == Glyph::Settings || Shape == Glyph::Effort;
  }
  static constexpr int Gap = 7;
  Glyph Shape;
  Colors Color;
  QString CompactText;
};

class SuggestionButton final : public QAbstractButton {
public:
  SuggestionButton(const AppearanceContext *appearance, QWidget *parent)
      : QAbstractButton(parent), Color(appearance) {
    setObjectName("NeverDHarnessSuggestion");
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }
  QSize sizeHint() const override {
    return {fontMetrics().horizontalAdvance(text()) + 3 * Padding + 1,
            fontMetrics().height() + 2 * Inset};
  }
  QSize minimumSizeHint() const override {
    return {4 * Padding, sizeHint().height()};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF face = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(chipOutline(*this, Color), 1));
    const bool hover = isEnabled() && underMouse();
    painter.setBrush(Color.highContrast() ? Color("Menu")
                                          : mix(Color("Base"), Color("Text"),
                                                hover ? 0.098f : 0.042f));
    painter.drawRoundedRect(face, ToolRadius, ToolRadius);
    painter.setPen(Color(isEnabled() ? "Text" : "DisabledText"));
    const bool mirrored = layoutDirection() == Qt::RightToLeft;
    const QRect text = mirrored ? rect().adjusted(3 * Padding, 0, -Padding, 0)
                                : rect().adjusted(Padding, 0, -3 * Padding, 0);
    painter.drawText(
        text, Qt::AlignVCenter | Qt::AlignLeading,
        fontMetrics().elidedText(this->text(), Qt::ElideRight, text.width()));
    const QPointF tip(mirrored ? Padding : width() - Padding, height() * 0.5);
    painter.setPen(QPen(Color(underMouse() ? "Text" : "SecondaryText"), 1.4,
                        Qt::SolidLine, Qt::RoundCap));
    const int dx = mirrored ? 4 : -4;
    painter.drawLine(tip, tip + QPointF(dx, 4));
    painter.drawLine(tip, tip + QPointF(dx, -4));
  }

private:
  static constexpr int Padding = 14;
  static constexpr int Inset = 7;
  Colors Color;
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
    const auto accent = Color("Text");
    painter.setBrush(
        Color.highContrast() || (!along && !hover)
            ? QColor(Qt::transparent)
            : mix(Color("ChatInput"), accent, hover ? 0.12f : 0.064f));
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
    painter.setPen(Color(along ? "Text" : "SecondaryText"));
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
/// PromptLeastLines and PromptMostLines, without a frame of its own. The
/// workbench paints a text field's box, with its focus outline, on the
/// field before the field paints; the prompt paints the input fill over all
/// of it, under its page and its scroll bar, so the composer's box around it
/// is the only one. A style sheet reaches neither the box nor the page.
class PromptEdit final : public QPlainTextEdit {
public:
  explicit PromptEdit(ComposerBox *parent)
      : QPlainTextEdit(parent), Composer(*parent) {
    viewport()->setAutoFillBackground(false);
    setObjectName("NeverDHarnessPrompt");
    setFrameShape(QFrame::NoFrame);
    setTabChangesFocus(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(document()->documentLayout(),
            &QAbstractTextDocumentLayout::documentSizeChanged, this,
            [this] { fit(); });
    connect(this, &QPlainTextEdit::textChanged, this, [this] { fit(); });
    fit();
  }

protected:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::Paint)
      QPainter(this).fillRect(rect(), Composer.surface());
    return QPlainTextEdit::event(event);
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
    if (height != maximumHeight() || height != minimumHeight())
      setFixedHeight(height);
    Fitting = false;
  }

  const ComposerBox &Composer;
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
    const auto face = contrast ? Color(isEnabled() ? "ButtonPrimary" : "Button")
                      : !isEnabled()
                          ? mix(Color("ChatInput"), Color("Text"), 0.12f)
                      : underMouse() ? mix(Color("Text"), Color("Menu"), 0.08f)
                                     : Color("Text");
    const QColor ink = !isEnabled() ? Color("DisabledText")
                       : contrast   ? Color("ButtonPrimaryText")
                                    : Color("Menu");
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

/// Only real usage from this attached conversation is shown. The meter
/// deliberately has no standalone actions (compact, branch or navigate).
class ContextMeter final : public QWidget {
public:
  ContextMeter(const AppearanceContext *appearance, QWidget *parent)
      : QWidget(parent), Color(appearance) {
    setObjectName("NeverDHarnessContextMeter");
    setFixedSize(24, 28);
    hide();
  }
  void setUsage(qint64 tokens, qint64 limit) {
    Fraction =
        limit > 0 ? std::clamp(double(tokens) / double(limit), 0.0, 1.0) : 0;
    setVisible(limit > 0);
    update();
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(width() / 2.0, height() / 2.0);
    const QRectF box(-7, -7, 14, 14);
    painter.setPen(QPen(Color.highContrast()
                            ? Color("Border")
                            : mix(Color("ChatInput"), Color("Text"), 0.24f),
                        2));
    painter.drawEllipse(box);
    painter.setPen(QPen(Color("Text"), 2, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(box, 90 * 16, -qRound(Fraction * 360 * 16));
  }

private:
  Colors Color;
  double Fraction = 0;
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
  ConversationIcon Icon;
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

protected:
  // The workbench sets a new application palette when its theme changes,
  // and a new application font when its language does.
  void changeEvent(QEvent *event) override {
    QFrame::changeEvent(event);
    if (event->type() != QEvent::ApplicationPaletteChange &&
        event->type() != QEvent::ApplicationFontChange)
      return;
    if (auto sheet = chatStyle(Color); sheet != Sheet) {
      Sheet = std::move(sheet);
      setStyleSheet(Sheet);
    }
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
        drag(static_cast<QMouseEvent *>(event)->globalPosition());
        return true;
      }
      break;
    case QEvent::MouseButtonRelease:
      if (Press) {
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
      drag(event->globalPosition());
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
  void drag(QPointF global) {
    const QPoint delta = (global - *Press).toPoint();
    if (!Moving && delta.manhattanLength() <
                       QGuiApplication::styleHints()->startDragDistance())
      return;
    if (!Moving && Handle && !Edges)
      Handle->setCursor(Qt::ClosedHandCursor);
    Moving = true;
    QRect target = Origin;
    if (!Edges) {
      target.moveTopLeft(Origin.topLeft() + delta);
      if (const auto *parent = parentWidget(); parent && !isWindow()) {
        // Even when the panel fills the whole surface, a deliberate pull
        // past an edge must move it. Keep the original grab point throughout.
        const int slack = QGuiApplication::styleHints()->startDragDistance();
        if (Detach && !parent->rect()
                           .adjusted(-slack, -slack, slack, slack)
                           .contains(target)) {
          Origin.moveTopLeft(parent->mapToGlobal(Origin.topLeft()));
          target.moveTopLeft(Origin.topLeft() + delta);
          Detach(target);
          if (Handle && QWidget::mouseGrabber() != Handle)
            Handle->grabMouse();
          return;
        }
        const QPoint rest =
            restingPlace(parent->size(), target.size(), layoutDirection());
        if (std::abs(target.left() - rest.x()) < RestSnap)
          target.moveLeft(rest.x());
        if (std::abs(target.top() - rest.y()) < RestSnap)
          target.moveTop(rest.y());
      }
    } else {
      const QSize least = minimumSize().expandedTo(minimumSizeHint());
      if (Edges & Qt::LeftEdge)
        target.setLeft(std::min(Origin.left() + delta.x(),
                                Origin.right() - least.width()));
      if (Edges & Qt::RightEdge)
        target.setRight(std::max(Origin.right() + delta.x(),
                                 Origin.left() + least.width()));
      if (Edges & Qt::TopEdge)
        target.setTop(std::min(Origin.top() + delta.y(),
                               Origin.bottom() - least.height()));
      if (Edges & Qt::BottomEdge)
        target.setBottom(std::max(Origin.bottom() + delta.y(),
                                  Origin.top() + least.height()));
      if (!isWindow() && parentWidget()) {
        target = target.intersected(parentWidget()->rect());
        setChosenSize(target.size());
      }
    }
    if (isWindow())
      setGeometry(target);
    else
      setProperty(ViewPositionProperty, target.topLeft());
  }
  void finish() {
    Press.reset();
    const bool placed = std::exchange(Moving, false);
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
  Changed Reset, Placed;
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
    layout->setContentsMargins(16, 12, 12, 16);
    layout->setSpacing(12);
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
    ChatMenu = new QMenu(ChatsButton);
    ChatMenu->setObjectName("NeverDHarnessChatMenu");
    ChatMenu->installEventFilter(this);
    heading->addWidget(ChatsButton);
    FloatButton =
        new GlyphButton(GlyphButton::Glyph::PopOut, Appearance, title);
    FloatButton->setObjectName("NeverDHarnessFloat");
    connect(FloatButton, &QToolButton::clicked, this, [this] {
      if (Panel->isWindow())
        dockPanel();
      else
        floatPanel(QRect(Panel->mapToGlobal(QPoint{}), Panel->size()));
    });
    heading->addWidget(FloatButton);
    CloseButton = new GlyphButton(GlyphButton::Glyph::Close, Appearance, title);
    CloseButton->setObjectName("NeverDHarnessClose");
    connect(CloseButton, &QToolButton::clicked, this, [this] { hidePanel(); });
    heading->addWidget(CloseButton);
    layout->addWidget(title);
    panel->setHandle(title, [this] { resetChatPlace(); });
    panel->onPlaced([this] { saveChatPlace(); });
    panel->onDetached([this](QRect bounds) { floatPanel(bounds); });

    auto *body = new QVBoxLayout;
    body->setContentsMargins(0, 0, 4, 0);
    body->setSpacing(10);
    body->addWidget(makeCommandBar(panel));
    // An empty conversation says what the Harness does in the middle of the
    // window and offers first questions just above the composer, as VS
    // Code's chat welcomes a new conversation. It scrolls in a small window
    // rather than cut its lines.
    auto *welcomeArea = new QScrollArea(panel);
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
      auto *suggestion = new SuggestionButton(Appearance, WelcomeContent);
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
        [this](const QUrl &url) {
          if (url.scheme() == "nd-evidence" && Ready)
            invoke("evidence", {url.host()});
        },
        [this](const QString &runId) {
          if (Ready)
            invoke("execution", {runId});
        },
        [this] {
          return Appearance
                     ? Appearance->codeFont()
                     : QFontDatabase::systemFont(QFontDatabase::FixedFont);
        },
        [this](ChatTranscript::Tool action, QWidget *owner) {
          return messageButton(action, owner);
        },
        [this](ChatTranscript::Tool action, const QString &id,
               const QString &text) { messageCommand(action, id, text); },
        panel);
    body->addWidget(History, 1);
    History->hide();
    Status = new QLabel(panel);
    Status->setObjectName("NeverDHarnessStatus");
    Status->setTextFormat(Qt::PlainText);
    Status->setWordWrap(true);
    Status->hide();
    body->addWidget(Status);

    // Address and selection have their own line. The model name can shrink
    // to its sliders without taking space from the question or Send.
    auto *composer = new ComposerBox(Appearance, panel);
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
    attachments->addWidget(NoBinary);
    EditingLabel = new QLabel(composer);
    EditingLabel->setObjectName("NeverDHarnessEditing");
    EditingLabel->setTextFormat(Qt::PlainText);
    EditingLabel->setWordWrap(true);
    attachments->addWidget(EditingLabel, 1);
    CancelEdit =
        new GlyphButton(GlyphButton::Glyph::Close, Appearance, composer);
    CancelEdit->setObjectName("NeverDHarnessCancelEdit");
    connect(CancelEdit, &QToolButton::clicked, this, [this] { endEdit(); });
    attachments->addWidget(CancelEdit);
    attachments->addStretch();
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

    Prompt = new PromptEdit(composer);
    connect(Prompt, &QPlainTextEdit::textChanged, this, [this] {
      if (EditingKey.isEmpty() && ModelState == Options::Deferred &&
          !Prompt->document()->isEmpty())
        requestOptions();
      updateControls();
    });
    compose->addWidget(Prompt);
    composer->setField(Prompt);

    auto *commands = new QHBoxLayout;
    commands->setSpacing(4);
    SettingsButton =
        new GlyphButton(GlyphButton::Glyph::Settings, Appearance, composer);
    SettingsButton->setObjectName("NeverDHarnessSettings");
    ModelMenu = new QMenu(SettingsButton);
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
    EffortMenu = new QMenu(Effort);
    EffortMenu->setObjectName("NeverDHarnessEffortMenu");
    connect(Effort, &QToolButton::clicked, this, [this] {
      if (ModelState == Options::Loaded)
        showEffortMenu();
      else {
        OpenEffort = true;
        requestOptions();
      }
    });
    connect(EffortMenu, &QMenu::triggered, this, [this](QAction *action) {
      if (SessionModelControls) {
        auto overrides = SessionModel["overrides"].toObject();
        if (action->data().isValid())
          overrides["effort"] = action->data().toString();
        else
          overrides.remove("effort");
        requestChat("setSessionModel", {ActiveChat, overrides});
      } else {
        SelectedEffort = action->data().toString();
        updateModelLabels();
      }
      Prompt->setFocus(Qt::OtherFocusReason);
    });
    commands->addWidget(Effort);
    commands->addStretch();
    Meter = new ContextMeter(Appearance, composer);
    commands->addWidget(Meter);
    Send = new SendButton(Appearance, composer);
    Send->setObjectName("NeverDHarnessSend");
    connect(Send, &QPushButton::clicked, this, [this] { sendOrStop(); });
    commands->addWidget(Send);
    compose->addLayout(commands);
    body->addWidget(composer);
    layout->addLayout(body, 1);
    const auto shortcut = [this, panel](const QKeySequence &key, auto action) {
      auto *item = new QShortcut(key, panel);
      item->setContext(Qt::WidgetWithChildrenShortcut);
      connect(item, &QShortcut::activated, this, action);
    };
    shortcut(QKeySequence::New, [this] { NewButton->click(); });
    shortcut(QKeySequence::Find, [this] { showFind(); });
    shortcut(QKeySequence(Qt::Key_Escape), [this] {
      if (!CommandBar->isHidden())
        closeCommand();
      else if (!EditingKey.isEmpty())
        endEdit();
      else
        hidePanel();
    });
    return panel;
  }

  QWidget *makeCommandBar(QWidget *panel) {
    auto *row = new QWidget(panel);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    Find = new QLineEdit(row);
    Find->setObjectName("NeverDHarnessFind");
    ChatName = new QLineEdit(row);
    ChatName->setObjectName("NeverDHarnessChatName");
    layout->addWidget(Find, 1);
    layout->addWidget(ChatName, 1);
    ModelId = new QLineEdit(row);
    ModelId->setObjectName("NeverDHarnessModelId");
    layout->addWidget(ModelId, 1);
    const auto add = [&](GlyphButton::Glyph shape) {
      auto *button = new GlyphButton(shape, Appearance, row);
      layout->addWidget(button);
      return button;
    };
    Previous = add(GlyphButton::Glyph::Previous);
    Next = add(GlyphButton::Glyph::Next);
    ApplyName = add(GlyphButton::Glyph::Check);
    CloseCommand = add(GlyphButton::Glyph::Close);
    connect(Find, &QLineEdit::textChanged, this, [this] { findMatch(false); });
    connect(Find, &QLineEdit::returnPressed, this, [this] {
      findMatch(QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier));
    });
    connect(Previous, &QToolButton::clicked, this, [this] { findMatch(true); });
    connect(Next, &QToolButton::clicked, this, [this] { findMatch(false); });
    connect(ChatName, &QLineEdit::returnPressed, ApplyName,
            &QToolButton::click);
    connect(ChatName, &QLineEdit::textChanged, this,
            [this] { updateControls(); });
    connect(ModelId, &QLineEdit::returnPressed, ApplyName, &QToolButton::click);
    connect(ModelId, &QLineEdit::textChanged, this,
            [this] { updateControls(); });
    connect(ApplyName, &QToolButton::clicked, this, [this] {
      if (ModelId->isVisible())
        setChatModel(ModelId->text().trimmed());
      else
        requestChat("renameChat", {ActiveChat, ChatName->text().trimmed()});
    });
    connect(CloseCommand, &QToolButton::clicked, this,
            [this] { closeCommand(); });
    row->hide();
    CommandBar = row;
    return row;
  }

  void findMatch(bool previous) {
    const auto text = Find->text();
    const bool found = History->findText(text, previous);
    Find->setAccessibleDescription(found ? QString{} : tr("No matches"));
    Previous->setEnabled(found && !text.isEmpty());
    Next->setEnabled(Previous->isEnabled());
    Find->setToolTip(Find->accessibleDescription());
  }

  enum class Command { Find, Rename, Model };
  static void hint(QAbstractButton *button, const QString &label) {
    button->setToolTip(label);
    button->setAccessibleName(label);
  }

  void showCommand(Command command) {
    const bool search = command == Command::Find;
    const bool model = command == Command::Model;
    Find->setVisible(search);
    Previous->setVisible(search);
    Next->setVisible(search);
    ApplyName->setVisible(!search);
    ChatName->setVisible(command == Command::Rename);
    ModelId->setVisible(model);
    hint(ApplyName, model ? tr("Use for this chat") : tr("Rename chat"));
    if (!search) {
      Find->clear();
      if (model)
        ModelId->setText(ModelOptions["model"].toString());
      else
        ChatName->setText(ActiveTitle);
    } else if (Find->text().isEmpty()) {
      findMatch(false);
    }
    CommandBar->show();
    updateControls();
    auto *field = search ? Find : model ? ModelId : ChatName;
    field->setFocus(Qt::ShortcutFocusReason);
    field->selectAll();
  }

  void showFind() {
    if (!History->empty() && PendingChat.isEmpty() &&
        (CommandBar->isHidden() || !Find->isHidden()))
      showCommand(Command::Find);
  }

  void closeCommand() {
    if (PendingChat == "renameChat" || PendingChat == "setSessionModel")
      return;
    Find->clear();
    CommandBar->hide();
    updateControls();
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  using Tool = ChatTranscript::Tool;
  QToolButton *messageButton(Tool action, QWidget *owner) {
    using Glyph = GlyphButton::Glyph;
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

  // A draft never leaves this panel until the user sends it. Keep cursor,
  // selection, attachment choice and local effort with its own conversation.
  struct Draft {
    QString Text;
    int Anchor = 0;
    int Position = 0;
    bool Attach = true;
    std::optional<QString> Effort;
  };

  Draft draft() const {
    const auto cursor = Prompt->textCursor();
    return {Prompt->toPlainText(), cursor.anchor(), cursor.position(),
            IncludeContext->isChecked(), SelectedEffort};
  }

  void restoreDraft(const Draft &saved) {
    SelectedEffort = saved.Effort;
    updateModelLabels();
    IncludeContext->setChecked(saved.Attach);
    Prompt->setPlainText(saved.Text);
    auto cursor = Prompt->textCursor();
    cursor.setPosition(saved.Anchor);
    cursor.setPosition(saved.Position, QTextCursor::KeepAnchor);
    Prompt->setTextCursor(cursor);
    Prompt->setFocus(Qt::ShortcutFocusReason);
  }

  void updatePromptHint() {
    Prompt->setPlaceholderText(EditingKey.isEmpty()
                                   ? tr("Ask about this function…")
                                   : tr("Edit message"));
    Prompt->setToolTip(EditingKey.isEmpty()
                           ? tr("Enter to send · Shift+Enter for a new line")
                           : tr("Enter to save · Esc to cancel"));
  }

  void messageCommand(Tool action, const QString &id, const QString &source) {
    if (action == Tool::Copy) {
      QGuiApplication::clipboard()->setText(source);
      return;
    }
    if (!EditingKey.isEmpty() || !PendingChat.isEmpty() || Running)
      return;
    if (!CommandBar->isHidden())
      closeCommand();
    if (action == Tool::Edit) {
      if (!ChatControls || id.isEmpty())
        return;
      BeforeEdit = draft();
      EditingKey = id;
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
    if (EditingKey.isEmpty() || !PendingChat.isEmpty())
      return;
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
    TeachingDone->setAutoDefault(false);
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
      LauncherAction->setText(tr("Show Ask Harness button"));
    updateTitle();
    hint(NewButton, tr("New chat"));
    NewButton->setToolTip(
        NewButton->accessibleName() + "  ·  " +
        QKeySequence(QKeySequence::New).toString(QKeySequence::NativeText));
    hint(ChatsButton, tr("Chat history"));
    hint(Previous, tr("Previous match"));
    hint(Next, tr("Next match"));
    hint(ApplyName,
         ModelId->isVisible() ? tr("Use for this chat") : tr("Rename chat"));
    hint(CloseCommand, tr("Close (Esc)"));
    hint(CancelEdit, tr("Cancel edit"));
    EditingLabel->setText(tr("Editing · Save without sending"));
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
    updateFloatButton();
    CloseButton->setToolTip(tr("Close (Esc)"));
    CloseButton->setAccessibleName(tr("Close the conversation"));
    Panel->findChild<QWidget *>("NeverDHarnessTitleBar")
        ->setToolTip(tr("Drag to move · Double-click to put it back"));
    updatePromptHint();
    NoBinary->setText(tr("Open a binary to ask about its analysis."));
    IncludeContext->setToolTip(tr("Attach current selection"));
    IncludeContext->setAccessibleName(IncludeContext->toolTip());
    WelcomeTitle->setText(tr("Ask about the code you are reading"));
    WelcomeText->setText(tr(
        "NeverD Harness reads this analysis through the workbench and answers "
        "with evidence you can open. It proposes changes; it never makes "
        "them on its own."));
    const QString suggestions[SuggestionCount] = {
        tr("Explain what this function does"),
        tr("Who calls this function, and with what arguments?"),
        tr("Suggest names and types for its variables")};
    for (int index = 0; index < SuggestionCount; ++index) {
      Suggestions[index]->setText(suggestions[index]);
      Suggestions[index]->setToolTip(suggestions[index]);
    }
    TeachingTitle->setText(tr("Ask NeverD Harness"));
    TeachingText->setText(
        tr("Ask about the function you are reading. Drag the button or the "
           "conversation's title to move them; %1 opens the conversation.")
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
    if (object == ChatMenu && HistoryControls && ChatMenu->isVisible()) {
      // QMenu can activate the row on a right release. Consume the whole
      // gesture so deleting another chat never switches away from this one.
      if (event->type() == QEvent::MouseButtonPress ||
          event->type() == QEvent::MouseButtonRelease) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::RightButton) {
          if (event->type() == QEvent::MouseButtonRelease)
            showChatActions(ChatMenu->actionAt(mouse->pos()),
                            mouse->globalPosition().toPoint());
          return true;
        }
      }
      if (event->type() == QEvent::ContextMenu) {
        const auto *menu = static_cast<QContextMenuEvent *>(event);
        if (menu->reason() == QContextMenuEvent::Mouse)
          showChatActions(ChatMenu->actionAt(menu->pos()), menu->globalPos());
        else if (auto *item = ChatMenu->activeAction())
          showChatActions(item, ChatMenu->mapToGlobal(
                                    ChatMenu->actionGeometry(item).center()));
        return true;
      }
    }
    if (object == Title && (event->type() == QEvent::Resize ||
                            event->type() == QEvent::FontChange))
      updateTitle();
    if (object == Panel.data() && event->type() == QEvent::Close &&
        Panel->isWindow()) {
      // The host owns the mount. A window-manager close is still Hide.
      event->ignore();
      hidePanel();
      return true;
    }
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
      int room = Welcome->height() - margins.top() - margins.bottom() -
                 (SuggestionCount - 1) * gap;
      for (auto *suggestion : Suggestions)
        room -= suggestion->sizeHint().height();
      room -= WelcomeTitle->heightForWidth(width) + gap;
      WelcomeTitle->setVisible(room >= 0);
      room -= WelcomeText->heightForWidth(width) + gap;
      WelcomeText->setVisible(room >= 0);
      WelcomeMark->setVisible(room >= WelcomeMarkSize + gap);
    } else if (object == Prompt) {
      switch (event->type()) {
      case QEvent::InputMethod:
        PromptComposing =
            !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
        break;
      case QEvent::KeyPress: {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (PromptComposing ||
            (key->key() != Qt::Key_Return && key->key() != Qt::Key_Enter) ||
            (key->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier)
          break;
        event->accept();
        if (!Running && !key->isAutoRepeat())
          sendOrStop();
        return true;
      }
      case QEvent::FocusOut:
        PromptComposing = false;
        break;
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

  void updateFloatButton() {
    const bool floating = Panel->isWindow();
    FloatButton->setGlyph(floating ? GlyphButton::Glyph::Dock
                                   : GlyphButton::Glyph::PopOut);
    const auto label = floating ? tr("Return chat to the workbench")
                                : tr("Open chat in a separate window");
    FloatButton->setToolTip(label);
    FloatButton->setAccessibleName(label);
    updateTitle();
  }

  // The same mounted view and worker survive both transitions. The
  // workbench-relative size and position are separate from screen geometry.
  void floatPanel(QRect bounds, const QByteArray &geometry = {}) {
    const bool show = Panel->isVisible();
    // Keep the styled background in both roles. Enabling translucency on
    // an already shown card suppresses that fill even after docking again.
    Panel->setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
    if (!geometry.isEmpty()) {
      if (!Panel->restoreGeometry(geometry))
        return dockPanel();
    } else {
      Panel->setGeometry(bounds);
    }
    updateFloatButton();
    if (show) {
      Panel->show();
      Panel->raise();
      Panel->activateWindow();
      Prompt->setFocus();
      saveChatPlace();
    }
  }
  void dockPanel() {
    QSettings().remove(ChatWindowKey);
    const bool show = Panel->isVisible();
    Panel->setWindowFlags(Qt::Widget);
    updateFloatButton();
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
    if (focus) {
      if (Panel->isWindow())
        Panel->activateWindow();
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
           "Plugins → NeverD Harness → Show Ask Harness button.")
            .arg(shortcut),
        QMessageBox::Ok, Ball->parentWidget());
    hint->setObjectName("NeverDHarnessLauncherHint");
    hint->setAttribute(Qt::WA_DeleteOnClose);
    hint->open();
  }

  void updateTitle() {
    const QString brand = tr("NeverD Harness");
    auto name = ActiveTitle;
    if (name.isEmpty() && ActiveNumber > 1)
      name = tr("New chat %1").arg(ActiveNumber);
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

  void requestChat(const QString &action, const QJsonArray &args = {}) {
    if (!ChatControls || !Ready || !HasProject || Running ||
        !PendingChat.isEmpty())
      return;
    PendingChat = action;
    updateControls();
    if (!invoke(action, args))
      disconnected(tr("Could not initialize NeverD Harness CLI."), true);
  }

  void confirmRemoval(const QJsonArray &ids,
                      const std::optional<QString> &name = std::nullopt) {
    const bool clear = !name;
    const auto title = clear ? tr("Clear chat history?") : tr("Delete chat?");
    const auto text =
        clear ? tr("All chats for this file, including pinned chats and "
                   "drafts, will be deleted. This cannot be undone.")
              : tr("“%1” and its draft will be deleted. This cannot be undone.")
                    .arg(*name);
    auto *box = new QMessageBox(QMessageBox::NoIcon, title, {},
                                QMessageBox::NoButton, Panel);
    box->setOption(QMessageBox::Option::DontUseNativeDialog);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setObjectName("NeverDHarnessConfirmRemoval");
    box->setTextFormat(Qt::PlainText);
    box->setText(text);
    auto *cancel = box->addButton(tr("Cancel"), QMessageBox::RejectRole);
    auto *remove =
        box->addButton(clear ? tr("Clear history") : tr("Delete chat"),
                       QMessageBox::DestructiveRole);
    remove->setObjectName("NeverDHarnessConfirmDelete");
    box->setDefaultButton(cancel);
    box->setEscapeButton(cancel);
    connect(box, &QMessageBox::buttonClicked, this,
            [this, remove, ids, clear, chat = ActiveChat,
             binding = Binding](QAbstractButton *button) {
              if (button != remove || !HistoryControls || chat != ActiveChat ||
                  binding != Binding)
                return;
              if (clear)
                requestChat("clearChats", {chat, ids});
              else
                requestChat("deleteChat", {chat, ids.first()});
            });
    box->open();
  }

  void showChatActions(QAction *row, const QPoint &where) {
    if (!row || !row->objectName().startsWith("NeverDHarnessSession:"))
      return;
    const auto id = row->data().toString();
    const auto name = row->property("chatName").toString();
    ChatMenu->close();
    auto *menu = new QMenu(ChatsButton);
    menu->setObjectName("NeverDHarnessChatActions");
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    auto *remove = menu->addAction(tr("Delete chat…"), this, [this, id, name] {
      confirmRemoval({id}, name);
    });
    remove->setObjectName("NeverDHarnessDeleteChat");
    menu->popup(where);
  }

  void showChats(const QJsonArray &items, bool pinned) {
    if (!Panel->isVisible())
      return;
    ChatMenu->clear();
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
      auto *rename = ChatMenu->addAction(tr("Rename chat"));
      rename->setObjectName("NeverDHarnessRenameChat");
      connect(rename, &QAction::triggered, this,
              [this] { showCommand(Command::Rename); });
      auto *pin =
          ChatMenu->addAction(pinned ? tr("Unpin chat") : tr("Pin chat"));
      pin->setObjectName("NeverDHarnessPinChat");
      connect(pin, &QAction::triggered, this, [this, pinned] {
        requestChat("pinChat", {ActiveChat, !pinned});
      });
    }
    if (!History->empty()) {
      ChatMenu->addSeparator();
      auto *search = ChatMenu->addAction(
          tr("Find in chat") + "\t" +
          QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText));
      connect(search, &QAction::triggered, this, [this] { showFind(); });
      auto *copy = ChatMenu->addAction(tr("Copy chat as Markdown"));
      copy->setObjectName("NeverDHarnessCopyChat");
      connect(copy, &QAction::triggered, this, [this] {
        QGuiApplication::clipboard()->setText(History->markdown());
      });
    }
    if (HistoryControls && !ids.isEmpty()) {
      ChatMenu->addSeparator();
      auto *clear = ChatMenu->addAction(tr("Clear chat history…"), this,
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

  void receiveChats(const QJsonObject &message) {
    if (message["action"] != PendingChat || PendingChat.isEmpty())
      return;
    const auto action = std::exchange(PendingChat, {});
    const auto next = message["active"].toString();
    if (next != ActiveChat) {
      Drafts.insert(ActiveChat, draft());
      ActiveChat = next;
      if (!CommandBar->isHidden())
        closeCommand();
      restoreDraft(Drafts.take(ActiveChat));
      History->scrollToTail();
    } else if (action == "editMessage") {
      endEdit();
    } else if (action == "renameChat") {
      closeCommand();
    }
    const auto items = message["items"].toArray();
    if (action == "deleteChat" || action == "clearChats") {
      // The active chat may have just changed and stashed its old draft.
      QSet<QString> retained;
      for (const auto &item : items)
        retained.insert(item.toObject()["id"].toString());
      Drafts.removeIf(
          [&](const auto &entry) { return !retained.contains(entry.key()); });
      Meter->hide();
    }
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
    if (action == "listChats")
      showChats(items, pinned);
    else
      setStatus({});
  }

  void updateContext(const QJsonObject &context) {
    const bool wasLoaded = HasProject;
    HasProject = context.value("loaded").toBool();
    const auto function = context.value("function_address").toString();
    const auto address = context.value("address").toString();
    // The composer's chip names what a question takes along; without a
    // binary, a line in its place says to open one.
    IncludeContext->setText(
        !function.isEmpty()  ? tr("Current function · %1").arg(function)
        : !address.isEmpty() ? tr("Current address · %1").arg(address)
                             : tr("Current workbench project"));
    IncludeContext->setAccessibleDescription(IncludeContext->text());
    Ball->setSubject(HasProject ? (!function.isEmpty() ? function : address)
                                : QString());
    updateControls();
    if (!wasLoaded && HasProject && Panel->isVisible())
      openConversation(context);
    maybeTeach();
  }

  void showConversation(bool hasMessages) {
    Welcome->setVisible(!hasMessages);
    History->setVisible(hasMessages);
  }

  static QString effortLabel(const QString &key) {
    if (key == "off")
      return tr("Off");
    if (key == "low")
      return tr("Low");
    if (key == "medium")
      return tr("Medium");
    if (key == "high")
      return tr("High");
    if (key == "xhigh")
      return tr("Extra high");
    if (key == "max")
      return tr("Maximum");
    return tr("Auto");
  }

  QString currentEffort() const {
    return SelectedEffort.value_or(ModelOptions.value("effort").toString());
  }

  void updateModelLabels() {
    const auto model = ModelOptions.value("model").toString();
    SettingsButton->setText(model.isEmpty() ? tr("Model settings…") : model);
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
    auto *choose =
        ModelMenu->addAction(tr("Set model for this chat…"), this,
                             [this] { showCommand(Command::Model); });
    choose->setObjectName("NeverDHarnessSetChatModel");
    ModelMenu->addSeparator();
    ModelMenu->addAction(tr("Global model settings…"), this,
                         &FloatingChat::openGlobalSettings);
    const auto box = ModelMenu->sizeHint();
    const int x = SettingsButton->layoutDirection() == Qt::RightToLeft
                      ? SettingsButton->width() - box.width()
                      : 0;
    ModelMenu->popup(SettingsButton->mapToGlobal(QPoint(x, -box.height() - 4)));
  }

  void showEffortMenu() {
    if (!Effort->isVisible() || !Effort->isEnabled())
      return;
    EffortMenu->clear();
    for (const auto &entry : ModelOptions.value("levels").toArray()) {
      const auto level = entry.toString();
      auto *choice = EffortMenu->addAction(effortLabel(level));
      choice->setData(level);
      choice->setCheckable(true);
      choice->setChecked(level == currentEffort());
    }
    if (SessionModelControls &&
        SessionModel["overrides"].toObject().contains("effort")) {
      EffortMenu->addSeparator();
      auto *follow = EffortMenu->addAction(
          tr("Follow global · %1")
              .arg(effortLabel(SessionModel["globalEffort"].toString())));
      follow->setObjectName("NeverDHarnessFollowEffort");
    }
    if (EffortMenu->isEmpty())
      return;
    EffortMenu->setMinimumWidth(std::max(
        Effort->width(),
        EffortMenu->fontMetrics().horizontalAdvance(tr("Reasoning effort")) +
            2 * EffortMenu->style()->pixelMetric(QStyle::PM_SmallIconSize)));
    const auto box = EffortMenu->sizeHint();
    const int x = Effort->layoutDirection() == Qt::RightToLeft
                      ? Effort->width() - box.width()
                      : 0;
    EffortMenu->popup(Effort->mapToGlobal(QPoint(x, -box.height() - 4)));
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
    updateControls();
    if (std::exchange(OpenModel, false) && SettingsButton->isVisible())
      showModelMenu();
    if (std::exchange(OpenEffort, false))
      showEffortMenu();
  }

  void updateControls() {
    if (!Panel)
      return;
    const bool editing = !EditingKey.isEmpty();
    const bool renaming = !CommandBar->isHidden() && Find->isHidden();
    const bool pending = !PendingChat.isEmpty();
    const bool idle = !Running && !pending && !editing && !renaming;
    for (auto *suggestion : Suggestions)
      suggestion->setEnabled(HasProject && idle);
    for (auto *command : {NewButton, ChatsButton}) {
      command->setVisible(!Ready || ChatControls);
      command->setEnabled(idle && ChatControls && Ready && HasProject);
    }
    ChatName->setReadOnly(pending);
    ModelId->setReadOnly(pending);
    ApplyName->setEnabled(!pending &&
                          !(ModelId->isHidden() ? ChatName : ModelId)
                               ->text()
                               .trimmed()
                               .isEmpty());
    History->setCommandsEnabled(idle);
    Prompt->setReadOnly(pending);
    IncludeContext->setVisible(!editing && HasProject);
    NoBinary->setVisible(!editing && !HasProject);
    EditingLabel->setVisible(editing);
    CancelEdit->setVisible(editing);
    CancelEdit->setEnabled(!pending);
    if (Transfer)
      Transfer->setVisible(!editing);
    SettingsButton->setEnabled(idle);
    Effort->setEnabled(idle);
    if (!idle && EffortMenu->isVisible())
      EffortMenu->close();
    Send->setAction(Running, editing);
    Send->setText(Running ? tr("Stop") : editing ? tr("Save") : tr("Send"));
    Send->setToolTip(Running ? tr("Stop the current response")
                             : Prompt->toolTip());
    Send->setEnabled(Running || (!pending && !renaming && HasProject &&
                                 (!editing || (ChatControls && Ready)) &&
                                 !Prompt->toPlainText().trimmed().isEmpty()));
    Ball->setBusy(Running);
  }

  void setStatus(const QString &text) {
    if (Panel) {
      Status->setText(text);
      Status->setVisible(!text.isEmpty());
    }
  }

  bool invoke(const QString &method, const QJsonArray &args = {}) {
    return Process.send(harness::wire::invoke(++RequestId, method, args));
  }

  void sendOrStop() {
    if (!Send->isEnabled())
      return;
    if (!EditingKey.isEmpty()) {
      requestChat("editMessage",
                  {ActiveChat, EditingKey, Prompt->toPlainText()});
      return;
    }
    if (Running) {
      if (!Pending.isEmpty()) {
        Pending = {};
        Running = false;
        setStatus(Ready ? QString{} : tr("Loading saved conversation…"));
        updateControls();
      } else if (Ready) {
        invoke("stop");
      }
      return;
    }
    auto context = Host.captureContext();
    const auto text = Prompt->toPlainText().trimmed();
    if (!context.value("loaded").toBool() || text.isEmpty())
      return;
    if (!IncludeContext->isChecked()) {
      context.remove("address");
      context.remove("function_address");
      context.remove("selection_text");
    }
    if (AwaitingSettings)
      settingsReturned();
    Pending = {{"text", text}, {"context", context}};
    Running = true;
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
    for (const auto *field :
         {"loaded", "epoch", "project_id", "input_path", "project_path"})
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
      Pending = {};
      Running = false;
      setStatus(error);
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
    QJsonArray arguments{request.value("text"), request.value("context")};
    if (SelectedEffort) {
      if (!ModelOptions.value("levels").toArray().contains(*SelectedEffort)) {
        // Settings changed between the preview and the binding. Let the
        // user choose again rather than sending with a different policy.
        SelectedEffort.reset();
        Running = false;
        updateModelLabels();
        updateControls();
        setStatus(tr("The model changed. Choose the reasoning effort again."));
        return;
      }
      arguments.append(*SelectedEffort);
    }
    if (!invoke("send", arguments)) {
      disconnected(tr("The question could not be delivered."), true);
      return;
    }
    showConversation(true);
    Prompt->clear();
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
      HistoryControls = message.value("historyControls").toBool();
      SessionModelControls = message.value("sessionModelControls").toBool();
      ActiveChat = message.value("session").toString();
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
    } else if (type == "chats") {
      receiveChats(message);
    } else if (type == "model_options") {
      receiveOptions(message);
    } else if (type == "analysis_ready") {
      AnalysisReady = true;
      if (ModelState != Options::Unavailable)
        receiveOptions(message);
      if (!Pending.isEmpty())
        submit();
    } else if (type == "messages") {
      History->replaceTail(message.value("from").toInteger(-1),
                           message.value("entries").toArray());
      showConversation(!History->empty());
    } else if (type == "execution") {
      History->updateExecution(message.value("runId").toString(),
                               message.value("from").toInteger(-1),
                               message.value("rows").toArray());
    } else if (type == "error" && message.value("fatal").toBool()) {
      disconnected(message.value("text").toString(), true);
    } else if (type == "response" && message.contains("error")) {
      PendingChat.clear();
      updateControls();
      setStatus(message.value("error").toString());
    } else if (type == "state" || type == "error") {
      if (type == "error")
        PendingChat.clear();
      if (!Pending.isEmpty()) {
        if (type == "state")
          return;
        if (Ready && !message.value("fatal").toBool()) {
          setStatus(message.value("text").toString());
          return;
        }
        Pending = {};
      }
      if (Running && !message.value("running").toBool() && !Panel->isVisible())
        Ball->setUnread(true);
      Running = message.value("running").toBool();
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
      updateControls();
    } else if (type == "navigate") {
      auto binding = Binding;
      binding["revision"] = message.value("revision").toString();
      if (binding["revision"].toString().isEmpty() ||
          !Host.navigate(message.value("address").toString(), binding))
        setStatus(tr("The evidence belongs to a closed analysis session."));
    }
  }

  void disconnected(const QString &text, bool replaceStatus = false) {
    Process.close();
    const bool wasRunning = Running;
    Running = Ready = AnalysisReady = false;
    ChatControls = HistoryControls = SessionModelControls = false;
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
      Meter->hide();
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
  QLineEdit *ModelId = nullptr;
  QJsonObject SessionModel;
  bool SessionModelControls = false;
  bool OpenModel = false;
  GlyphButton *Effort = nullptr;
  QMenu *EffortMenu = nullptr;
  ContextMeter *Meter = nullptr;
  GlyphButton *NewButton = nullptr;
  GlyphButton *ChatsButton = nullptr;
  QMenu *ChatMenu = nullptr;
  QWidget *CommandBar = nullptr;
  QLineEdit *Find = nullptr;
  QLineEdit *ChatName = nullptr;
  GlyphButton *Previous = nullptr;
  GlyphButton *Next = nullptr;
  GlyphButton *ApplyName = nullptr;
  GlyphButton *CloseCommand = nullptr;
  GlyphButton *FloatButton = nullptr;
  GlyphButton *CloseButton = nullptr;
  ChatTranscript *History = nullptr;
  QPlainTextEdit *Prompt = nullptr;
  ContextChip *IncludeContext = nullptr;
  QLabel *NoBinary = nullptr;
  QLabel *EditingLabel = nullptr;
  GlyphButton *CancelEdit = nullptr;
  bool ChatControls = false;
  bool HistoryControls = false;
  QString ActiveChat, ActiveTitle, PendingChat, EditingKey;
  int ActiveNumber = 1;
  Draft BeforeEdit;
  QHash<QString, Draft> Drafts;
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
  bool Ready = false;
  bool AnalysisReady = false;
  bool Running = false;
  bool PromptComposing = false;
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

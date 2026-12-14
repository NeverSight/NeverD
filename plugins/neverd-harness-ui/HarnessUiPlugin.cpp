//===- HarnessUiPlugin.cpp - Floating Harness conversation --------------------===//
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
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QCursor>
#include <QEvent>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QLinearGradient>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QStyleHints>
#include <QTextBlock>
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
constexpr auto LauncherHintKey = "guiPlugins/neverd.harness-ui/launcherHintShown";
constexpr auto LauncherOffsetKey = "guiPlugins/neverd.harness-ui/launcherOffset";
constexpr auto LauncherDockedKey = "guiPlugins/neverd.harness-ui/launcherDocked";
constexpr auto ChatPlaceKey = "guiPlugins/neverd.harness-ui/chatPlace";
constexpr auto ChatSizeKey = "guiPlugins/neverd.harness-ui/chatSize";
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
    if (is("Input"))
      return palette.color(QPalette::Base);
    if (is("ToolBarHoverBorder") || is("ButtonHoverBorder"))
      return Qt::transparent;
    if (is("ToolButtonChecked"))
      return palette.color(QPalette::Midlight);
    if (is("ToolButtonCheckedText"))
      return palette.color(QPalette::ButtonText);
    return palette.color(QPalette::Text);
  }

private:
  const AppearanceContext *Appearance;
};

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
  const QString promptFont =
      QStringLiteral("normal %1px \"%2\"")
          .arg(qRound(pixels * 1.10))
          .arg(prose.family());
  const bool graphite = color("ButtonHoverBorder").alpha() == 0 &&
                        color("Text").lightnessF() > 0.5;
  const auto surface = graphite ? color("Menu").darker(132) : color("Menu");
  const auto bubble = graphite ? color("Input") : color("Button");
  return QStringLiteral(R"css(
QFrame#NeverDHarnessChat, QFrame#NeverDHarnessTeaching {
  background: %1; border: 1px solid %2; border-radius: %3px;
}
QLabel#NeverDHarnessStatus, QLabel#NeverDHarnessSpeaker, QLabel#NeverDHarnessNoBinary,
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
  background: %13; border: 1px solid %9; border-radius: %3px;
}
QTextBrowser#NeverDHarnessMessageText {
  background: transparent; border: none; padding: 0; font: %10;
}
QTreeWidget#NeverDHarnessExecutionRows { border: none; }
QLabel#NeverDHarnessWelcomeText { color: %4; }
QPlainTextEdit#NeverDHarnessPrompt { font: %10; border: none; padding: 0; }
QPushButton#NeverDHarnessTeachingDone { border-radius: 8px; padding: 4px 12px; }
)css")
      .arg(surface.name(QColor::HexArgb), hex("FloatingWindowBorder"),
           QString::number(CardRadius), hex("SecondaryText"),
           bubble.name(QColor::HexArgb),
           QString::number(BubbleBorderWidth), hex("ToolBarHover"),
           hex("Focus"), hex("Border"))
      .arg(promptFont, QString::number(qRound(pixels * 1.16)),
           QString::number(qRound(pixels * 0.94)), hex("Menu"));
}

/// The Harness's mark in a 16-unit box: a speech bubble with a spark, its
/// outline \p stroke units wide.
void paintHarnessMark(QPainter &painter, const QRectF &box, const QColor &color,
                      qreal stroke = 1.5) {
  painter.save();
  painter.translate(box.topLeft());
  painter.scale(box.width() / 16.0, box.height() / 16.0);
  painter.setPen(
      QPen(color, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  painter.setBrush(Qt::NoBrush);
  QPainterPath bubble;
  bubble.moveTo(4, 4);
  bubble.lineTo(8.5, 4);
  bubble.quadTo(11.5, 4, 11.5, 7);
  bubble.lineTo(11.5, 9.5);
  bubble.quadTo(11.5, 12, 9, 12);
  bubble.lineTo(6.5, 12);
  bubble.lineTo(3.8, 14.5);
  bubble.lineTo(4.1, 12);
  bubble.quadTo(1.5, 12, 1.5, 9.5);
  bubble.lineTo(1.5, 6.5);
  bubble.quadTo(1.5, 4, 4, 4);
  bubble.closeSubpath();
  painter.drawPath(bubble);
  QPainterPath spark;
  spark.moveTo(13.2, 0.3);
  spark.quadTo(13.6, 2.7, 16, 3.1);
  spark.quadTo(13.6, 3.5, 13.2, 5.9);
  spark.quadTo(12.8, 3.5, 10.4, 3.1);
  spark.quadTo(12.8, 2.7, 13.2, 0.3);
  painter.setPen(Qt::NoPen);
  painter.setBrush(color);
  painter.drawPath(spark);
  for (const qreal x : {4.3, 6.5, 8.7})
    painter.drawEllipse(QPointF(x, 8), 0.95, 0.95);
  painter.restore();
}

/// Both the launcher and the welcome page use the same two-tone disc.
void paintDisc(QPainter &painter, const QRectF &box, const Colors &color) {
  const bool contrast = color("ButtonHoverBorder").alpha() > 0;
  QLinearGradient fill(box.topLeft(), box.bottomRight());
  fill.setColorAt(0, color("Accent").lighter(115));
  fill.setColorAt(1, color("ButtonPrimary").darker(112));
  painter.setPen(contrast ? QPen(color("ButtonPrimaryBorder"), 1)
                          : QPen(Qt::NoPen));
  painter.setBrush(contrast ? QBrush(color("ButtonPrimary")) : QBrush(fill));
  painter.drawEllipse(box);
}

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

/// The Harness entry at the workbench's corner: an accent "Ask Harness" button,
/// or only its mark while docked at the side.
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
    QFont bold = font();
    bold.setWeight(QFont::DemiBold);
    const int text = QFontMetrics(bold).horizontalAdvance(label());
    return {height + MarkGap + text + 14, height};
  }
  QSize minimumSizeHint() const override { return sizeHint(); }

protected:
  // A click asks for the conversation; whether it opens decides the state.
  void nextCheckState() override {}
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF outline = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
    const qreal radius = outline.height() / 2;
    const bool hover = underMouse() || isDown();
    const bool open = isChecked();
    const bool contrast = Color("ButtonHoverBorder").alpha() > 0;
    QColor face = open && contrast ? Color("ToolButtonChecked")
                  : hover          ? Color("ToolBarHover")
                  : open           ? Color("Button")
                                   : Color("Menu");
    if (isDown())
      face = face.darker(112);
    const QColor ink = Color(open && contrast ? "ToolButtonCheckedText" : "Text");
    if (hasFocus() && FocusByKeyboard) {
      painter.setPen(QPen(Color("Focus"), 1.5));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75),
                              radius + 0.75, radius + 0.75);
    }
    painter.setPen(QPen(Color(hover && contrast ? "ButtonHoverBorder"
                              : open || hover   ? "Accent"
                                                : "FloatingWindowBorder"), 1));
    painter.setBrush(face);
    painter.drawRoundedRect(outline.adjusted(1, 1, -1, -1), radius - 1,
                            radius - 1);
    const bool mirrored = layoutDirection() == Qt::RightToLeft;
    const QPointF center(Docked     ? outline.center().x()
                         : mirrored ? outline.right() - radius
                                    : outline.left() + radius,
                         outline.center().y());
    const qreal discRadius = radius - (Docked ? 1.5 : 4);
    paintDisc(painter, QRectF(center.x() - discRadius, center.y() - discRadius,
                             2 * discRadius, 2 * discRadius), Color);
    const QRectF mark(center.x() - MarkSize / 2.0,
                      center.y() - MarkSize / 2.0, MarkSize, MarkSize);
    if (Busy)
      paintSpinner(painter, mark, Color("ButtonPrimaryText"), Angle);
    else
      paintHarnessMark(painter, mark, Color("ButtonPrimaryText"), 1.3);
    if (!Docked) {
      QFont bold = font();
      bold.setWeight(QFont::DemiBold);
      painter.setFont(bold);
      painter.setPen(ink);
      const QRectF text =
          mirrored
              ? QRectF(outline.left(), outline.top(),
                       mark.left() - MarkGap - outline.left(), outline.height())
              : QRectF(mark.right() + MarkGap, outline.top(),
                       outline.right() - mark.right() - MarkGap,
                       outline.height());
      painter.drawText(
          text, Qt::AlignVCenter | (mirrored ? Qt::AlignRight : Qt::AlignLeft),
          label());
    }
    if (Unread) {
      const QPointF badge(mirrored ? outline.left() + radius * 0.55
                                   : outline.right() - radius * 0.55,
                          outline.top() + radius * 0.55);
      painter.setPen(QPen(face, 1.5));
      painter.setBrush(ink);
      painter.drawEllipse(badge, 3.5, 3.5);
    }
  }
  void focusInEvent(QFocusEvent *event) override {
    FocusByKeyboard = event->reason() != Qt::MouseFocusReason;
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
  static constexpr int MarkSize = 19;
  static constexpr int MarkGap = 12;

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

/// A borderless tool button that draws one of the conversation's glyphs in
/// the text color, with the workbench's tool hover behind it.
class GlyphButton final : public QToolButton {
public:
  enum class Glyph { Close, Settings };
  GlyphButton(Glyph glyph, const AppearanceContext *appearance, QWidget *parent)
      : QToolButton(parent), Shape(glyph), Color(appearance) {
    setAutoRaise(true);
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
  }
  QSize sizeHint() const override {
    const int side = std::max(24, fontMetrics().height() + 8);
    return {side, side};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF face = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    if (underMouse() || isDown()) {
      painter.setPen(QPen(Color("ToolBarHoverBorder"), 1));
      painter.setBrush(Color("ToolBarHover"));
      painter.drawRoundedRect(face, ToolRadius, ToolRadius);
    }
    if (hasFocus()) {
      painter.setPen(QPen(Color("Focus"), 1));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(face, ToolRadius, ToolRadius);
    }
    const QColor ink = Color(isEnabled() ? "Text" : "DisabledText");
    painter.translate(face.center());
    painter.setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (Shape == Glyph::Close) {
      painter.drawLine(QPointF(-4, -4), QPointF(4, 4));
      painter.drawLine(QPointF(4, -4), QPointF(-4, 4));
      return;
    }
    // Settings: three sliders, as the workbench's options glyph shows them.
    for (const auto &[y, knob] :
         {std::pair{-4.5, 2.5}, std::pair{0.0, -2.5}, std::pair{4.5, 1.0}}) {
      painter.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap));
      painter.drawLine(QPointF(-6, y), QPointF(6, y));
      painter.setPen(QPen(ink, 1.2));
      painter.setBrush(Color("Menu"));
      painter.drawEllipse(QPointF(knob, y), 1.8, 1.8);
    }
  }

private:
  Glyph Shape;
  Colors Color;
};

/// A thin outline that shows on the panel and on the input fill alike: a
/// tenth of white in a dark theme and of black in a light one, as VS Code
/// outlines a chat input's attachments and suggested prompts
/// (chat.requestBorder), and the theme's border in a high contrast theme.
QColor hairline(const Colors &color) {
  if (color("ButtonHoverBorder").alpha() > 0)
    return color("Border");
  const bool dark = color("Text").lightnessF() > 0.5;
  constexpr int Tenth = 26;
  return dark ? QColor(255, 255, 255, Tenth) : QColor(0, 0, 0, Tenth);
}

/// The fill of a chip on the input fill under the pointer: the hairline's
/// tenth of white or black, since a dark theme's toolbar hover gray is the
/// input's own gray. VS Code's toolbar hover fill is translucent too
/// (toolbar.hoverBackground). A high contrast theme outlines the chip
/// instead (chipOutline).
QColor chipHover(const Colors &color) {
  return color("ButtonHoverBorder").alpha() > 0 ? QColor(Qt::transparent)
                                                : hairline(color);
}

/// The outline of a chip: the focus color while it has focus, a high
/// contrast theme's hover outline under the pointer, else a hairline.
QColor chipOutline(const QWidget &chip, const Colors &color) {
  if (chip.hasFocus())
    return color("Focus");
  if (chip.underMouse() && chip.isEnabled() &&
      color("ToolBarHoverBorder").alpha() > 0)
    return color("ToolBarHoverBorder");
  return hairline(color);
}

/// A first question: a compact outlined chip, as wide as its words, that
/// fills on hover, as VS Code offers a new chat's suggested prompts above its
/// input.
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
    painter.setBrush(underMouse() && isEnabled() ? Color("ToolBarHover")
                                                 : Color("Menu"));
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
  static constexpr int Inset = 9;
  Colors Color;
};

/// What a question takes along, in the composer as VS Code shows a chat's
/// current file: a chip with a cross that leaves it out; left out, it is
/// dashed and in italics, with a plus that takes it back. It is a toggle,
/// checked while the context goes along.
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
    QFont slanted = font();
    slanted.setItalic(true);
    const int words = std::max(fontMetrics().horizontalAdvance(text()),
                               QFontMetrics(slanted).horizontalAdvance(text()));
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
    QPen outline(chipOutline(*this, Color), 1);
    if (!along && !hasFocus())
      outline.setDashPattern({3, 2});
    painter.setPen(outline);
    painter.setBrush(underMouse() ? chipHover(Color)
                     : along      ? Color("Menu")
                                  : QColor(Qt::transparent));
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
    QFont words = font();
    words.setItalic(!along);
    painter.setFont(words);
    painter.setPen(Color(along ? "Text" : "SecondaryText"));
    const int start = Lead + Glyph + Gap;
    const QRect text = mirrored ? rect().adjusted(Trail, 0, -start, 0)
                                : rect().adjusted(start, 0, -Trail, 0);
    painter.drawText(text, Qt::AlignVCenter | Qt::AlignLeading,
                     QFontMetrics(words).elidedText(
                         this->text(), Qt::ElideRight, text.width()));
  }

private:
  static constexpr int Lead = 9;
  static constexpr int Glyph = 8;
  static constexpr int Gap = 6;
  static constexpr int Trail = 8;
  static constexpr int Inset = 2;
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
  PromptEdit(const AppearanceContext *appearance, QWidget *parent)
      : QPlainTextEdit(parent), Color(appearance) {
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
      QPainter(this).fillRect(rect(), Color("Input"));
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

  Colors Color;
  bool Fitting = false;
};

/// Keep native push button semantics with a compact, round-ended face.
class SendButton final : public QPushButton {
public:
  SendButton(const AppearanceContext *appearance, QWidget *parent)
      : QPushButton(parent), Color(appearance) {
    setCursor(Qt::PointingHandCursor);
    setAutoDefault(false);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  }

  QSize sizeHint() const override {
    const int height = std::max(32, fontMetrics().height() + 10);
    return {fontMetrics().horizontalAdvance(text()) + height, height};
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    // The host may already have painted its rectangular push-button face.
    painter.fillRect(rect(), Color("Input"));
    painter.setRenderHint(QPainter::Antialiasing);
    const bool contrast = Color("ButtonHoverBorder").alpha() > 0;
    const QRectF box = QRectF(rect()).adjusted(1, 1, -1, -1);
    const bool hover = isEnabled() && (underMouse() || isDown());
    const QColor face = !isEnabled() ? Color("Button")
                        : contrast   ? Color("ButtonPrimary")
                        : hover      ? Color("SecondaryText")
                                     : Color("Text");
    const QColor ink = !isEnabled() ? Color("SecondaryText")
                       : contrast   ? Color("ButtonPrimaryText")
                                    : Color("Menu");
    painter.setPen(QPen(Color("Focus"), 1.5));
    if (!hasFocus())
      painter.setPen(contrast ? QPen(Color("ButtonPrimaryBorder"))
                              : QPen(Qt::NoPen));
    painter.setBrush(face);
    painter.drawRoundedRect(box, box.height() / 2, box.height() / 2);
    painter.setPen(ink);
    painter.drawText(box, Qt::AlignCenter, text());
  }

private:
  Colors Color;
};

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
    painter.setPen(QPen(Color(focused ? "Focus" : "InputBorder"), 1));
    painter.setBrush(Color("Input"));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                            CardRadius, CardRadius);
  }

private:
  Colors Color;
  QPointer<QWidget> Field;
};

/// The Harness's mark at a size, in the secondary text color, as VS Code draws
/// its chat welcome's icon. Its outline is a unit wide, which at 40 pixels is
/// as heavy as the one pixel lines of a 16 pixel icon drawn that large.
class Mark final : public QWidget {
public:
  Mark(int size, const AppearanceContext *appearance, QWidget *parent)
      : QWidget(parent), Size(size), Color(appearance) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedSize(size, size);
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto disc = QRectF(rect()).adjusted(1, 1, -1, -1);
    paintDisc(painter, disc, Color);
    const auto inset = disc.width() * 0.23;
    paintHarnessMark(painter, disc.adjusted(inset, inset, -inset, -inset),
                     Color("ButtonPrimaryText"), 1.2);
  }

private:
  int Size;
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
      if (const auto *parent = parentWidget()) {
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
      if (parentWidget())
        target = target.intersected(parentWidget()->rect());
      setChosenSize(target.size());
    }
    setProperty(ViewPositionProperty, target.topLeft());
  }
  void finish() {
    Press.reset();
    const bool placed = std::exchange(Moving, false);
    Edges = {};
    if (Handle)
      Handle->setCursor(Qt::OpenHandCursor);
    if (placed && Placed)
      Placed();
  }

  Colors Color;
  QString Sheet;
  QPointer<QWidget> Handle;
  Changed Reset, Placed;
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
    heading->setSpacing(8);
    heading->addWidget(new Grip(Appearance, title));
    Title = new QLabel(title);
    Title->setObjectName("NeverDHarnessTitle");
    Title->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto font = Title->font();
    font.setBold(true);
    Title->setFont(font);
    heading->addWidget(Title, 1);
    SettingsButton =
        new GlyphButton(GlyphButton::Glyph::Settings, Appearance, title);
    SettingsButton->setObjectName("NeverDHarnessSettings");
    connect(SettingsButton, &QToolButton::clicked, this, [this] {
      const auto program = harness::findHarnessQtExecutable();
      if (program.isEmpty() ||
          !QProcess::startDetached(program, {"--show-settings"}))
        setStatus(tr("The standalone NeverD Harness is not available."));
    });
    heading->addWidget(SettingsButton);
    CloseButton = new GlyphButton(GlyphButton::Glyph::Close, Appearance, title);
    CloseButton->setObjectName("NeverDHarnessClose");
    connect(CloseButton, &QToolButton::clicked, this, [this] { hidePanel(); });
    heading->addWidget(CloseButton);
    layout->addWidget(title);
    panel->setHandle(title, [this] { resetChatPlace(); });
    panel->onPlaced([this] { saveChatPlace(); });

    auto *body = new QVBoxLayout;
    body->setContentsMargins(0, 0, 4, 0);
    body->setSpacing(12);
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
    welcome->setContentsMargins(4, 8, 4, 4);
    welcome->setSpacing(8);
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
        panel);
    body->addWidget(History, 1);
    History->hide();
    Status = new QLabel(panel);
    Status->setObjectName("NeverDHarnessStatus");
    Status->setTextFormat(Qt::PlainText);
    Status->setWordWrap(true);
    Status->hide();
    body->addWidget(Status);

    // The composer: the prompt, then what the question takes along and Send,
    // in one box.
    auto *composer = new ComposerBox(Appearance, panel);
    auto *compose = new QVBoxLayout(composer);
    compose->setContentsMargins(12, 9, 10, 10);
    compose->setSpacing(7);
    Prompt = new PromptEdit(Appearance, composer);
    connect(Prompt, &QPlainTextEdit::textChanged, this,
            [this] { updateControls(); });
    compose->addWidget(Prompt);
    composer->setField(Prompt);
    auto *commands = new QHBoxLayout;
    commands->setSpacing(8);
    IncludeContext = new ContextChip(Appearance, composer);
    commands->addWidget(IncludeContext);
    // Without a binary, a line in the chip's place says to open one, beside
    // a Send that waits for it.
    NoBinary = new QLabel(composer);
    NoBinary->setObjectName("NeverDHarnessNoBinary");
    NoBinary->setWordWrap(true);
    NoBinary->setTextFormat(Qt::PlainText);
    commands->addWidget(NoBinary, 1);
    commands->addStretch();
    Send = new SendButton(Appearance, composer);
    Send->setObjectName("NeverDHarnessSend");
    connect(Send, &QPushButton::clicked, this, [this] { sendOrStop(); });
    commands->addWidget(Send);
    compose->addLayout(commands);
    body->addWidget(composer);
    layout->addLayout(body, 1);
    auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape), panel);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, this, [this] { hidePanel(); });
    return panel;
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
    Title->setText(tr("NeverD Harness"));
    SettingsButton->setToolTip(tr("Model settings…"));
    SettingsButton->setAccessibleName(SettingsButton->toolTip());
    CloseButton->setToolTip(tr("Close (Esc)"));
    CloseButton->setAccessibleName(tr("Close the conversation"));
    Panel->findChild<QWidget *>("NeverDHarnessTitleBar")
        ->setToolTip(tr("Drag to move · Double-click to put it back"));
    Prompt->setPlaceholderText(tr("Ask about this function…"));
    Prompt->setToolTip(tr("Enter to send · Shift+Enter for a new line"));
    NoBinary->setText(tr("Open a binary to ask about its analysis."));
    IncludeContext->setToolTip(tr("Attach current selection"));
    IncludeContext->setAccessibleName(IncludeContext->toolTip());
    WelcomeTitle->setText(tr("Ask about the code you are reading"));
    WelcomeText->setText(
        tr("NeverD Harness reads this analysis through the workbench and answers "
           "with evidence you can open. It proposes changes; it never makes "
           "them on its own."));
    const QString suggestions[SuggestionCount] = {
        tr("Explain what this function does"),
        tr("Who calls this function, and with what arguments?"),
        tr("Suggest names and types for its variables")};
    for (int index = 0; index < SuggestionCount; ++index)
      Suggestions[index]->setText(suggestions[index]);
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
               (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
      // Keep the shortcuts within reach as the window narrows or the
      // editor grows. Collapse the illustration before the introduction.
      const int measure =
          WelcomeText->fontMetrics().averageCharWidth() * WelcomeMeasure;
      const auto *layout = WelcomeContent->layout();
      const auto margins = layout->contentsMargins();
      const int width = std::max(1, Welcome->width() - margins.left() -
                                        margins.right());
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
    if (const auto *parent = Panel->parentWidget()) {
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

  void saveChatPlace() {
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
    if (focus)
      Prompt->setFocus(Qt::OtherFocusReason);
    if (!Ready)
      openConversation(Host.captureContext());
  }

  // Closing gives the keyboard back to the view that had it, as VS Code's
  // quick chat returns to the editor.
  void hidePanel() {
    const bool hadFocus = Panel->isAncestorOf(QApplication::focusWidget());
    Panel->hide();
    if (hadFocus && FocusBefore && FocusBefore->isVisible())
      FocusBefore->setFocus(Qt::OtherFocusReason);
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
    IncludeContext->setVisible(HasProject);
    NoBinary->setVisible(!HasProject);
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

  void updateControls() {
    if (!Panel)
      return;
    for (auto *suggestion : Suggestions)
      suggestion->setEnabled(HasProject && !Running);
    Send->setText(Running ? tr("Stop") : tr("Send"));
    Send->setToolTip(Running ? tr("Stop the current response")
                             : Prompt->toolTip());
    Send->setEnabled(
        Running || (HasProject && !Prompt->toPlainText().trimmed().isEmpty()));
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
    auto request = harness::wire::initialize("workbench");
    request["context"] = Binding;
    if (!Process.send(request))
      disconnected(tr("Could not initialize NeverD Harness CLI."), true);
  }

  void preparePending() {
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
    showConversation(true);
    const auto request = std::exchange(Pending, {});
    if (!invoke("send", {request.value("text"), request.value("context")})) {
      disconnected(tr("The question could not be delivered."), true);
      return;
    }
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
      if (Pending.isEmpty())
        setStatus({});
      else
        preparePending();
    } else if (type == "analysis_ready") {
      AnalysisReady = true;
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
      setStatus(message.value("error").toString());
    } else if (type == "state" || type == "error") {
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
      setStatus(type == "error" ? message.value("text").toString()
                : Running       ? message.value("activity").toString()
                                : QString{});
      updateControls();
    } else if (type == "navigate" &&
               !Host.navigate(message.value("address").toString(), Binding)) {
      setStatus(tr("The evidence belongs to a closed analysis session."));
    }
  }

  void disconnected(const QString &text, bool replaceStatus = false) {
    Process.close();
    const bool wasRunning = Running;
    Running = Ready = AnalysisReady = false;
    Pending = {};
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
  GlyphButton *CloseButton = nullptr;
  ChatTranscript *History = nullptr;
  QPlainTextEdit *Prompt = nullptr;
  ContextChip *IncludeContext = nullptr;
  QLabel *NoBinary = nullptr;
  QPushButton *Send = nullptr;
  harness::HarnessProcess Process;
  QJsonObject Binding, Pending;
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

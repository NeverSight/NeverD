//===- ChatPrompts.cpp - File and conversation instructions ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Edit scoped instructions without changing the global model settings.
//===----------------------------------------------------------------------===//

#include "ChatPrompts.h"

#include "ComposerBox.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <utility>

namespace neverd::gui::pluginui {
namespace {
// The workbench doesn't load the Quick Controls style. Mirror the compact
// SettingsSwitch here, retaining QCheckBox semantics and keyboard input.
class InheritanceSwitch final : public QCheckBox {
public:
  InheritanceSwitch(Colors colors, QWidget *parent)
      : QCheckBox(parent), Color(colors) {
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    Slide.setDuration(110);
    Slide.setEasingCurve(QEasingCurve::OutCubic);
    connect(&Slide, &QVariantAnimation::valueChanged, this,
            qOverload<>(&QWidget::update));
  }
  QSize sizeHint() const override {
    return {fontMetrics().horizontalAdvance(text()) + Track + 12,
            std::max(28, fontMetrics().height() + 6)};
  }

private:
  static constexpr int Track = 34;
  Colors Color;
  QVariantAnimation Slide;

  bool hitButton(const QPoint &point) const override {
    return rect().contains(point);
  }

  qreal position() const {
    return Slide.state() == QAbstractAnimation::Running
               ? Slide.currentValue().toReal()
               : qreal(isChecked());
  }
  void checkStateSet() override {
    // Switching scopes should never animate the previous chat's setting.
    Slide.stop();
    QCheckBox::checkStateSet();
  }
  void nextCheckState() override {
    const auto old = position();
    QCheckBox::nextCheckState();
    if (!Color.animate())
      return;
    Slide.stop();
    Slide.setStartValue(old);
    Slide.setEndValue(qreal(isChecked()));
    Slide.start();
  }

  void paintEvent(QPaintEvent *) override {
    const auto box = [&](int x, int w, int h) {
      return QStyle::visualRect(layoutDirection(), rect(),
                                QRect(x, (height() - h) / 2, w, h));
    };
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled())
      p.setOpacity(0.55);
    const auto textRect = box(0, width() - Track - 12, height());
    p.setPen(Color("Text"));
    p.drawText(
        textRect, Qt::AlignVCenter | Qt::AlignLeading,
        fontMetrics().elidedText(text(), Qt::ElideRight, textRect.width()));
    const bool strong = Color.highContrast();
    const auto off =
        strong ? Color("Button") : mix(Color("Base"), Color("Text"), 0.15f);
    const auto on = strong ? Color("ButtonPrimary") : Color("Text");
    const QRectF track = box(width() - Track - 2, Track, 20);
    if (hasFocus() && !strong) {
      p.setPen(mix(Color("Base"), Color("Text"), 0.52f));
      p.drawRoundedRect(track.adjusted(-1.5, -1.5, 1.5, 1.5), 11.5, 11.5);
    }
    p.setPen(strong ? Color(hasFocus() ? "Focus" : "Border")
                    : QColor(Qt::transparent));
    p.setBrush(isChecked() ? on : off);
    p.drawRoundedRect(track, 10, 10);
    const auto x = isRightToLeft() ? 1.0 - position() : position();
    p.setPen(Qt::NoPen);
    p.setBrush(isChecked() ? Color(strong ? "ButtonPrimaryText" : "Base")
                           : Color("SecondaryText"));
    p.drawEllipse(
        QPointF(track.left() + 10 + x * (Track - 20), track.center().y()), 7,
        7);
  }
};
} // namespace

ChatPrompts::ChatPrompts(const AppearanceContext *appearance, Apply apply,
                         std::function<void()> cancel, QWidget *parent)
    : QWidget(parent), Color(appearance) {
  setObjectName("NeverDHarnessPromptPage");
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(2, 0, 6, 0);
  layout->setSpacing(9);
  auto *heading = new QHBoxLayout;
  Title = new QLabel(this);
  auto font = Title->font();
  font.setWeight(QFont::DemiBold);
  Title->setFont(font);
  heading->addWidget(Title, 1);
  Reset = new QToolButton(this);
  Reset->setObjectName("NeverDHarnessResetPrompt");
  Reset->setAutoRaise(true);
  Reset->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  Reset->setCursor(Qt::PointingHandCursor);
  Reset->setIconSize({15, 15});
  heading->addWidget(Reset);
  layout->addLayout(heading);

  auto *tabs = new QFrame(this);
  tabs->setObjectName("NeverDHarnessScope");
  auto *row = new QHBoxLayout(tabs);
  row->setContentsMargins(3, 3, 3, 3);
  row->setSpacing(1);
  auto *scopes = new QButtonGroup(tabs);
  File = new QPushButton(tabs);
  File->setObjectName("NeverDHarnessFileScope");
  Chat = new QPushButton(tabs);
  Chat->setObjectName("NeverDHarnessChatScope");
  for (auto *button : {File, Chat}) {
    button->setProperty("customButtonFace", true);
    button->setFlat(true);
    button->setCheckable(true);
    button->setCursor(Qt::PointingHandCursor);
    scopes->addButton(button);
    row->addWidget(button, 1);
    connect(button, &QPushButton::clicked, this,
            [this, button] { select(button == File); });
  }
  layout->addWidget(tabs);
  auto *subject = new QHBoxLayout;
  subject->setSpacing(7);
  TargetIcon = new QLabel(this);
  TargetIcon->setFixedSize(16, 16);
  subject->addWidget(TargetIcon);
  Target = new QLabel(this);
  Target->setObjectName("NeverDHarnessPromptTarget");
  Target->setTextFormat(Qt::PlainText);
  Target->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  subject->addWidget(Target, 1);
  layout->addLayout(subject);

  auto *box = new ComposerBox(appearance, this);
  box->setObjectName("NeverDHarnessInstructionSheet");
  auto *editor = new QVBoxLayout(box);
  editor->setContentsMargins(7, 7, 7, 7);
  Field = new ComposerField(box);
  Field->setObjectName("NeverDHarnessInstructions");
  Field->setMinimumSize(0, 46);
  Field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  Field->document()->setDocumentMargin(7);
  editor->addWidget(Field);
  layout->addWidget(box, 1);
  Replace = new InheritanceSwitch(Color, this);
  Replace->setObjectName("NeverDHarnessReplace");
  layout->addWidget(Replace);
  Hint = new QLabel(this);
  Hint->setObjectName("NeverDHarnessHint");
  Hint->setTextFormat(Qt::PlainText);
  Hint->setWordWrap(true);
  Hint->hide();
  layout->addWidget(Hint);

  auto *actions = new QHBoxLayout;
  Cancel = new QPushButton(this);
  Cancel->setObjectName("NeverDHarnessCancelPrompt");
  Save = new QPushButton(this);
  Save->setObjectName("NeverDHarnessSavePrompt");
  actions->addStretch();
  actions->addWidget(Cancel);
  actions->addWidget(Save);
  for (auto *button : {Cancel, Save}) {
    button->setProperty("customButtonFace", true);
    button->setFlat(true);
    button->setCursor(Qt::PointingHandCursor);
  }
  layout->addLayout(actions);
  connect(Cancel, &QPushButton::clicked, this, std::move(cancel));
  connect(Save, &QPushButton::clicked, this, [this, apply = std::move(apply)] {
    setEnabled(false);
    apply(Original, Layers);
  });
  connect(Reset, &QToolButton::clicked, this, [this] {
    Field->clear();
    Replace->setChecked(false);
    focusField();
  });
  connect(Field, &QPlainTextEdit::textChanged, this, &ChatPrompts::edited);
  connect(Replace, &QCheckBox::toggled, this, &ChatPrompts::edited);
  retranslate();
  hide();
}

void ChatPrompts::refreshIcons() {
  Reset->setIcon(chatIcon("undo", Color("SecondaryText")));
  TargetIcon->setPixmap(
      chatIcon("comment", Color("IconNavigation")).pixmap(16, 16));
}

void ChatPrompts::retranslate() {
  Title->setText(
      QCoreApplication::translate("WorkspaceSettings", "System prompt"));
  Reset->setText(
      QCoreApplication::translate("WorkspaceSettings", "Restore defaults"));
  refreshIcons();
  File->setText(tr("This file"));
  Chat->setText(tr("This chat"));
  Field->setAccessibleName(Title->text());
  Replace->setText(tr("Replace inherited instructions"));
  Replace->setToolTip(Replace->text());
  Cancel->setText(QCoreApplication::translate("WorkspaceSettings", "Cancel"));
  Save->setText(QCoreApplication::translate("PathDialog", "Save"));
  if (!Scope.isEmpty())
    select(Scope == "file");
}

void ChatPrompts::updateTarget() {
  Target->setText(Target->fontMetrics().elidedText(
      TargetName, Qt::ElideMiddle, Target->contentsRect().width()));
}

void ChatPrompts::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  updateTarget();
}

void ChatPrompts::open(const QJsonObject &settings, const QString &targetName) {
  Original = Layers = settings;
  // A command on another history row has exactly one scope. Keep the
  // selected title visible; "This chat" would point to the wrong conversation.
  TargetName = targetName;
  Target->setAccessibleName(TargetName);
  Target->setToolTip(
      TargetName.isEmpty()
          ? QString{}
          : QStringLiteral("<qt>%1</qt>").arg(TargetName.toHtmlEscaped()));
  TargetIcon->setVisible(!TargetName.isEmpty());
  Target->setVisible(!TargetName.isEmpty());
  File->parentWidget()->setVisible(TargetName.isEmpty());
  setEnabled(true);
  show();
  updateTarget();
  select(false);
  focusField();
}

void ChatPrompts::save() { Save->click(); }

void ChatPrompts::focusField() { Field->setFocus(Qt::ShortcutFocusReason); }

void ChatPrompts::reportError(const QString &error) {
  setEnabled(true);
  Hint->setText(error);
  Hint->show();
  focusField();
}

void ChatPrompts::select(bool file) {
  Scope = file ? "file" : "chat";
  (file ? File : Chat)->setChecked(true);
  const auto layer = Layers[Scope].toObject();
  {
    QSignalBlocker field(Field), check(Replace);
    Field->setPlainText(layer["text"].toString());
    Replace->setChecked(layer["replace"].toBool());
  }
  Field->setHint(file ? tr("Instructions for all chats with this file…")
                      : tr("Instructions for this chat only…"));
  edited();
}

void ChatPrompts::edited() {
  const auto text = Field->toPlainText();
  Layers[Scope] =
      QJsonObject{{"text", text}, {"replace", Replace->isChecked()}};
  bool valid = true;
  for (const auto &value : std::as_const(Layers)) {
    const auto layer = value.toObject();
    if (layer["replace"].toBool() &&
        layer["text"].toString().trimmed().isEmpty())
      valid = false;
  }
  if (!valid)
    Hint->setText(
        tr("Enter instructions before replacing the inherited prompt."));
  Hint->setVisible(!valid);
  Reset->setEnabled(!text.isEmpty() || Replace->isChecked());
  Save->setEnabled(valid && Original != Layers);
}

} // namespace neverd::gui::pluginui

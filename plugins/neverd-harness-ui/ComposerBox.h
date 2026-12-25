//===- ComposerBox.h - Chat input surfaces ---------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One background for the conversation and settings editors, including
/// the parts painted separately by Qt and by the workbench.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_COMPOSERBOX_H
#define NEVERD_PLUGINS_HARNESS_UI_COMPOSERBOX_H

#include "ChatStyle.h"

#include <QFrame>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>

namespace neverd::gui::pluginui {
inline constexpr int CardRadius = 16;

/// A click on the box away from its controls puts the cursor in the prompt.
class ComposerBox final : public QFrame {
public:
  ComposerBox(const AppearanceContext *appearance, QWidget *parent)
      : QFrame(parent), Color(appearance) {}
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

// The host paints a field and focus outline under editable text. A
// stylesheet alone cannot cover it or the viewport: give both the same
// opaque fill as the rounded panel that contains them.
class ComposerField : public QPlainTextEdit {
public:
  explicit ComposerField(ComposerBox *parent)
      : QPlainTextEdit(parent), Composer(*parent) {
    viewport()->setAutoFillBackground(false);
    setFrameShape(QFrame::NoFrame);
    setTabChangesFocus(true);
    parent->setField(this);
  }

protected:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::Paint)
      QPainter(this).fillRect(rect(), Composer.surface());
    return QPlainTextEdit::event(event);
  }

private:
  const ComposerBox &Composer;
};
} // namespace neverd::gui::pluginui
#endif // NEVERD_PLUGINS_HARNESS_UI_COMPOSERBOX_H

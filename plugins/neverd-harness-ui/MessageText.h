//===- MessageText.h - Selectable Harness replies --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Qt Widgets view of the same Markdown document used by the desktop chat.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_MESSAGETEXT_H
#define NEVERD_PLUGINS_HARNESS_UI_MESSAGETEXT_H

#include "ChatStyle.h"
#include "MarkdownDocument.h"

#include <QTextBrowser>
#include <QTimer>
#include <functional>

class QMenu;
class QToolButton;

namespace neverd::gui::pluginui {
class MessageText final : public QTextBrowser {
public:
  MessageText(const AppearanceContext *appearance, QWidget *parent);
  void render(const QString &text, int zoom, bool growing);
  QSize minimumSizeHint() const override { return {0, minimumHeight()}; }
  const harness::MarkdownDocument &renderer() const { return Renderer; }
  bool QuoteEnabled = true;
  std::function<void(const QString &)> QuoteSelection;
  std::function<void(QMenu &)> ExtendMenu;

private:
  void paintEvent(QPaintEvent *event) override;
  void wheelEvent(QWheelEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void contextMenuEvent(QContextMenuEvent *event) override;
  void fitHeight(qreal height);
  void layoutPanels();
  void positionButtons();
  void refreshButton(QToolButton *button);

  const AppearanceContext *Appearance;
  Colors Color;
  harness::MarkdownDocument Renderer;
  QTimer Layout;
  QVariantList Panels, Quotes, Inline, Headers, Rules;
  struct CopyTool {
    QToolButton *Button;
    QTimer *Feedback;
    int Position;
  };
  QList<CopyTool> Copies;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_MESSAGETEXT_H

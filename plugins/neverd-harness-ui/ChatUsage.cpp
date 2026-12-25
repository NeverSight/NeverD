//===- ChatUsage.cpp - Workbench token and request meter ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Display the current chat's context and request totals.
//===----------------------------------------------------------------------===//

#include "ChatUsage.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>

namespace neverd::gui::pluginui {
ChatUsage::ChatUsage(const AppearanceContext *appearance, QWidget *parent)
    : QToolButton(parent), Color(appearance), Menu(new QMenu(this)) {
  setObjectName("NeverDHarnessContextMeter");
  Menu->setObjectName("NeverDHarnessUsage");
  setAttribute(Qt::WA_MacShowFocusRect, false);
  setFixedSize(26, 28);
  setAvailable(false);
  hide();
}

void ChatUsage::setAvailable(bool available) {
  // An older CLI can supply the ring but not its details.
  setFocusPolicy(available ? Qt::StrongFocus : Qt::NoFocus);
  setCursor(available ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void ChatUsage::setUsage(qint64 tokens, qint64 limit) {
  Fraction =
      limit > 0 ? std::clamp(double(tokens) / double(limit), 0.0, 1.0) : 0;
  setVisible(limit > 0);
  update();
}

void ChatUsage::reset() {
  Menu->close();
  Menu->clear();
  hide();
}

void ChatUsage::showTotals(const QJsonObject &totals, QWidget *fallback) {
  // Saved chats need not have a measurement for the current model. In
  // that case the menu is still available from More, without a fake 0%.
  Menu->clear();
  auto *item = new QWidgetAction(Menu);
  auto *card = new QWidget;
  auto *layout = new QVBoxLayout(card);
  layout->setContentsMargins(11, 8, 11, 9);
  layout->setSpacing(6);
  const auto line = [&](const char *name, const QString &text) {
    auto *label = new QLabel(card);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setText(text);
    layout->addWidget(label);
  };
  line("NeverDHarnessUsageTitle",
       QCoreApplication::translate("ContextMeter", "Chat usage"));
  if (isVisible())
    line("NeverDHarnessTokens",
         QCoreApplication::translate("ContextMeter", "Context") +
             QStringLiteral(" · ") + toolTip());
  if (totals.isEmpty() || totals["unavailable"].toBool()) {
    line("NeverDHarnessHint", QCoreApplication::translate(
                                  "ContextMeter", "Session usage unavailable"));
  } else {
    const auto number = [&](const char *key) {
      return QLocale().toString(totals[key].toInteger());
    };
    line("NeverDHarnessRequests",
         QCoreApplication::translate("ContextMeter",
                                     "Session requests: %1 · For titles: %2")
             .arg(number("requests"), number("titles")));
    if (totals.contains("input"))
      line("NeverDHarnessReported",
           QCoreApplication::translate("ContextMeter",
                                       "Reported: %1 in / %2 out")
               .arg(number("input"), number("output")));
    if (totals["unknown"].toInteger())
      line("NeverDHarnessHint",
           QCoreApplication::translate("ContextMeter", "Unknown usage: %1")
               .arg(number("unknown")));
  }
  item->setDefaultWidget(card);
  Menu->addAction(item);
  QWidget *anchor = isVisible() ? this : fallback;
  const auto size = Menu->sizeHint();
  const int x = isRightToLeft() ? 0 : anchor->width() - size.width();
  const int y = isVisible() ? -size.height() - 4 : anchor->height() + 4;
  Menu->popup(anchor->mapToGlobal(QPoint(x, y)));
}

void ChatUsage::paintEvent(QPaintEvent *) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  const bool focus =
      hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange);
  if (underMouse() || focus || Menu->isVisible()) {
    painter.setPen(focus || Color.highContrast() ? QPen(Color("SecondaryText"))
                                                 : Qt::NoPen);
    painter.setBrush(Color("ToolBarHover"));
    painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 7, 7);
  }
  painter.translate(width() / 2.0, height() / 2.0);
  const QRectF box(-7, -7, 14, 14);
  painter.setPen(QPen(Color.highContrast()
                          ? Color("Border")
                          : mix(Color("ChatInput"), Color("Text"), 0.32f),
                      2));
  painter.drawEllipse(box);
  painter.setPen(QPen(Color("Text"), 2, Qt::SolidLine, Qt::RoundCap));
  painter.drawArc(box, 90 * 16, -qRound(Fraction * 360 * 16));
}
} // namespace neverd::gui::pluginui

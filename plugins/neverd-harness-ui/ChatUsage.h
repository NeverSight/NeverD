//===- ChatUsage.h - Workbench token and request meter ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The last turn's context and the current chat's saved request totals.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATUSAGE_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATUSAGE_H

#include "ChatStyle.h"

#include <QToolButton>

class QJsonObject;
class QMenu;

namespace neverd::gui::pluginui {
/// Match the standalone duration notation and distinguish a reported zero
/// from an unavailable measurement.
QString chatDuration(qint64 milliseconds);
QString effortLabel(const QString &level);
QString turnUsageText(const QJsonObject &usage);

class ChatUsage final : public QToolButton {
public:
  ChatUsage(const AppearanceContext *appearance, QWidget *parent);

  void setAvailable(bool available);
  void setUsage(qint64 tokens, qint64 limit);
  void showTotals(const QJsonObject &totals, QWidget *fallback);
  void reset();

protected:
  void paintEvent(QPaintEvent *) override;

private:
  Colors Color;
  QMenu *Menu;
  double Fraction = 0;
};
} // namespace neverd::gui::pluginui
#endif // NEVERD_PLUGINS_HARNESS_UI_CHATUSAGE_H

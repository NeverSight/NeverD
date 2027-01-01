//===- PluginManagerDialog.h - Installed plugin management -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Present saved installation intent and the Session-owned NPH runtime.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_PLUGINMANAGERDIALOG_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_PLUGINMANAGERDIALOG_H

#include "WrappingDialog.h"

#include <QString>

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

namespace neverd::gui {
class IconLabel;
class PluginServices;
class RecordDetails;
class SecondaryTextDelegate;

class PluginManagerDialog final : public WrappingDialog {
  Q_OBJECT
public:
  explicit PluginManagerDialog(PluginServices &Services,
                               QWidget *Parent = nullptr);

private:
  enum class Notice { Hint, Success, Error };
  void showStatus(Notice Kind, const QString &Text);
  void refresh();
  void selectPlugin();
  void filterPlugins();
  void changeEnabled(bool Enabled);
  void registerProcessor();
  void changeProcessor(const QString &Path, bool Enabled, bool Remove = false);
  QString processorPath() const;
  QString selectedId() const;

  PluginServices &Services;
  QLineEdit *Filter;
  QTreeWidget *Plugins;
  SecondaryTextDelegate *Names;
  QLabel *Empty;
  QString LastVisibleId;
  RecordDetails *Details;
  IconLabel *StatusIcon;
  QLabel *Status;
  QPushButton *Toggle, *Retry, *Uninstall, *Location;
};
} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_PLUGINMANAGERDIALOG_H

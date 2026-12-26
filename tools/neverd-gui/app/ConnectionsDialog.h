#pragma once

#include "WrappingDialog.h"

#include <QVariantMap>

class GuiSessionBroker;
class McpConnectionManager;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTabBar;

namespace neverd::gui {

class ElidedLabel;
class Session;

/// MCP connections: share this session with local agents through the
/// authenticated broker, and connect to MCP servers to browse and call their
/// tools and resources.
class ConnectionsDialog final : public WrappingDialog {
  Q_OBJECT
public:
  ConnectionsDialog(Session &session, McpConnectionManager &client,
                    GuiSessionBroker &broker, QWidget *parent = nullptr);

private:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void refresh();
  void refreshCatalog();
  void refreshClientStatus();
  void connectOrDisconnect();
  QVariantMap currentEntry() const;
  void selectEntry();
  void showSchema();
  static QString callStatus(const QString &status);

  Session &session_;
  McpConnectionManager &client_;
  GuiSessionBroker &broker_;
  QLabel *sharingStatus_;
  QPushButton *sharing_, *copyCredential_;
  QComboBox *transport_;
  QLineEdit *endpoint_, *arguments_, *token_, *caFile_;
  QPushButton *connect_;
  ElidedLabel *clientStatus_;
  QTabBar *tabs_;
  QListWidget *catalog_;
  QLabel *catalogHint_;
  ElidedLabel *selectedTitle_, *selectedDescription_;
  QPlainTextEdit *parameters_, *result_;
  QPushButton *schema_, *call_, *cancelCall_;
  bool invalidArguments_ = false;
};

} // namespace neverd::gui

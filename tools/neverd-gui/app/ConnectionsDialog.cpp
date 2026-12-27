#include "ConnectionsDialog.h"

#include "../ResourceLimits.h"
#include "DialogReturnKey.h"
#include "ElidedLabel.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "ModelessDialog.h"
#include "Session.h"
#include "Theme.h"
#include "WorkbenchStyle.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabBar>
#include <QTextDocument>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
enum CatalogTab { ToolsTab, ResourcesTab, HistoryTab };
constexpr int EntryRole = Qt::UserRole;

// Server-provided names and descriptions are text, not rich tooltips.
QString plainTip(const QString &text) {
  return Qt::mightBeRichText(text) ? Qt::convertFromPlainText(text) : text;
}

void describe(ElidedLabel &label, const QString &text) {
  label.setFullText(text);
  label.setToolTip(plainTip(text));
}
} // namespace

QString ConnectionsDialog::callStatus(const QString &status) {
  if (status == QLatin1String("pending"))
    return tr("Pending");
  if (status == QLatin1String("completed"))
    return tr("Completed");
  if (status == QLatin1String("failed"))
    return tr("Failed");
  if (status == QLatin1String("cancelled"))
    return tr("Cancelled");
  if (status == QLatin1String("timed_out"))
    return tr("Timed out");
  if (status == QLatin1String("disconnected"))
    return tr("Disconnected");
  return status;
}

ConnectionsDialog::ConnectionsDialog(Session &session,
                                     McpConnectionManager &client,
                                     GuiSessionBroker &broker, QWidget *parent)
    : WrappingDialog(parent), session_(session), client_(client),
      broker_(broker) {
  setObjectName(QStringLiteral("connectionsDialog"));
  setWindowIcon(icon(QStringLiteral("mcp")));
  resize(1000, 700);
  auto *layout = new QVBoxLayout(this);

  // Session sharing.
  auto *shareRow = new FlowLayout;
  auto *sessionLabel = new QLabel(this);
  auto heading = font();
  heading.setWeight(QFont::DemiBold);
  sessionLabel->setFont(heading);
  sessionLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  shareRow->addWidget(sessionLabel);
  sharing_ = new QPushButton(this);
  copyCredential_ = new QPushButton(this);
  styleCommandButton(*sharing_, "mcp");
  styleCommandButton(*copyCredential_, "copy");
  shareRow->addWidget(sharing_);
  shareRow->addWidget(copyCredential_);
  layout->addLayout(shareRow);
  sharingStatus_ = new QLabel(this);
  sharingStatus_->setTextFormat(Qt::PlainText);
  sharingStatus_->setProperty("statusLine", true);
  sharingStatus_->setWordWrap(true);
  layout->addWidget(sharingStatus_);
  connect(sharing_, &QPushButton::clicked, this, [this] {
    if (broker_.enabled())
      broker_.stop();
    else
      broker_.start();
  });
  connect(copyCredential_, &QPushButton::clicked, this, [this] {
    QApplication::clipboard()->setText(broker_.credentialFile());
  });

  // Server connection.
  auto *serverRow = new QHBoxLayout;
  transport_ = new QComboBox(this);
  transport_->setObjectName("mcpTransport");
  transport_->addItems(
      {QStringLiteral("stdio"), QStringLiteral("Streamable HTTP")});
  endpoint_ = new QLineEdit(this);
  endpoint_->setObjectName("mcpEndpoint");
  connect_ = new QPushButton(this);
  connect_->setObjectName("mcpConnect");
  serverRow->addWidget(transport_);
  serverRow->addWidget(endpoint_, 1);
  serverRow->addWidget(connect_);
  layout->addLayout(serverRow);
  arguments_ = new QLineEdit(QStringLiteral("[]"), this);
  arguments_->setObjectName("mcpArguments");
  arguments_->setFont(Theme::instance().codeFont());
  layout->addWidget(arguments_);
  auto *httpRow = new QHBoxLayout;
  token_ = new QLineEdit(this);
  token_->setEchoMode(QLineEdit::Password);
  caFile_ = new QLineEdit(this);
  httpRow->addWidget(token_, 1);
  httpRow->addWidget(caFile_, 1);
  layout->addLayout(httpRow);
  clientStatus_ = new ElidedLabel(this, Qt::ElideRight);
  clientStatus_->setObjectName("mcpClientStatus");
  clientStatus_->setProperty("statusLine", true);
  layout->addWidget(clientStatus_);
  connect(transport_, &QComboBox::currentIndexChanged, this, [this] {
    invalidArguments_ = false;
    refresh();
  });
  connect(arguments_, &QLineEdit::textChanged, this, [this] {
    if (invalidArguments_) {
      invalidArguments_ = false;
      refreshClientStatus();
    }
  });
  connect(connect_, &QPushButton::clicked, this,
          &ConnectionsDialog::connectOrDisconnect);
  // Return in a field of the server row connects; the fields take no typing
  // once a server is connected.
  for (QLineEdit *field : {endpoint_, arguments_, token_, caFile_})
    field->installEventFilter(this);

  // Catalog and result.
  // The result's title stood on the edge of the catalog's last tab and read
  // as a fourth; a gutter parts the panes.
  auto *splitter = new QSplitter(this);
  splitter->setHandleWidth(::neverd::limits::gui::kPaneGutter);
  auto *left = new QWidget(splitter);
  auto *leftLayout = new QVBoxLayout(left);
  leftLayout->setContentsMargins(0, 0, 0, 0);
  tabs_ = new QTabBar(left);
  for (int tab = ToolsTab; tab <= HistoryTab; ++tab)
    tabs_->addTab(QString());
  tabs_->setTabIcon(ToolsTab, icon("options"));
  tabs_->setTabIcon(ResourcesTab, icon("folder"));
  tabs_->setTabIcon(HistoryTab, icon("palette_repeat"));
  catalog_ = new QListWidget(left);
  catalog_->setObjectName("mcpCatalog");
  catalog_->setProperty("readPanel", true);
  catalog_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  catalog_->setTextElideMode(Qt::ElideMiddle);
  catalogHint_ = emptyStateLabel(*catalog_, {}, rowIcon("mcp"));
  catalogHint_->setObjectName("mcpCatalogHint");
  leftLayout->addWidget(tabs_);
  leftLayout->addWidget(catalog_, 1);
  auto *right = new QWidget(splitter);
  auto *rightLayout = new QVBoxLayout(right);
  rightLayout->setContentsMargins(0, 0, 0, 0);
  auto *titleRow = new QHBoxLayout;
  selectedTitle_ = new ElidedLabel(right);
  selectedTitle_->setObjectName("mcpSelection");
  selectedTitle_->setFont(heading);
  schema_ = new QPushButton(icon(QStringLiteral("pseudocode")), {}, right);
  call_ = new QPushButton(icon(QStringLiteral("entry")), {}, right);
  cancelCall_ = new QPushButton(icon(QStringLiteral("cancel")), {}, right);
  titleRow->addWidget(selectedTitle_, 1);
  for (auto *button : {schema_, call_, cancelCall_}) {
    button->setFlat(true);
    titleRow->addWidget(button);
  }
  rightLayout->addLayout(titleRow);
  selectedDescription_ = new ElidedLabel(right, Qt::ElideRight);
  selectedDescription_->setProperty("statusLine", true);
  rightLayout->addWidget(selectedDescription_);
  parameters_ = new QPlainTextEdit(QStringLiteral("{}"), right);
  parameters_->setFont(Theme::instance().codeFont());
  parameters_->setMaximumHeight(110);
  rightLayout->addWidget(parameters_);
  result_ = new QPlainTextEdit(right);
  result_->setObjectName("mcpResult");
  result_->setReadOnly(true);
  result_->setProperty("readPanel", true);
  result_->setFont(Theme::instance().codeFont());
  rightLayout->addWidget(result_, 1);
  // Keep instructions out of the selectable response and in the UI font.
  auto *hint = emptyStateLabel(*result_, {}, rowIcon("output"));
  hint->setObjectName("mcpResultHint");
  hint->setFont(font());
  const auto showHint = [this, hint] {
    const bool empty = result_->document()->isEmpty();
    hint->setVisible(empty);
    result_->setAccessibleDescription(empty ? hint->text() : QString());
  };
  connect(result_, &QPlainTextEdit::textChanged, hint, showHint);
  catalog_->viewport()->installEventFilter(this);
  result_->viewport()->installEventFilter(this);
  splitter->setStretchFactor(1, 1);
  layout->addWidget(splitter, 1);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);

  connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
    // A tab change is not a refresh of the old catalog.
    catalog_->setCurrentItem(nullptr);
    if (client_.connected() && index == ToolsTab)
      client_.listTools();
    else if (client_.connected() && index == ResourcesTab)
      client_.listResources();
    refreshCatalog();
    refresh();
  });
  connect(catalog_, &QListWidget::currentItemChanged, this,
          &ConnectionsDialog::selectEntry);
  connect(schema_, &QPushButton::clicked, this, &ConnectionsDialog::showSchema);
  connect(call_, &QPushButton::clicked, this, [this] {
    client_.callTool(currentEntry().value("name").toString(),
                     parameters_->toPlainText());
  });
  connect(cancelCall_, &QPushButton::clicked, this, [this] {
    client_.cancelCall(currentEntry().value("id").toString());
  });
  connect(&client_, &McpConnectionManager::changed, this, [this] {
    refreshCatalog();
    refresh();
  });
  connect(&broker_, &GuiSessionBroker::changed, this,
          &ConnectionsDialog::refresh);
  connect(&session_, &Session::stateChanged, this, &ConnectionsDialog::refresh);
  connect(this, &QDialog::finished, token_, &QLineEdit::clear);
  // Sharing the session is not what Return is for: as the first push button
  // it was the default, and Return in the server path pressed it.  The
  // window's main action is the one its server row runs.
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*connect_);
  keepTranslated(*this, [this, sessionLabel, hint, showHint] {
    setWindowTitle(tr("MCP connections"));
    sessionLabel->setText(tr("This NeverD session"));
    copyCredential_->setText(tr("Copy credential path"));
    transport_->setAccessibleName(tr("Transport"));
    arguments_->setPlaceholderText(
        tr("Arguments as JSON, for example [\"--help\"]"));
    arguments_->setAccessibleName(arguments_->placeholderText());
    arguments_->setToolTip(arguments_->placeholderText());
    token_->setPlaceholderText(tr("Bearer token (optional)"));
    token_->setAccessibleName(tr("Bearer token"));
    caFile_->setPlaceholderText(tr("CA certificate path (optional)"));
    caFile_->setAccessibleName(tr("CA certificate path"));
    tabs_->setTabText(ToolsTab, tr("Tools"));
    tabs_->setTabText(ResourcesTab, tr("Resources"));
    tabs_->setTabText(HistoryTab, tr("History"));
    schema_->setText(tr("Schema"));
    call_->setText(tr("Call tool"));
    cancelCall_->setText(tr("Cancel call"));
    // Keep the first rows aligned even on Resources, which has no commands.
    selectedTitle_->setMinimumHeight(tabs_->sizeHint().height());
    selectedTitle_->setMinimumWidth(
        selectedTitle_->fontMetrics().horizontalAdvance(tr("Result")));
    result_->setAccessibleName(tr("Result"));
    hint->setText(
        tr("Select a resource or call a tool to inspect its response."));
    showHint();
    refreshCatalog();
    refresh();
  });
  // Size the catalog once, after translation. Leave later splitter moves
  // to the user.
  splitter->setSizes({qMax(300, tabs_->sizeHint().width()), 680});
}

bool ConnectionsDialog::eventFilter(QObject *watched, QEvent *event) {
  // Connecting disables the field and may focus Disconnect. Consume
  // Return here so the dialog cannot press the newly focused button.
  if (event->type() == QEvent::KeyPress && qobject_cast<QLineEdit *>(watched)) {
    auto *key = static_cast<QKeyEvent *>(event);
    if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
        !(key->modifiers() & ~Qt::KeypadModifier)) {
      event->accept();
      connect_->click();
      return true;
    }
  }
  // A splitter doesn't include a viewport overlay in its minimum height.
  // Reserve the translated hint's wrapped height at the actual pane width,
  // and release it when the hint disappears or the user widens the pane.
  if (event->type() == QEvent::Resize ||
      event->type() == QEvent::LayoutRequest) {
    auto *area = qobject_cast<QAbstractScrollArea *>(watched->parent());
    if (area && watched == area->viewport()) {
      // Don't resize a scroll area halfway through its viewport resize.
      QMetaObject::invokeMethod(
          area,
          [area] {
            auto *viewport = area->viewport();
            if (!viewport->isVisible())
              return;
            const int hint =
                viewport->layout()->totalHeightForWidth(viewport->width());
            const int height = hint + area->height() - viewport->height();
            const int floor =
                height > area->minimumSizeHint().height() ? height : 0;
            if (area->minimumHeight() != floor)
              area->setMinimumHeight(floor);
          },
          Qt::QueuedConnection);
    }
  }
  return WrappingDialog::eventFilter(watched, event);
}

void ConnectionsDialog::refresh() {
  const bool shared = broker_.enabled();
  sharing_->setText(shared ? tr("Disable sharing") : tr("Enable sharing"));
  sharing_->setEnabled(session_.loaded() || shared);
  copyCredential_->setEnabled(shared);
  const QString brokerStatus = broker_.status();
  sharingStatus_->setText(
      !brokerStatus.isEmpty()
          ? brokerStatus
          : tr("Sharing is off. Enabling it grants local agents access to this "
               "session using its private credential file."));
  const bool stdio = transport_->currentIndex() == 0;
  const bool active = client_.hasTransport();
  endpoint_->setPlaceholderText(
      stdio ? tr("Absolute path to server executable")
            : QStringLiteral("https://localhost:8443/mcp"));
  endpoint_->setAccessibleName(endpoint_->placeholderText());
  arguments_->setVisible(stdio);
  token_->setVisible(!stdio);
  caFile_->setVisible(!stdio);
  for (QWidget *field :
       {static_cast<QWidget *>(transport_), static_cast<QWidget *>(endpoint_),
        static_cast<QWidget *>(arguments_), static_cast<QWidget *>(token_),
        static_cast<QWidget *>(caFile_)})
    field->setEnabled(!active);
  connect_->setText(active ? tr("Disconnect") : tr("Connect"));
  connect_->setEnabled(!client_.disconnecting());
  refreshClientStatus();
  const bool tools = tabs_->currentIndex() == ToolsTab;
  const auto entry = currentEntry();
  const bool tool = tools && !entry.isEmpty();
  schema_->setVisible(tools);
  call_->setVisible(tools);
  cancelCall_->setVisible(tabs_->currentIndex() == HistoryTab);
  schema_->setEnabled(tool);
  call_->setEnabled(tool && client_.connected());
  cancelCall_->setEnabled(tabs_->currentIndex() == HistoryTab &&
                          entry.value("status").toString() ==
                              QLatin1String("pending"));
  describe(*selectedTitle_,
           tool ? entry.value("name").toString() : tr("Result"));
  const auto description =
      tool ? entry.value("description").toString() : QString();
  describe(*selectedDescription_, description);
  selectedDescription_->setVisible(!description.isEmpty());
  parameters_->setVisible(tool);
  if (result_->toPlainText() != client_.lastResult())
    result_->setPlainText(client_.lastResult());
}

void ConnectionsDialog::refreshClientStatus() {
  const auto error = invalidArguments_
                         ? tr("Arguments must be a JSON array of strings.")
                         : QString();
  arguments_->setAccessibleDescription(error);
  const auto status = client_.status();
  // Process diagnostics can span many lines. Keep the complete message
  // available without making it the minimum height of the dialog.
  describe(*clientStatus_, invalidArguments_  ? error
                           : status.isEmpty() ? tr("No server connected")
                                              : status);
  setStatusTone(*clientStatus_,
                invalidArguments_ ? QStringLiteral("error") : QString());
}

void ConnectionsDialog::refreshCatalog() {
  const int tab = tabs_->currentIndex();
  const QVariantList entries = tab == ToolsTab       ? client_.tools()
                               : tab == ResourcesTab ? client_.resources()
                                                     : client_.callHistory();
  // Restore by the identity of this catalog, not the displayed text or a
  // call ID on every tab. Never replay a read or reset draft arguments.
  const auto key = tab == ToolsTab       ? "name"
                   : tab == ResourcesTab ? "uri"
                                         : "id";
  const auto current = currentEntry().value(key).toString();
  QSignalBlocker blocker(catalog_);
  catalog_->clear();
  for (const auto &value : entries) {
    const auto entry = value.toMap();
    QString label = entry.value("name").toString();
    if (label.isEmpty())
      label = entry.value("uri").toString();
    if (label.isEmpty())
      label = entry.value("method").toString();
    if (tab == HistoryTab)
      label +=
          QStringLiteral(" — ") + callStatus(entry.value("status").toString());
    auto *item = new QListWidgetItem(label, catalog_);
    const auto description = entry.value("description").toString();
    item->setToolTip(
        plainTip(description.isEmpty() ? label : label + '\n' + description));
    item->setData(Qt::AccessibleDescriptionRole, description);
    item->setData(EntryRole, entry);
    if (!current.isEmpty() && entry.value(key).toString() == current)
      catalog_->setCurrentItem(item);
  }
  QString hint;
  if (entries.isEmpty())
    hint = tab == HistoryTab ? tr("No calls yet.")
           : client_.connected()
               ? tr("No items published by this server.")
               : tr("Connect to a server to list its catalog.");
  catalogHint_->setText(hint);
  catalogHint_->setVisible(entries.isEmpty());
  catalog_->setAccessibleName(tabs_->tabText(tab));
  catalog_->setAccessibleDescription(hint);
  catalog_->setToolTip(hint);
}

void ConnectionsDialog::connectOrDisconnect() {
  invalidArguments_ = false;
  if (client_.hasTransport()) {
    client_.disconnectServer();
    token_->clear();
    refresh();
    return;
  }
  if (transport_->currentIndex() == 0) {
    const auto document = QJsonDocument::fromJson(
        arguments_->text().trimmed().isEmpty() ? QByteArray("[]")
                                               : arguments_->text().toUtf8());
    QStringList arguments;
    bool valid = document.isArray();
    for (const auto &value : document.array()) {
      valid = valid && value.isString();
      arguments.append(value.toString());
    }
    if (!valid) {
      invalidArguments_ = true;
      refreshClientStatus();
      return;
    }
    client_.connectStdio(endpoint_->text(), arguments);
  } else {
    client_.connectHttp(endpoint_->text(), token_->text(), caFile_->text());
  }
  refresh();
}

QVariantMap ConnectionsDialog::currentEntry() const {
  const auto *item = catalog_->currentItem();
  return item ? item->data(EntryRole).toMap() : QVariantMap{};
}

void ConnectionsDialog::selectEntry() {
  const auto entry = currentEntry();
  if (entry.isEmpty())
    return;
  switch (tabs_->currentIndex()) {
  case ToolsTab:
    parameters_->setPlainText(QStringLiteral("{}"));
    break;
  case ResourcesTab:
    client_.readResource(entry.value("uri").toString());
    break;
  default:
    client_.inspectCall(entry.value("id").toString());
    break;
  }
  refresh();
}

void ConnectionsDialog::showSchema() {
  const auto tool = currentEntry();
  auto *dialog = new QDialog(this);
  dialog->setObjectName(QStringLiteral("toolSchemaDialog"));
  dialog->setWindowIcon(icon("pseudocode"));
  dialog->resize(640, 520);
  auto *layout = new QVBoxLayout(dialog);
  // The modeless preview stays with the original tool, not a later selection.
  auto *name = new ElidedLabel(dialog);
  describe(*name, tool.value("name").toString());
  layout->addWidget(name);
  auto *text = new QPlainTextEdit(dialog);
  keepTranslated(*dialog, [dialog, text] {
    dialog->setWindowTitle(tr("Tool input schema"));
    text->setAccessibleName(dialog->windowTitle());
  });
  text->setReadOnly(true);
  text->setProperty("readPanel", true);
  text->setFont(Theme::instance().codeFont());
  text->setPlainText(
      QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(
                                          tool.value("inputSchema").toMap()))
                            .toJson(QJsonDocument::Indented)));
  layout->addWidget(text);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  layout->addWidget(buttons);
  showModelessDialog(dialog, this);
}

} // namespace neverd::gui

#include "ExtensionsView.h"

#include "../Config.h"
#include "EmptyState.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "KeepTranslated.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "ShrinkableRow.h"
#include "Theme.h"

#include <QAction>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QSplitter>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>

namespace neverd::gui {
namespace {
constexpr int IdRole = Qt::UserRole;
constexpr int NamespaceRole = Qt::UserRole + 1;

// Keep all three commands in a narrow dock. Only a pane too small even
// for the icons needs Qt's overflow menu.
class QueryCommands final : public QToolBar {
public:
  using QToolBar::QToolBar;

  int measureLabels() {
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    labeledWidth_ = sizeHint().width();
    fitLabels();
    return labeledWidth_;
  }

protected:
  void resizeEvent(QResizeEvent *event) override {
    fitLabels();
    QToolBar::resizeEvent(event);
  }

private:
  void fitLabels() {
    setToolButtonStyle(width() < labeledWidth_ ? Qt::ToolButtonIconOnly
                                               : Qt::ToolButtonTextBesideIcon);
  }

  int labeledWidth_ = 0;
};

QString queryIcon(const QString &id) {
  if (id == "neverd:metadata")
    return QStringLiteral("about");
  if (id == "neverd:functions")
    return QStringLiteral("functions");
  if (id == "neverd:strings")
    return QStringLiteral("string_item");
  return QStringLiteral("extensions");
}
} // namespace

ExtensionsView::ExtensionsView(Session &session, QWidget *parent)
    : QWidget(parent), session_(session) {
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  auto *splitter = new QSplitter(this);
  auto *left = new QWidget(splitter);
  auto *leftLayout = new QVBoxLayout(left);
  leftLayout->setContentsMargins(4, 4, 4, 4);
  auto *buttonRow = new QueryCommands(left);
  buttonRow->layout()->setContentsMargins(0, 0, 0, 0);
  buttonRow->setObjectName(QStringLiteral("queryCommands"));
  buttonRow->setMovable(false);
  buttonRow->toggleViewAction()->setVisible(false);
  import_ = buttonRow->addAction(icon(QStringLiteral("extensions_import")),
                                 QString());
  run_ = buttonRow->addAction(icon(QStringLiteral("jump_entry")), QString());
  unload_ =
      buttonRow->addAction(icon(QStringLiteral("function_delete")), QString());
  unload_->setObjectName(QStringLiteral("removeQueryGroup"));
  for (auto *button : buttonRow->findChildren<QToolButton *>())
    button->setFocusPolicy(Qt::StrongFocus);
  makeRowShrinkable(*buttonRow);
  leftLayout->addWidget(buttonRow);
  list_ = new QListWidget(left);
  list_->setMinimumWidth(
      ::neverd::limits::gui_config::kExtensionsViewMinimumPaneWidth);
  constexpr int side =
      ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  list_->setIconSize(QSize(side, side));
  list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setItemDelegate(new SecondaryTextDelegate(
      std::nullopt, list_, SecondaryTextDelegate::Hint::FullContrast,
      SecondaryTextDelegate::Priority::Title));
  activateOnReturn(*list_);
  leftLayout->addWidget(list_, 1);
  result_ = new QPlainTextEdit(splitter);
  result_->setMinimumWidth(
      ::neverd::limits::gui_config::kExtensionsViewMinimumPaneWidth);
  result_->setReadOnly(true);
  result_->setFont(Theme::instance().codeFont());
  splitter->setStretchFactor(1, 1);
  layout->addWidget(splitter);
  // The prompt is not part of the result. Keep the code font and copying
  // for actual output, and give the empty pane a normal UI label.
  auto *hint =
      emptyStateLabel(*result_, {}, icon(QStringLiteral("search_text")));
  hint->setObjectName(QStringLiteral("queryResultHint"));
  hint->setFont(font());
  hint->show();
  connect(result_, &QPlainTextEdit::textChanged, hint,
          [this, hint] { hint->setVisible(result_->document()->isEmpty()); });
  keepTranslated(*this, [this, splitter, buttonRow, leftLayout, hint] {
    import_->setText(tr("Import queries…"));
    import_->setIconText(import_->text());
    run_->setText(tr("Run"));
    unload_->setText(tr("Remove group"));
    unload_->setToolTip(tr("Remove all queries in the selected group."));
    list_->setToolTip(tr("Run built-in analysis queries or import query "
                         "definitions from a JSON file."));
    hint->setText(tr("Select a query and choose Run to view its result."));
    result_->setAccessibleDescription(hint->text());
    // Start wide enough for the translated actions, and widen again for a
    // language whose actions are longer, while keeping the pane shrinkable
    // when the user drags its splitter or docks it in a narrow area.
    const auto margins = leftLayout->contentsMargins();
    const int actions =
        buttonRow->measureLabels() + margins.left() + margins.right();
    const QList<int> sizes = splitter->sizes();
    if (sizes.size() != 2 || sizes[0] + sizes[1] <= 0)
      splitter->setSizes({actions, result_->sizeHint().width()});
    else if (sizes[0] < actions)
      splitter->setSizes({actions, std::max(0, sizes[0] + sizes[1] - actions)});
  });
  connect(import_, &QAction::triggered, this, &ExtensionsView::importManifest);
  connect(run_, &QAction::triggered, this, &ExtensionsView::run);
  connect(list_, &QListWidget::itemActivated, this, &ExtensionsView::run);
  connect(unload_, &QAction::triggered, this, [this] {
    if (auto *item = list_->currentItem())
      session_.unregisterContributions(item->data(NamespaceRole).toString());
  });
  connect(list_, &QListWidget::currentItemChanged, this,
          &ExtensionsView::updateButtons);
  connect(&session_, &Session::contributionsChanged, this,
          &ExtensionsView::refresh);
  connect(&session_, &Session::stateChanged, this,
          &ExtensionsView::updateButtons);
  connect(&session_, &Session::contributionResult, this,
          [this](const QJsonObject &result) {
            result_->setPlainText(QString::fromUtf8(
                QJsonDocument(result).toJson(QJsonDocument::Indented)));
          });
  refresh();
}

void ExtensionsView::importManifest() {
  const auto path =
      QFileDialog::getOpenFileName(this, tr("Import analysis queries"), {},
                                   tr("Query definitions (*.json)"));
  if (!path.isEmpty())
    session_.registerContributions(path);
}

void ExtensionsView::refresh() {
  const QString current = list_->currentItem()
                              ? list_->currentItem()->data(IdRole).toString()
                              : QString();
  list_->clear();
  for (const auto &value : session_.contributions()) {
    const auto entry = value.toObject();
    const auto id = entry.value("id").toString();
    const auto title = entry.value("title").toString();
    const auto group = entry.value("namespace").toString();
    const auto source =
        QStringLiteral("%1 · %2").arg(group, entry.value("kind").toString());
    auto *item = new QListWidgetItem(rowIcon(queryIcon(id)), title, list_);
    item->setData(IdRole, id);
    item->setData(NamespaceRole, group);
    item->setData(SecondaryTextDelegate::SecondaryTextRole, source);
    item->setData(Qt::AccessibleDescriptionRole, source);
    item->setToolTip(QStringLiteral("<qt>%1<br>%2</qt>")
                         .arg(title.toHtmlEscaped(), source.toHtmlEscaped()));
    if (id == current)
      list_->setCurrentItem(item);
  }
  updateButtons();
}

void ExtensionsView::updateButtons() {
  const auto *selected = list_->currentItem();
  import_->setEnabled(session_.loaded());
  run_->setEnabled(selected && session_.loaded());
  // The worker reserves the built-in group; only imports can be removed.
  unload_->setEnabled(selected && selected->data(NamespaceRole).toString() !=
                                      QStringLiteral("neverd"));
}

void ExtensionsView::run() {
  if (auto *item = list_->currentItem())
    session_.executeContribution(item->data(IdRole).toString(),
                                 location_ ? location_() : std::nullopt);
}

} // namespace neverd::gui

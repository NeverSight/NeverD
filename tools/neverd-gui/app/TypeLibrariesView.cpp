//===- TypeLibrariesView.cpp - IDA's type libraries window ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "TypeLibrariesView.h"

#include "ChooserView.h"
#include "DiagnosticText.h"
#include "EmptyState.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "KeepTranslated.h"
#include "ModelessDialog.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "ShortcutHint.h"
#include "ShrinkableRow.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QShortcut>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>

namespace neverd::gui {
namespace {

enum Column {
  LibraryColumn,
  OriginColumn,
  DataModelColumn,
  RecordABIColumn,
  TypesColumn,
  PrototypesColumn,
  ConflictsColumn,
  Columns
};

/// The columns of counts, whose numbers and titles stand against their right
/// edge.
constexpr Column CountColumns[] = {TypesColumn, PrototypesColumn,
                                   ConflictsColumn};

/// Keep the name at least as wide as its contents when the dock narrows.
/// A Stretch section alone would shrink it to a sliver before scrolling.
class LibraryTable final : public QTreeWidget {
public:
  using QTreeWidget::QTreeWidget;

protected:
  int sizeHintForColumn(int column) const override {
    const int content = QTreeWidget::sizeHintForColumn(column);
    // Give adjacent metadata (origin, model and ABI) a word of air.
    if (column != LibraryColumn)
      return column < TypesColumn && content > 0
                 ? content + fontMetrics().horizontalAdvance(QLatin1Char('M'))
                 : content;
    int room = viewport()->width();
    for (int i = 1; i < columnCount(); ++i)
      room -= columnWidth(i);
    return std::max(content, room);
  }
};

/// In both lists the description follows the name, before any counts.
class LibraryDelegate final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;

protected:
  void initStyleOption(QStyleOptionViewItem *option,
                       const QModelIndex &index) const override {
    QStyledItemDelegate::initStyleOption(option, index);
    if (index.column() > LibraryColumn && index.column() < TypesColumn)
      option->palette.setColor(QPalette::Text,
                               Theme::instance().chrome("SecondaryText"));
  }
};

} // namespace

TypeLibrariesView::TypeLibrariesView(Session &session, QWidget *parent)
    : QWidget(parent), session_(session) {
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(4, 4, 4, 4);
  auto *commands = new QWidget(this);
  auto *commandLayout = new QHBoxLayout(commands);
  commandLayout->setContentsMargins(0, 0, 0, 0);
  commandLayout->setSpacing(2);
  const QKeySequence addKey(Qt::Key_Insert);
  const QKeySequence removeKey(QKeySequence::Delete);
  const auto commandButton = [&](const char *iconName) {
    auto *button = makeRowTool(commands, icon(QString::fromLatin1(iconName)));
    commandLayout->addWidget(button);
    return button;
  };
  add_ = commandButton("local_types_add");
  add_->setObjectName(QStringLiteral("typeLibrariesAdd"));
  remove_ = commandButton("local_types_delete");
  remove_->setObjectName(QStringLiteral("typeLibrariesRemove"));
  commandLayout->addStretch(1);
  makeRowShrinkable(*commands);
  layout->addWidget(commands);

  table_ = new LibraryTable(this);
  table_->setItemDelegate(new LibraryDelegate(table_));
  table_->setObjectName(QStringLiteral("typeLibrariesList"));
  table_->setColumnCount(Columns);
  for (const Column column : CountColumns)
    table_->headerItem()->setTextAlignment(column,
                                           Qt::AlignRight | Qt::AlignVCenter);
  table_->setRootIsDecorated(false);
  table_->setUniformRowHeights(true);
  table_->setAllColumnsShowFocus(true);
  table_->setContextMenuPolicy(Qt::CustomContextMenu);
  table_->header()->setStretchLastSection(false);
  table_->header()->setSectionResizeMode(LibraryColumn,
                                         QHeaderView::ResizeToContents);
  layout->addWidget(table_, 1);
  empty_ = emptyStateLabel(*table_, {}, icon(QStringLiteral("type_libraries")));
  status_ = new QLabel(this);
  status_->setObjectName(QStringLiteral("typeLibrariesStatus"));
  status_->setProperty("statusLine", true);
  status_->setTextFormat(Qt::PlainText);
  status_->setWordWrap(true);
  layout->addWidget(status_);

  connect(add_, &QToolButton::clicked, this, &TypeLibrariesView::addLibrary);
  connect(remove_, &QToolButton::clicked, this,
          &TypeLibrariesView::removeLibrary);
  // IDA's keys of its list windows: Ins adds, Del removes.
  for (const auto &[key, slot] :
       {std::pair(addKey, &TypeLibrariesView::addLibrary),
        std::pair(removeKey, &TypeLibrariesView::removeLibrary)}) {
    auto *shortcut = new QShortcut(key, table_);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut, &QShortcut::activated, this, slot);
  }
  connect(table_, &QTreeWidget::customContextMenuRequested, this,
          [this, addKey, removeKey](const QPoint &point) {
            QMenu menu(this);
            const auto item = [&](QToolButton *button, const QString &text,
                                  const QKeySequence &key, auto slot) {
              auto *action = menu.addAction(button->icon(), text, this, slot);
              action->setShortcut(key);
              action->setShortcutContext(Qt::WidgetShortcut);
              action->setShortcutVisibleInContextMenu(true);
              action->setEnabled(button->isEnabled());
            };
            item(add_, tr("Add a type library..."), addKey,
                 &TypeLibrariesView::addLibrary);
            item(remove_, tr("Leave the library out"), removeKey,
                 &TypeLibrariesView::removeLibrary);
            menu.exec(table_->viewport()->mapToGlobal(point));
          });
  connect(table_, &QTreeWidget::currentItemChanged, this,
          &TypeLibrariesView::updateButtons);
  connect(&session_, &Session::opened, this, &TypeLibrariesView::reload);
  connect(&session_, &Session::revisionChanged, this,
          &TypeLibrariesView::reload);
  connect(&session_, &Session::unloaded, this, &TypeLibrariesView::reload);
  // The first catalogue arrives asynchronously; no choice is available yet.
  updateButtons();
  // The list is read again in the new language: its origins and its status
  // are worded as it arrives.
  keepTranslated(*this, [this, addKey, removeKey] {
    const auto command = [](QToolButton *button, const QString &text,
                            const QKeySequence &key) {
      button->setToolTip(QStringLiteral("%1 (%2)").arg(
          text, key.toString(QKeySequence::NativeText)));
      setShortcutHint(*button, key);
    };
    command(add_, tr("Add a type library"), addKey);
    command(remove_, tr("Leave the selected library out"), removeKey);
    table_->setHeaderLabels({tr("Library"), tr("Origin"), tr("Data model"),
                             tr("Record ABI"), tr("Types"), tr("Prototypes"),
                             tr("Conflicts")});
    reload();
  });
}

void TypeLibrariesView::showStatus(const QString &text) {
  const bool empty = !table_->topLevelItemCount();
  empty_->setVisible(empty);
  status_->setVisible(!empty);
  (empty ? empty_ : status_)->setText(text);
}

void TypeLibrariesView::reload() {
  if (!session_.loaded()) {
    libraries_ = {};
    added_.clear();
    removed_.clear();
    table_->clear();
    showStatus(tr("Open a program to see the type libraries its types "
                  "join."));
    updateButtons();
    return;
  }
  if (!session_.choosesTypeLibraries()) {
    table_->clear();
    showStatus(tr("This engine joins no type libraries."));
    updateButtons();
    return;
  }
  session_.read(
      QStringLiteral("type_libraries"), {}, this,
      [this](const QJsonObject &payload) { listed(payload); },
      [this](const QString &, const QString &message) { failed(message); });
}

void TypeLibrariesView::listed(const QJsonObject &payload) {
  libraries_ = payload.value(QStringLiteral("libraries")).toArray();
  added_.clear();
  removed_.clear();
  for (const QJsonValue &name :
       payload.value(QStringLiteral("added")).toArray())
    added_.push_back(name.toString());
  for (const QJsonValue &name :
       payload.value(QStringLiteral("removed")).toArray())
    removed_.push_back(name.toString());
  const QString current = table_->currentItem()
                              ? table_->currentItem()->text(LibraryColumn)
                              : QString();
  const bool firstList = !table_->topLevelItemCount();
  table_->clear();
  int joined = 0;
  QStringList problems;
  // The libraries joined, in the order they join: the image's, then the
  // user's.
  for (const bool image : {true, false})
    for (const QJsonValue &value : libraries_) {
      const QJsonObject row = value.toObject();
      const QString name = row.value(QStringLiteral("name")).toString();
      if (!row.value(QStringLiteral("joined")).toBool() ||
          row.value(QStringLiteral("image")).toBool() != image ||
          (!image && !added_.contains(name)))
        continue;
      auto *item = new QTreeWidgetItem(table_);
      // Each library shows its icon before its name, as the lists of the
      // program's objects show theirs.
      item->setIcon(LibraryColumn, rowIcon(QStringLiteral("type_libraries")));
      item->setText(LibraryColumn, name);
      item->setText(OriginColumn, image ? tr("The program") : tr("Added"));
      item->setText(DataModelColumn,
                    row.value(QStringLiteral("dataModel")).toString());
      item->setText(RecordABIColumn,
                    row.value(QStringLiteral("recordABI")).toString());
      if (const QString error = row.value(QStringLiteral("error")).toString();
          !error.isEmpty()) {
        item->setToolTip(LibraryColumn, error);
        problems.push_back(tr("%1 joined nothing: %2").arg(name, error));
      } else {
        item->setText(
            TypesColumn,
            QString::number(row.value(QStringLiteral("types")).toInt()));
        item->setText(
            PrototypesColumn,
            QString::number(row.value(QStringLiteral("prototypes")).toInt()));
        const QJsonArray conflicts =
            row.value(QStringLiteral("conflicts")).toArray();
        item->setText(ConflictsColumn, QString::number(conflicts.size()));
        if (!conflicts.isEmpty()) {
          QStringList names;
          for (const QJsonValue &conflict : conflicts)
            names.push_back(conflict.toString());
          item->setToolTip(ConflictsColumn,
                           tr("Left out, as the program sizes a type they "
                              "hold otherwise: %1")
                               .arg(names.join(QStringLiteral(", "))));
        }
      }
      for (const Column column : CountColumns)
        item->setTextAlignment(column, Qt::AlignRight | Qt::AlignVCenter);
      if (name == current)
        table_->setCurrentItem(item);
      ++joined;
    }
  // Start with the widths of the translated headings and values, then
  // respect the user's adjustments across catalogue updates.
  if (firstList && joined)
    for (int i = 1; i < Columns; ++i)
      table_->resizeColumnToContents(i);
  if (!table_->currentItem() && table_->topLevelItemCount())
    table_->setCurrentItem(table_->topLevelItem(0));
  QString text = joined == 1 ? tr("1 type library joins the program's types.")
                 : joined    ? tr("%n type libraries join the program's types.",
                                  nullptr, joined)
                             : tr("No type library joins the program's types.");
  if (!removed_.isEmpty())
    text += QLatin1Char(' ') +
            tr("Left out: %1.").arg(removed_.join(QStringLiteral(", ")));
  if (!problems.isEmpty())
    text += QLatin1Char(' ') + problems.join(QStringLiteral(" "));
  showStatus(text);
  updateButtons();
}

void TypeLibrariesView::failed(const QString &message) {
  showStatus(tr("The type libraries could not be listed: %1")
                 .arg(workerDiagnostic(message)));
  updateButtons();
}

void TypeLibrariesView::updateButtons() {
  const bool chooses = session_.loaded() && session_.choosesTypeLibraries() &&
                       !session_.readOnly();
  bool another = false;
  for (const QJsonValue &value : libraries_) {
    const QJsonObject row = value.toObject();
    another |= row.value(QStringLiteral("compatible")).toBool() &&
               !row.value(QStringLiteral("joined")).toBool();
  }
  add_->setEnabled(chooses && another);
  remove_->setEnabled(chooses && table_->currentItem() != nullptr);
}

void TypeLibrariesView::addLibrary() {
  if (!add_->isEnabled())
    return;
  // The libraries whose records lay out as the program's that join none of
  // its types now: the image's left out among them.
  const auto epoch = session_.epoch();
  const auto revision = session_.revision();
  auto *dialog = new QDialog(this);
  dialog->setObjectName(QStringLiteral("addTypeLibraryDialog"));
  dialog->setWindowIcon(icon(QStringLiteral("type_libraries")));
  auto *layout = new QVBoxLayout(dialog);
  auto *description = new QLabel(dialog);
  description->setProperty("statusLine", true);
  description->setWordWrap(true);
  layout->addWidget(description);
  auto *choices = new QTreeWidget(dialog);
  choices->setItemDelegate(new LibraryDelegate(choices));
  choices->setSizeAdjustPolicy(
      QAbstractScrollArea::AdjustToContentsOnFirstShow);
  choices->setObjectName(QStringLiteral("typeLibraryChoices"));
  choices->setProperty("readPanel", true);
  choices->setColumnCount(3);
  choices->setTextElideMode(Qt::ElideMiddle);
  choices->setRootIsDecorated(false);
  choices->setAllColumnsShowFocus(true);
  for (const QJsonValue &value : libraries_) {
    const QJsonObject row = value.toObject();
    if (!row.value(QStringLiteral("compatible")).toBool() ||
        row.value(QStringLiteral("joined")).toBool())
      continue;
    auto *item = new QTreeWidgetItem(choices);
    item->setIcon(0, rowIcon(QStringLiteral("type_libraries")));
    item->setText(0, row.value(QStringLiteral("name")).toString());
    item->setToolTip(0, item->text(0));
    item->setText(1, row.value(QStringLiteral("dataModel")).toString());
    item->setText(2, row.value(QStringLiteral("recordABI")).toString());
  }
  choices->setCurrentItem(choices->topLevelItem(0));
  activateOnReturn(*choices);
  keepTranslated(*dialog, [dialog, description, choices] {
    dialog->setWindowTitle(tr("Add a Type Library"));
    description->setText(
        tr("Libraries whose records lay out as the program's:"));
    choices->setAccessibleName(description->text());
    choices->setHeaderLabels(
        {tr("Library"), tr("Data model"), tr("Record ABI")});
  });
  // Measure all three columns with the style's padding before giving any
  // spare width to the name. The model and ABI stay next to each other.
  choices->ensurePolished();
  choices->header()->ensurePolished();
  choices->header()->setStretchLastSection(false);
  choices->header()->resizeSections(QHeaderView::ResizeToContents);
  choices->setMinimumWidth(choices->header()->length() +
                           2 * choices->frameWidth() +
                           choices->style()->pixelMetric(
                               QStyle::PM_ScrollBarExtent, nullptr, choices));
  choices->header()->setSectionResizeMode(LibraryColumn, QHeaderView::Stretch);
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
  auto *add = buttons->button(QDialogButtonBox::Ok);
  keepTranslated(*add, [add] { add->setText(tr("Add")); });

  const int total = choices->topLevelItemCount();
  if (total > 1) {
    auto *filter = makeFilterEdit(dialog);
    filter->setObjectName(QStringLiteral("typeLibraryFilter"));
    auto *count = new QLabel(dialog);
    count->setObjectName(QStringLiteral("typeLibraryCount"));
    count->setProperty("statusLine", true);
    count->setLayoutDirection(Qt::LeftToRight);
    auto *row = new QHBoxLayout;
    row->addWidget(filter, 1);
    row->addWidget(count);
    layout->addLayout(row);
    auto *empty =
        emptyStateLabel(*choices, {}, icon(QStringLiteral("search_text")));
    keepTranslated(*filter, [filter, empty] {
      filter->setPlaceholderText(ChooserView::tr("Quick filter"));
      filter->setAccessibleName(filter->placeholderText());
      empty->setText(ChooserView::tr("No results"));
    });

    // The data model and ABI are common to all compatible libraries.
    auto *names = new SecondaryTextDelegate(std::nullopt, choices);
    choices->setItemDelegateForColumn(LibraryColumn, names);
    auto applyFilter = [=, previous = choices->currentItem()]() mutable {
      const auto words = filter->text().simplified().split(QLatin1Char(' '),
                                                           Qt::SkipEmptyParts);
      names->setSearchWords(words);
      choices->viewport()->update();
      // These rows live for the whole dialog. Remember the last visible
      // choice through a miss, but never leave a hidden row current.
      if (choices->currentItem())
        previous = choices->currentItem();
      QTreeWidgetItem *current = nullptr;
      int visible = 0;
      for (int i = 0; i < total; ++i) {
        auto *item = choices->topLevelItem(i);
        const QString name = item->text(LibraryColumn);
        const bool match =
            std::all_of(words.begin(), words.end(), [&](const QString &word) {
              return name.contains(word, Qt::CaseInsensitive);
            });
        item->setHidden(!match);
        if (match) {
          ++visible;
          if (!current || item == previous)
            current = item;
        }
      }
      choices->setCurrentItem(current);
      if (current)
        choices->scrollToItem(current);
      empty->setVisible(!current);
      add->setEnabled(current != nullptr);
      count->setText(QStringLiteral("%1 / %2").arg(visible).arg(total));
      setStatusTone(*count, current ? QString() : QStringLiteral("miss"));
    };
    applyFilter();
    count->setMinimumWidth(count->sizeHint().width());
    connect(filter, &QLineEdit::textChanged, dialog, applyFilter);
    navigateFromFilter(*filter, *choices);
    QWidget::setTabOrder(filter, choices);
    filter->setFocus();
  }
  layout->addWidget(choices, 1);
  connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  connect(choices, &QTreeWidget::itemActivated, add, &QPushButton::click);
  layout->addWidget(buttons);
  connect(&session_, &Session::revisionChanged, dialog, &QDialog::reject);
  connect(dialog, &QDialog::accepted, this, [this, choices, epoch, revision] {
    if (!choices->currentItem() || !session_.loaded() ||
        session_.epoch() != epoch || session_.revision() != revision)
      return;
    const QString name = choices->currentItem()->text(0);
    QStringList added = added_, removed = removed_;
    // One of the image's libraries the user left out joins again.
    if (!removed.removeAll(name))
      added.push_back(name);
    choose(added, removed);
  });
  showModelessDialog(dialog, this, &session_);
}

void TypeLibrariesView::removeLibrary() {
  if (!remove_->isEnabled() || !table_->currentItem())
    return;
  const QString name = table_->currentItem()->text(LibraryColumn);
  QStringList added = added_, removed = removed_;
  // A library the user added goes; one of the image's is left out.
  if (!added.removeAll(name))
    removed.push_back(name);
  choose(added, removed);
}

void TypeLibrariesView::choose(const QStringList &added,
                               const QStringList &removed) {
  showStatus(tr("Reading the program's types again..."));
  add_->setEnabled(false);
  remove_->setEnabled(false);
  session_.setTypeLibraries(
      added, removed, [this](const QJsonObject &payload) { listed(payload); },
      [this](const QString &, const QString &message) {
        showStatus(tr("The type libraries could not be changed: %1")
                       .arg(workerDiagnostic(message)));
        updateButtons();
      });
}

} // namespace neverd::gui

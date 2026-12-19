//===- IRReferenceDialog.cpp - Browse the IR reference --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The list is the worker's `ir_help` without a name: every operation in
/// teaching order with its category and summary, then the topics. Choosing an
/// entry shows it in an IRHelpView, which asks for it by name.
//===----------------------------------------------------------------------===//

#include "IRReferenceDialog.h"

#include "../ResourceLimits.h"
#include "DialogReturnKey.h"
#include "IRHelpView.h"
#include "Icons.h"
#include "Language.h"
#include "QueryService.h"
#include "Session.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QLineEdit>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
/// The opcode or topic an item names, and the lowercase text a filter reads.
constexpr int NameRole = Qt::UserRole + 1;
constexpr int SearchRole = Qt::UserRole + 2;
} // namespace

IRReferenceDialog::IRReferenceDialog(Session &session, QWidget *parent,
                                     const QString &name,
                                     const std::optional<IRHelpRow> &row)
    : QDialog(parent), session_(session), filter_(makeFilterEdit(this)),
      list_(new QTreeWidget(this)), help_(new IRHelpView(session, this)),
      copy_(new QPushButton(this)) {
  setObjectName(QStringLiteral("irReferenceDialog"));
  setWindowIcon(icon(QStringLiteral("ir")));
  resize(fontMetrics().averageCharWidth() *
             limits::gui::kInstructionInspectorWidthCharacters,
         fontMetrics().height() *
             limits::gui::kInstructionInspectorHeightLines);
  using namespace ::neverd::limits::gui_config;
  auto *layout = new QVBoxLayout(this);
  const auto margin = kLoadQuestionDialogMargin;
  layout->setContentsMargins(margin, margin, margin, margin);
  layout->setSpacing(kLoadQuestionDialogGroupSpacing);

  filter_->setObjectName(QStringLiteral("irReferenceFilter"));
  list_->setObjectName(QStringLiteral("irReferenceList"));
  list_->setHeaderHidden(true);
  list_->setUniformRowHeights(true);
  list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  list_->setSelectionMode(QAbstractItemView::SingleSelection);
  list_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  auto *browse = new QWidget(this);
  auto *browseLayout = new QVBoxLayout(browse);
  browseLayout->setContentsMargins(0, 0, 0, 0);
  browseLayout->setSpacing(kLoadQuestionDialogLineSpacing);
  browseLayout->addWidget(filter_);
  browseLayout->addWidget(list_, 1);
  auto *split = new QSplitter(Qt::Horizontal, this);
  split->setObjectName(QStringLiteral("irReferenceSplitter"));
  split->setChildrenCollapsible(false);
  split->addWidget(browse);
  split->addWidget(help_);
  split->setStretchFactor(0, 1);
  split->setStretchFactor(1, 3);
  split->setSizes({width() / 4, width() * 3 / 4});
  layout->addWidget(split, 1);

  copy_->setObjectName(QStringLiteral("copyIRReference"));
  styleCommandButton(*copy_, QStringLiteral("copy"));
  copy_->setEnabled(false);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  buttons->addButton(copy_, QDialogButtonBox::ActionRole);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*buttons->button(QDialogButtonBox::Close));
  layout->addWidget(buttons);

  connect(filter_, &QLineEdit::textChanged, this, [this] { filterList(); });
  connect(list_, &QTreeWidget::currentItemChanged, this,
          [this](QTreeWidgetItem *current) {
            const auto chosen =
                current ? current->data(0, NameRole).toString() : QString();
            if (!chosen.isEmpty() && chosen != help_->entryName())
              help_->showEntry(chosen);
          });
  connect(help_, &IRHelpView::entryActivated, this,
          [this](const QString &linked) { showEntry(linked); });
  connect(help_, &IRHelpView::documentChanged, this,
          [this] { copy_->setEnabled(help_->shown().found); });
  connect(copy_, &QPushButton::clicked, this,
          [this] { QApplication::clipboard()->setText(help_->shown().plain); });

  applyStyle();
  connect(&Theme::instance(), &Theme::changed, this,
          &IRReferenceDialog::applyStyle);
  retranslate();
  // A worker that starts, restarts or opens a project lists again, if the
  // list has not come yet.
  connect(&session_, &Session::stateChanged, this, [this] {
    if (!listed_)
      loadList();
  });
  connect(&session_.queries(), &QueryService::contextChanged, this, [this] {
    if (!listed_)
      loadList();
  });
  if (!name.isEmpty())
    help_->showEntry(name, row);
  loadList();
}

void IRReferenceDialog::retranslate() {
  setWindowTitle(tr("IR reference"));
  filter_->setPlaceholderText(tr("Filter operations"));
  filter_->setAccessibleName(tr("Filter operations"));
  list_->setAccessibleName(tr("IR operations"));
  copy_->setText(tr("Copy"));
}

void IRReferenceDialog::changeEvent(QEvent *event) {
  QDialog::changeEvent(event);
  if (event->type() != QEvent::LanguageChange)
    return;
  retranslate();
  // The categories and summaries are written in every language, so the list
  // is asked for again in the new one; that waits until every widget has been
  // told of it and the language is saved.
  listed_ = false;
  const QPointer<IRReferenceDialog> self(this);
  QMetaObject::invokeMethod(
      this,
      [self] {
        if (self)
          self->loadList();
      },
      Qt::QueuedConnection);
}

void IRReferenceDialog::applyStyle() {
  // Opcodes read as they do in the IR windows: in the disassembly font and
  // the mnemonic color.
  auto &theme = Theme::instance();
  for (int group = 0; group < list_->topLevelItemCount(); ++group) {
    auto *parent = list_->topLevelItem(group);
    for (int child = 0; child < parent->childCount(); ++child) {
      auto *item = parent->child(child);
      if (item->data(0, SearchRole).toString().isEmpty())
        continue;
      item->setFont(0, theme.codeFont());
      item->setForeground(0, theme.color(ColorRole::ListingMnemonic));
    }
  }
}

void IRReferenceDialog::loadList() {
  if (!session_.connected() || !session_.reportsIRHelp()) {
    // A worker that comes back is asked again.
    listRequested_.clear();
    return;
  }
  // Every request the session has in flight changes its state, which calls
  // this again: a list that is on its way is not asked for a second time.
  const auto language = currentLanguage();
  if (listRequested_ == language)
    return;
  listRequested_ = language;
  const auto generation = ++listGeneration_;
  session_.read(
      QStringLiteral("ir_help"), {{"language", language}}, this,
      [this, generation](const QJsonObject &reply) {
        if (generation == listGeneration_)
          presentList(reply);
      },
      [this, generation](const QString &, const QString &message) {
        if (generation != listGeneration_)
          return;
        listRequested_.clear();
        help_->showFailure(message);
      });
}

void IRReferenceDialog::presentList(const QJsonObject &reply) {
  const auto version = reply.value(QLatin1String("schema_version")).toInt();
  if (version != 1 || !reply.value(QLatin1String("found")).toBool()) {
    help_->showFailure(version != 1
                           ? QStringLiteral("schema_version %1").arg(version)
                           : reply.value(QLatin1String("message")).toString());
    return;
  }
  const QSignalBlocker quiet(list_);
  list_->clear();
  const auto labels = reply.value(QLatin1String("labels")).toObject();

  // One category after another, in the order the operations first name them.
  QHash<QString, QTreeWidgetItem *> categories;
  for (const auto &value : reply.value(QLatin1String("entries")).toArray()) {
    const auto entry = value.toObject();
    const auto opcode = entry.value(QLatin1String("opcode")).toString();
    if (opcode.isEmpty())
      continue;
    auto category = entry.value(QLatin1String("group_name")).toString();
    if (category.isEmpty())
      category = entry.value(QLatin1String("group")).toString();
    auto *&parent = categories[category];
    if (!parent) {
      parent = new QTreeWidgetItem(list_, {category});
      parent->setFlags(Qt::ItemIsEnabled);
    }
    const auto summary = entry.value(QLatin1String("summary")).toString();
    auto *item = new QTreeWidgetItem(parent, {opcode});
    item->setData(0, NameRole, opcode);
    item->setData(
        0, SearchRole,
        (opcode + QLatin1Char('\n') + category + QLatin1Char('\n') + summary)
            .toLower());
    item->setToolTip(0, summary);
  }
  const auto topics = reply.value(QLatin1String("topics")).toArray();
  if (!topics.isEmpty()) {
    auto *parent = new QTreeWidgetItem(
        list_, {labels.value(QLatin1String("topics")).toString()});
    parent->setFlags(Qt::ItemIsEnabled);
    for (const auto &value : topics) {
      const auto topic = value.toObject();
      const auto key = topic.value(QLatin1String("topic")).toString();
      const auto title = topic.value(QLatin1String("title")).toString();
      if (key.isEmpty())
        continue;
      auto *item = new QTreeWidgetItem(parent, {title});
      item->setData(0, NameRole, key);
      item->setToolTip(0, key);
    }
  }
  list_->expandAll();
  listed_ = true;
  applyStyle();
  filterList();
  selectItem(help_->entryName());
}

void IRReferenceDialog::filterList() {
  const auto needle = filter_->text().trimmed().toLower();
  for (int group = 0; group < list_->topLevelItemCount(); ++group) {
    auto *parent = list_->topLevelItem(group);
    bool any = false;
    for (int child = 0; child < parent->childCount(); ++child) {
      auto *item = parent->child(child);
      // A topic is found by its title and its name.
      const auto searched = item->data(0, SearchRole).toString().isEmpty()
                                ? (item->text(0) + QLatin1Char('\n') +
                                   item->data(0, NameRole).toString())
                                      .toLower()
                                : item->data(0, SearchRole).toString();
      const bool matches = needle.isEmpty() || searched.contains(needle);
      item->setHidden(!matches);
      any |= matches;
    }
    parent->setHidden(!any);
  }
}

QTreeWidgetItem *IRReferenceDialog::itemNamed(const QString &name) const {
  for (int group = 0; group < list_->topLevelItemCount(); ++group) {
    auto *parent = list_->topLevelItem(group);
    for (int child = 0; child < parent->childCount(); ++child)
      if (parent->child(child)->data(0, NameRole).toString() == name)
        return parent->child(child);
  }
  return nullptr;
}

void IRReferenceDialog::selectItem(const QString &name) {
  auto *item = name.isEmpty() ? nullptr : itemNamed(name);
  if (!item)
    return;
  // Following a link to what the filter hides shows it.
  if (item->isHidden())
    filter_->clear();
  const QSignalBlocker quiet(list_);
  list_->setCurrentItem(item);
  list_->scrollToItem(item);
}

void IRReferenceDialog::showEntry(const QString &name,
                                  const std::optional<IRHelpRow> &row) {
  selectItem(name);
  help_->showEntry(name, row);
}

} // namespace neverd::gui

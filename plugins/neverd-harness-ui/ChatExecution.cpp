//===- ChatExecution.cpp - Workbench execution history -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ChatExecution.h"

#include <QAction>
#include <QClipboard>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace neverd::gui::pluginui {
namespace {
constexpr int VisibleExecutionRows = 5;
constexpr int CopyFeedbackMs = 1500;
} // namespace

ChatExecution::ChatExecution(QString runId,
                             const ChatTranscript::OpenLink &openLink,
                             const ChatTranscript::RequestExecution &request,
                             const AppearanceContext *appearance,
                             QWidget *parent)
    : QWidget(parent), RunId(std::move(runId)), Color(appearance) {
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 2, 0, 0);
  layout->setSpacing(4);
  Toggle = new QToolButton(this);
  Toggle->setObjectName("NeverDHarnessExecutionToggle");
  // A disclosure, not a toggled tool: its chevron shows whether it is open,
  // so the workbench does not fill it with the checked-tool color. Keyboard
  // focus frames it; a click leaves no frame behind.
  Toggle->setFocusPolicy(Qt::TabFocus);
  Toggle->setIconSize({13, 13});
  Toggle->setCursor(Qt::PointingHandCursor);
  updateChevron();
  Toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  Header = new QHBoxLayout;
  Header->setSpacing(3);
  Header->addWidget(Toggle);
  Header->addStretch();
  layout->addLayout(Header);
  Latest = new QLabel(this);
  Latest->setObjectName("NeverDHarnessExecutionLatest");
  Latest->setTextFormat(Qt::PlainText);
  Latest->setWordWrap(true);
  layout->addWidget(Latest);

  Tree = new QTreeWidget(this);
  Tree->setObjectName("NeverDHarnessExecutionRows");
  Tree->setAccessibleName(ChatTranscript::tr("Tool execution records"));
  Tree->setColumnCount(2);
  Tree->setHeaderHidden(true);
  Tree->setRootIsDecorated(false);
  Tree->setUniformRowHeights(true);
  Tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  Tree->header()->setStretchLastSection(false);
  Tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  Tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  layout->addWidget(Tree);
  Tree->installEventFilter(this);
  Tree->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(Tree, &QTreeWidget::customContextMenuRequested, this,
          [this](const QPoint &pos) {
            auto *item = Tree->itemAt(pos);
            if (!item)
              return;
            const auto text = summary(Tree->indexOfTopLevelItem(item));
            auto *menu = new QMenu(Tree);
            connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
            menu->addAction(
                chatIcon("copy", Color("SecondaryText")),
                QCoreApplication::translate("ExecutionView", "Copy tool call"),
                this, [text] { QGuiApplication::clipboard()->setText(text); });
            menu->popup(Tree->viewport()->mapToGlobal(pos));
          });
  connect(Tree, &QTreeWidget::currentItemChanged, this,
          &ChatExecution::showError);

  connect(Toggle, &QToolButton::clicked, this, [this, request] {
    Expanded = !Expanded;
    if (!Expanded && Failures && Failures->isChecked()) {
      Failures->setChecked(false);
      filter();
    }
    updateChevron();
    if (Expanded && !Received)
      request(RunId);
    refresh();
  });
  connect(Tree, &QTreeWidget::itemActivated, this,
          [openLink](const QTreeWidgetItem *item, int) {
            const auto id = item->data(0, Qt::UserRole).toString();
            if (!id.isEmpty())
              openLink(QUrl(QStringLiteral("nd-evidence://") + id), nullptr);
          });
  refresh();
}

void ChatExecution::reveal() {
  if (!Expanded)
    Toggle->click();
}

void ChatExecution::retranslate() {
  updateChevron();
  if (Failures) {
    Failures->setIcon(chatIcon("filter", Color("IconError")));
    updateCopy();
  }
  Tree->setAccessibleName(ChatTranscript::tr("Tool execution records"));
  for (qsizetype i = 0; i < Records.size(); ++i)
    describe(int(i));
  refresh();
}

void ChatExecution::setInputPhase(const QString &phase) {
  if (InputPhase == phase)
    return;
  InputPhase = phase;
  refresh();
}

void ChatExecution::setState(bool running, const QJsonObject &usage) {
  const auto count = usage.value("executionRows").toInt();
  const auto failed = usage.value("failedTools").toInt();
  if (Running == running && Count == count && Failed == failed)
    return;
  Running = running;
  Count = count;
  Failed = failed;
  for (qsizetype i = 0; i < Records.size(); ++i)
    if (Records[i].value("state") == "running")
      Tree->topLevelItem(int(i))->setText(1, statusText(Records[i]));
  refresh();
}

void ChatExecution::applyRows(qsizetype first, const QJsonArray &entries) {
  if (first < 0 || first > Records.size())
    return;
  Received = true;
  for (qsizetype i = 0; i < entries.size(); ++i) {
    const auto index = first + i;
    const auto record = entries.at(i).toObject();
    if (index == Records.size()) {
      Records.append(record);
      new QTreeWidgetItem(Tree);
    } else {
      LoadedFailures -= Records[index].value("state") == "failed";
      Records[index] = record;
    }
    LoadedFailures += record.value("state") == "failed";
    describe(int(index));
  }
  refresh();
}

void ChatExecution::changeEvent(QEvent *event) {
  QWidget::changeEvent(event);
  if (event->type() == QEvent::LanguageChange)
    retranslate();
  else if (event->type() == QEvent::LayoutDirectionChange ||
           event->type() == QEvent::ApplicationPaletteChange)
    retranslate();
}

void ChatExecution::updateChevron() {
  const auto icon = Expanded          ? "chevron_down-dark"
                    : isRightToLeft() ? "chevron_left-dark"
                                      : "chevron_right-dark";
  Toggle->setIcon(chatIcon(icon, Color("SecondaryText")));
}

void ChatExecution::describe(int index) {
  const auto &record = Records[index];
  auto *item = Tree->topLevelItem(index);
  const auto title = description(record);
  const auto evidence = record.value("evidenceId").toString();
  const auto error = record.value("error").toString();
  item->setText(0, title);
  item->setText(1, statusText(record));
  const bool failed = record.value("state") == "failed";
  item->setHidden(Failures && Failures->isChecked() && !failed);
  item->setForeground(1, failed ? QBrush(Color("IconError")) : QBrush{});
  item->setTextAlignment(1, Qt::AlignTrailing | Qt::AlignVCenter);
  item->setData(0, Qt::UserRole, evidence);
  auto details = title.toHtmlEscaped();
  if (!error.isEmpty())
    details += QStringLiteral("<br>") + error.toHtmlEscaped();
  if (!evidence.isEmpty())
    details += QStringLiteral("<br>") +
               ChatTranscript::tr("Activate this row to open its evidence.")
                   .toHtmlEscaped();
  item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(details));
}

QString ChatExecution::description(const QJsonObject &record) {
  QStringList parts;
  for (const auto *field : {"label", "name", "address"})
    if (const auto value = record.value(field).toString(); !value.isEmpty())
      parts.append(value);
  return parts.join(QStringLiteral(" · "));
}

QString ChatExecution::statusText(const QJsonObject &record) const {
  const auto state = record.value("state").toString();
  QString text;
  if (state == "running")
    return Running ? ChatTranscript::tr("Running")
                   : ChatTranscript::tr("Interrupted");
  if (state == "succeeded")
    text = ChatTranscript::tr("Done");
  else if (state == "failed")
    text = ChatTranscript::tr("Failed");
  else if (state == "cancelled")
    text = ChatTranscript::tr("Stopped");
  else if (state == "skipped")
    text = ChatTranscript::tr("Skipped");
  const auto elapsed = record.value("elapsedMs").toInteger();
  if (elapsed > 0 && elapsed < 1000)
    text =
        ChatTranscript::tr("%1 · %2 ms").arg(text, QLocale().toString(elapsed));
  else if (elapsed >= 1000)
    text = ChatTranscript::tr("%1 · %2 s")
               .arg(text, QLocale().toString(double(elapsed) / 1000, 'f', 1));
  return text;
}

QString ChatExecution::summary(int row) const {
  // Never copy the record object, request arguments or an evidence handle.
  const auto &entry = Records.at(row);
  QString result = description(entry) + " · " + statusText(entry);
  if (const auto error = entry.value("error").toString(); !error.isEmpty())
    result += "\n" + error;
  return result;
}

bool ChatExecution::eventFilter(QObject *object, QEvent *event) {
  if (object == Tree &&
      (event->type() == QEvent::ShortcutOverride ||
       event->type() == QEvent::KeyPress) &&
      static_cast<QKeyEvent *>(event)->matches(QKeySequence::Copy)) {
    auto *item = Tree->currentItem();
    if (item && !item->isHidden()) {
      event->accept();
      if (event->type() == QEvent::KeyPress)
        QGuiApplication::clipboard()->setText(
            summary(Tree->indexOfTopLevelItem(item)));
      return true;
    }
  }
  return QWidget::eventFilter(object, event);
}

void ChatExecution::createActions() {
  // Most turns never need failure controls. Don't allocate the extra row,
  // timer and buttons for each archived reply.
  Failures = new QToolButton(this);
  Failures->setObjectName("NeverDHarnessFailures");
  Failures->setCheckable(true);
  Failures->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  Header->insertWidget(1, Failures);
  connect(Failures, &QToolButton::clicked, this, [this] {
    if (!Expanded)
      reveal();
    filter();
    refresh();
  });
  CopyFailures = new QToolButton(this);
  CopyFailures->setObjectName("NeverDHarnessCopyFailures");
  Header->addWidget(CopyFailures);
  for (auto *button : {Failures, CopyFailures}) {
    button->setFocusPolicy(Qt::TabFocus);
    button->setAttribute(Qt::WA_MacShowFocusRect, false);
    button->setCursor(Qt::PointingHandCursor);
    button->setIconSize({14, 14});
  }
  Feedback = new QTimer(this);
  Feedback->setSingleShot(true);
  connect(Feedback, &QTimer::timeout, this, &ChatExecution::updateCopy);
  Failures->setIcon(chatIcon("filter", Color("IconError")));
  updateCopy();
  connect(CopyFailures, &QToolButton::clicked, this,
          &ChatExecution::copyFailed);

  Error = new QLabel(this);
  Error->setObjectName("NeverDHarnessCallFailure");
  Error->setTextFormat(Qt::PlainText);
  Error->setTextInteractionFlags(Qt::TextSelectableByMouse);
  Error->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
  Error->setWordWrap(true);
  layout()->addWidget(Error);
}

void ChatExecution::filter() {
  QTreeWidgetItem *first = nullptr;
  for (int i = 0; i < Tree->topLevelItemCount(); ++i) {
    auto *item = Tree->topLevelItem(i);
    const bool failure = Records[i].value("state") == "failed";
    item->setHidden(Failures->isChecked() && !failure);
    if (!first && failure)
      first = item;
  }
  if (Failures->isChecked() &&
      (!Tree->currentItem() || Tree->currentItem()->isHidden()))
    Tree->setCurrentItem(first);
}

void ChatExecution::showError() {
  if (!Error)
    return;
  auto *current = Tree->currentItem();
  const auto text = Expanded && current && !current->isHidden()
                        ? Records.at(Tree->indexOfTopLevelItem(current))
                              .value("error")
                              .toString()
                        : QString{};
  Error->setText(text);
  Error->setVisible(!text.isEmpty());
}

void ChatExecution::copyFailed() {
  QStringList rows;
  for (int i = 0; i < Records.size(); ++i)
    if (Records.at(i).value("state") == "failed")
      rows.append(summary(i));
  if (rows.isEmpty())
    return;
  QGuiApplication::clipboard()->setText(rows.join("\n\n"));
  Feedback->start(CopyFeedbackMs);
  updateCopy();
}

void ChatExecution::updateActions() {
  const auto count = std::max(Failed, LoadedFailures);
  if (count && !Failures)
    createActions();
  if (!Failures)
    return;
  if (!count && Failures->isChecked()) {
    Failures->setChecked(false);
    filter();
  }
  Failures->setVisible(count > 0);
  Failures->setText(ChatTranscript::tr("Failed") + " · " +
                    QString::number(count));
  Failures->setToolTip(
      Failures->isChecked()
          ? QCoreApplication::translate("ExecutionView", "Clear filter")
          : QCoreApplication::translate("ExecutionView",
                                        "Show failed calls only"));
  Failures->setAccessibleName(Failures->toolTip() + " · " +
                              QString::number(count));
  CopyFailures->setVisible(Expanded && LoadedFailures > 0);
  showError();
}

void ChatExecution::updateCopy() {
  const bool done = Feedback->isActive();
  CopyFailures->setIcon(chatIcon(done ? "check" : "copy",
                                 Color(done ? "IconEdit" : "SecondaryText")));
  CopyFailures->setToolTip(
      done ? QCoreApplication::translate("ChatTranscript", "Copied")
           : QCoreApplication::translate("ExecutionView", "Copy failed calls"));
  CopyFailures->setAccessibleName(CopyFailures->toolTip());
}

void ChatExecution::refresh() {
  const auto count = std::max<qsizetype>(Count, Records.size());
  auto label = count ? ChatTranscript::tr("Execution · %1").arg(count)
                     : ChatTranscript::tr("Execution");
  updateActions();
  Toggle->setText(label);
  // Do not paint a disclosure for an empty, still-streaming text reply.
  // A historical row with no summary remains expandable on demand.
  setVisible(!Running || count || Expanded);
  const bool expanded = Expanded;
  QString latest;
  const bool filtering = Failures && Failures->isChecked();
  const auto visible = filtering ? LoadedFailures : Tree->topLevelItemCount();
  if (expanded && !visible)
    latest = Running ? ChatTranscript::tr("Waiting for tool calls…")
                     : ChatTranscript::tr("No tool calls.");
  else if (!expanded && Running && !Records.isEmpty()) {
    // An input receipt is not a completed task. Leave it in the expanded
    // trace, but show only the live phase in the collapsed view.
    const auto &last = Records.last();
    latest = last["inputApplied"].toBool()
                 ? InputPhase
                 : description(last) + QStringLiteral(" · ") + statusText(last);
  }
  Latest->setText(latest);
  Latest->setVisible(!latest.isEmpty());
  Tree->setVisible(expanded && visible);
  if (expanded && visible) {
    const int rows = std::min(visible, VisibleExecutionRows);
    const int rowHeight = Tree->sizeHintForRow(0);
    Tree->setFixedHeight(rows *
                             std::max(rowHeight, Tree->fontMetrics().height()) +
                         (Tree->height() - Tree->viewport()->height()));
  }
}

} // namespace neverd::gui::pluginui

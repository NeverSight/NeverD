//===- ChatFind.cpp - Workbench chat search -------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Filter rendered text by speaker and case without editing the draft.
//===----------------------------------------------------------------------===//

#include "ChatFind.h"

#include <QActionGroup>
#include <QCoreApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QToolButton>

namespace neverd::gui::pluginui {
ChatFind::ChatFind(const AppearanceContext *appearance, QWidget *parent)
    : QWidget(parent), Color(appearance) {
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(5);
  Field = new QLineEdit(this);
  Field->setObjectName("NeverDHarnessFind");
  Field->setProperty("neverdSearchField", true);
  Field->setMinimumWidth(0);
  layout->addWidget(Field, 1);
  Count = new QLabel(this);
  Count->setObjectName("NeverDHarnessFindCount");
  Count->setTextFormat(Qt::PlainText);
  Count->hide();
  layout->addWidget(Count);
  Options = new QToolButton(this);
  Options->setObjectName("NeverDHarnessFindOptions");
  Options->setIconSize({15, 15});
  Options->setAutoRaise(true);
  Options->setCursor(Qt::PointingHandCursor);
  Options->setFocusPolicy(Qt::TabFocus);
  layout->addWidget(Options);
  Menu = new QMenu(Options);
  auto *speakers = new QActionGroup(Menu);
  const auto option = [this](const char *key) {
    auto *action = Menu->addAction(QString{});
    action->setObjectName(QStringLiteral("NeverDHarnessFind:") + key);
    action->setCheckable(true);
    return action;
  };
  All = speakers->addAction(option("all"));
  Questions = speakers->addAction(option("questions"));
  Replies = speakers->addAction(option("replies"));
  All->setChecked(true);
  Menu->addSeparator();
  Exact = option("case");
  updateOptions();
  connect(Options, &QToolButton::clicked, this, &ChatFind::showOptions);
  connect(Menu, &QMenu::triggered, this, [this] {
    updateOptions();
    emit changed();
    Field->setFocus(Qt::OtherFocusReason);
  });
  connect(Field, &QLineEdit::textChanged, this, &ChatFind::changed);
}

void ChatFind::showOptions() {
  const int x =
      isRightToLeft() ? 0 : Options->width() - Menu->sizeHint().width();
  Menu->popup(Options->mapToGlobal(QPoint(x, Options->height() + 4)));
}

void ChatFind::reset() {
  Menu->close();
  All->setChecked(true);
  Exact->setChecked(false);
  updateOptions();
  Field->clear();
}

void ChatFind::changeEvent(QEvent *event) {
  QWidget::changeEvent(event);
  if (event->type() == QEvent::LanguageChange ||
      event->type() == QEvent::ApplicationPaletteChange)
    updateOptions();
}

void ChatFind::updateOptions() {
  All->setText(QCoreApplication::translate("ChatFindBar", "All messages"));
  Questions->setText(
      QCoreApplication::translate("ChatFindBar", "Questions only"));
  Replies->setText(QCoreApplication::translate("ChatFindBar", "Replies only"));
  Exact->setText(QCoreApplication::translate("ChatFindBar", "Match case"));
  QStringList help{
      QCoreApplication::translate("ChatFindBar", "Search options")};
  for (const auto *action : {Questions, Replies, Exact})
    if (action->isChecked())
      help.append(action->text());
  const auto description = help.join(" · ");
  Options->setToolTip(
      description + "  " +
      QKeySequence("Alt+Down").toString(QKeySequence::NativeText));
  Options->setAccessibleName(description);
  Options->setIcon(chatIcon(
      "filter", Color(help.size() > 1 ? "IconNavigation" : "SecondaryText")));
}

ChatTranscript::Query ChatFind::query() const {
  using Role = ChatTranscript::Role;
  const auto role = Questions->isChecked() ? Role::Questions
                    : Replies->isChecked() ? Role::Replies
                                           : Role::All;
  return {Field->text(), role,
          Exact->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive};
}

void ChatFind::display(QLineEdit *field, QLabel *label, qsizetype current,
                       qsizetype count) {
  const auto numbers =
      QString::number(current) + " / " + QString::number(count);
  const auto feedback =
      field->text().isEmpty() ? QString{}
      : count                 ? numbers
              : QCoreApplication::translate("WorkspaceSettings", "No matches");
  // The query has priority over a long translation in narrow panels.
  label->setText(!count && label->fontMetrics().horizontalAdvance(feedback) >
                               field->parentWidget()->width() / 3
                     ? numbers
                     : feedback);
  label->setVisible(!feedback.isEmpty());
  field->setAccessibleDescription(feedback);
  field->setToolTip(feedback);
}
} // namespace neverd::gui::pluginui

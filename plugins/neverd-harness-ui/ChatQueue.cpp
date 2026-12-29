//===- ChatQueue.cpp - Workbench follow-ups -------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Manage pending follow-ups through the existing runtime queue.
//===----------------------------------------------------------------------===//

#include "ChatQueue.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QKeySequence>
#include <QMenu>
#include <QStyle>
#include <QToolButton>
#include <algorithm>

namespace neverd::gui::pluginui {
namespace {
void describe(QToolButton *button, const QString &title,
              const QString &key = {}, bool primary = false) {
  button->setText(primary ? title + QStringLiteral("  ↵") : title);
  button->setAccessibleName(title);
  auto hint = title;
  if (!key.isEmpty()) {
    auto keys = QKeySequence(key).toString(QKeySequence::NativeText);
    if (primary)
      keys.prepend(QKeySequence("Return").toString(QKeySequence::NativeText) +
                   " / ");
    button->setAccessibleDescription(keys);
    hint += " · " + keys;
    if (primary)
      hint += "\n⋯ → " +
              QCoreApplication::translate("WorkspaceSettings",
                                          "Enter while a task is running");
  }
  button->setToolTip(hint);
}
} // namespace

ChatQueue::ChatQueue(const AppearanceContext *appearance, QWidget *parent)
    : QWidget(parent), Color(appearance) {
  setObjectName("NeverDHarnessFollowUps");
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(3);
  auto button = [&](const char *name) {
    auto *item = new QToolButton(this);
    item->setObjectName(QLatin1String(name));
    item->setCursor(Qt::PointingHandCursor);
    item->setAutoRaise(true);
    item->setIconSize({15, 15});
    item->setFocusPolicy(Qt::TabFocus);
    layout->addWidget(item);
    return item;
  };
  Summary = button("NeverDHarnessQueue");
  Summary->setToolButtonStyle(Qt::ToolButtonTextOnly);
  Menu = new QMenu(Summary);
  Menu->setObjectName("NeverDHarnessQueueMenu");
  connect(Summary, &QToolButton::clicked, this, &ChatQueue::openMenu);
  Pause = button("NeverDHarnessQueuePause");
  Pause->setCheckable(true);
  connect(Pause, &QToolButton::clicked, this, [this] {
    // The checkmark represents the acknowledged state, not a pending click.
    Pause->setChecked(Paused);
    if (!Entries.isEmpty())
      emit change(Entries.first().toObject()["key"].toString(),
                  Paused ? "resume" : "pause");
  });
  layout->addStretch();
  Steer = button("NeverDHarnessSteer");
  Enqueue = button("NeverDHarnessEnqueue");
  EnterAction = Enqueue;
  Enqueue->setProperty("enterAction", true);
  connect(Steer, &QToolButton::pressed, this, [this] { Pressed = Run; });
  connect(Steer, &QToolButton::clicked, this, [this] {
    if (Pressed == Run)
      emit followUp("steer");
  });
  connect(Enqueue, &QToolButton::clicked, this,
          [this] { emit followUp("queue"); });
  retranslate();
  hide();
}

void ChatQueue::retranslate() {
  describe(
      Steer,
      QCoreApplication::translate("Conversation", "Add to the current task"),
      "Alt+Return", enterSteers());
  describe(
      Enqueue,
      QCoreApplication::translate("Conversation", "Queue for the next round"),
      "Ctrl+Shift+Return", !enterSteers());
  Steer->setIcon(chatIcon(
      "comment", Color(enterSteers() ? "IconNavigation" : "SecondaryText")));
  Enqueue->setIcon(
      chatIcon("start_previous",
               Color(enterSteers() ? "SecondaryText" : "IconNavigation")));
  describe(Pause,
           Paused ? QCoreApplication::translate("InputQueue", "Resume queue")
                  : QCoreApplication::translate("InputQueue", "Pause queue"));
  Pause->setIcon(chatIcon(Paused ? "forward" : "patch_nop",
                          Color(Paused ? "IconNavigation" : "SecondaryText")));
  describe(
      Summary,
      (Paused ? QCoreApplication::translate("InputQueue", "Queued: %1 · Paused")
              : QCoreApplication::translate("InputQueue", "Queued: %1"))
          .arg(Entries.size()));
  fit();
}

void ChatQueue::replace(const QJsonArray &entries, bool paused) {
  Menu->close();
  Entries = entries;
  Paused = paused;
  Pause->setChecked(Paused);
  Summary->setProperty("count", Entries.size());
  retranslate();
}

void ChatQueue::setTurn(const QString &run, bool legacy) {
  if (Run != run)
    Menu->close();
  Run = run;
  Legacy = legacy;
}

void ChatQueue::display(bool running, bool canCompose, bool enabled,
                        bool canSteer, bool preferSteer) {
  Summary->setVisible(!empty());
  Pause->setVisible(!empty());
  Pause->setEnabled(Paused || running);
  const bool steer = canSteer && running && (Legacy || !Run.isEmpty());
  Steer->setVisible(steer && canCompose);
  Enqueue->setVisible(canCompose && (running || Paused));
  setEnabled(enabled);
  setVisible(!empty() || !Enqueue->isHidden());
  auto *enter = preferSteer && steer ? Steer : Enqueue;
  if (EnterAction != enter) {
    EnterAction = enter;
    for (auto *button : {Steer, Enqueue}) {
      button->setProperty("enterAction", button == enter);
      button->style()->unpolish(button);
      button->style()->polish(button);
    }
    retranslate();
  } else {
    fit();
  }
}

void ChatQueue::submitDefault() {
  // Use the same eligibility and captured turn as a click on the marked action.
  if (!EnterAction->isHidden())
    EnterAction->click();
}

void ChatQueue::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  fit();
}

void ChatQueue::fit() {
  // Drop action captions before sacrificing the number or the draft.
  int room = width() - 12;
  for (auto *button : {Steer, Enqueue, Pause})
    if (!button->isHidden())
      room -= button->iconSize().width() + 16;
  if (!Summary->isHidden()) {
    const auto title = Summary->accessibleName();
    Summary->setText(fontMetrics().horizontalAdvance(title) + 16 <= room
                         ? title
                         : QString::number(Entries.size()));
    room -= Summary->sizeHint().width();
  }
  for (auto *button : {EnterAction, enterSteers() ? Enqueue : Steer}) {
    if (button->isHidden())
      continue;
    const int extra =
        button->fontMetrics().horizontalAdvance(button->text()) + 10;
    button->setToolButtonStyle(room >= extra ? Qt::ToolButtonTextBesideIcon
                                             : Qt::ToolButtonIconOnly);
    if (room >= extra)
      room -= extra;
  }
}

bool ChatQueue::contains(const QString &key) const {
  return std::any_of(Entries.cbegin(), Entries.cend(), [&](const auto &row) {
    return row.toObject()["key"] == key;
  });
}

QString ChatQueue::message(const QString &key) const {
  for (const auto &row : Entries)
    if (row.toObject()["key"] == key)
      return row.toObject()["text"].toString();
  return {};
}

void ChatQueue::openMenu() {
  if (!isEnabled() || empty())
    return;
  Menu->clear();
  // Submenus own copies of row actions; never retain previous queue text.
  qDeleteAll(Menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly));
  const auto measure = std::clamp(width() - 70, 160, 400);
  for (qsizetype i = 0; i < Entries.size(); ++i) {
    const auto row = Entries.at(i).toObject();
    const auto key = row["key"].toString();
    const auto count = row["imageCount"].toInt();
    const auto prefix =
        count ? QStringLiteral("▧ ×%1  ").arg(count) : QString{};
    auto title = Menu->fontMetrics().elidedText(
        prefix + row["text"].toString().simplified(), Qt::ElideRight, measure);
    auto *commands = Menu->addMenu(QString::number(i + 1) + "   " +
                                   title.replace("&", "&&"));
    const auto option = [&](const char *icon, const QString &title,
                            const QString &action, bool enabled = true) {
      auto *item = commands->addAction(
          chatIcon(icon,
                   Color(action == "discard" ? "IconError" : "SecondaryText")),
          title, this, [this, key, action] { emit change(key, action); });
      item->setObjectName("NeverDHarnessQueue:" + action);
      item->setEnabled(enabled);
    };
    if (!count && !Run.isEmpty()) {
      auto *promoteItem = commands->addAction(
          chatIcon("comment", Color("IconNavigation")),
          QCoreApplication::translate("Conversation",
                                      "Add to the current task"),
          this, [this, key, run = Run] { emit promote(key, run); });
      promoteItem->setObjectName("NeverDHarnessQueue:steer");
    }
    option(
        "rename",
        Paused
            ? QCoreApplication::translate("InputQueue", "Edit queued message")
            : QCoreApplication::translate("InputQueue", "Pause queue and edit"),
        "edit", !row["text"].toString().isEmpty());
    if (Entries.size() > 1) {
      option("up", QCoreApplication::translate("InputQueue", "Move up"), "up",
             i > 0);
      option("down", QCoreApplication::translate("InputQueue", "Move down"),
             "down", i + 1 < Entries.size());
    }
    commands->addSeparator();
    option("list_remove",
           QCoreApplication::translate("InputQueue", "Remove from queue"),
           "discard");
  }
  const int x = layoutDirection() == Qt::RightToLeft
                    ? Summary->width() - Menu->sizeHint().width()
                    : 0;
  Menu->popup(Summary->mapToGlobal(QPoint(x, -Menu->sizeHint().height() - 4)));
}
} // namespace neverd::gui::pluginui

//===- ChatModelField.cpp - On-demand workbench model list --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ChatModelField.h"

#include "ChatPicker.h"
#include "ChatShortcuts.h"

#include <QAction>
#include <QCoreApplication>
#include <QEvent>
#include <QJsonObject>
#include <QSet>
#include <QStyle>
#include <QToolButton>
#include <algorithm>
#include <utility>

namespace neverd::gui::pluginui {
ChatModelField::ChatModelField(const AppearanceContext *appearance,
                               QWidget *parent)
    : QLineEdit(parent), Color(appearance), Arrow(new QToolButton(this)),
      Refresh(new QAction(this)) {
  setObjectName("NeverDHarnessModelId");
  setProperty("neverdSearchField", true);
  Arrow->setObjectName("NeverDHarnessModelList");
  Arrow->setAutoRaise(true);
  Arrow->setCursor(Qt::PointingHandCursor);
  Arrow->setFocusPolicy(Qt::TabFocus);
  Arrow->setIconSize({13, 13});
  Refresh->setObjectName("NeverDHarnessRefreshModels");
  connect(Arrow, &QToolButton::clicked, this, &ChatModelField::choose);
  connect(this, &QLineEdit::textEdited, this, [this] { PinModel = true; });
  connect(Refresh, &QAction::triggered, this, &ChatModelField::fetch);
  refreshIcons();
}

void ChatModelField::bind(ChatPicker &picker, ChatShortcuts &keys) {
  Picker = &picker;
  picker.installEventFilter(this);
  for (const auto &key : {QKeySequence(Qt::Key_Down), QKeySequence("Alt+Down")})
    keys.bind(this, key, [this] { choose(); });
}

void ChatModelField::begin(const QJsonObject &options,
                           const QJsonObject &session, bool remote) {
  Remote = remote;
  Session = session;
  Current = options;
  const auto overrides = session["overrides"].toObject();
  PinModel = overrides.contains("model");
  DraftEffort = overrides["effort"].toVariant();
  setText(options["model"].toString());
  emit choicesChanged();
}

// Only the CLI decides how a provider's levels map to the wire. A new
// manually typed ID must not inherit the previous model's restrictions.
QJsonArray ChatModelField::levels() const {
  const auto id = text().trimmed();
  if (id == Session["globalModel"].toString())
    return Session["globalLevels"].toArray();
  if (const auto it = Offered.constFind(id); it != Offered.cend())
    return it.value();
  if (id == Current["model"].toString())
    return Current["levels"].toArray();
  return Session["manualLevels"].toArray();
}

QVariant ChatModelField::effort() const {
  // Preview Auto if necessary. Typing part of an ID and then returning
  // to the original choice must not erase the pinned level.
  if (Remote && DraftEffort.isValid() &&
      !levels().contains(DraftEffort.toString()))
    return QString{};
  return DraftEffort;
}

void ChatModelField::setEffort(const QVariant &effort) {
  DraftEffort = effort;
  emit choicesChanged();
}

QJsonObject ChatModelField::overrides() const {
  QJsonObject result;
  const auto id = text().trimmed();
  if (PinModel || id != Session["globalModel"].toString())
    result["model"] = id;
  if (const auto pick = effort(); pick.isValid())
    result["effort"] = pick.toString();
  return result;
}

void ChatModelField::refreshIcons() {
  const auto label =
      QCoreApplication::translate("ModelSettings", "Choose a model");
  Arrow->setToolTip(label);
  Arrow->setAccessibleName(label);
  Arrow->setIcon(chatIcon(Picker && Picker->suggesting() && Picker->isVisible()
                              ? "chevron_up-dark"
                              : "chevron_down-dark",
                          Color.secondary()));
  Refresh->setText(tr("Refresh models"));
  Refresh->setIcon(chatIcon("refresh", Color("IconList")));
}

void ChatModelField::placeArrow() {
  setAlignment(Qt::AlignVCenter | Qt::AlignAbsolute |
               (isRightToLeft() ? Qt::AlignRight : Qt::AlignLeft));
  const int side = std::clamp(height() - 4, 0, 28);
  Arrow->setGeometry(QStyle::visualRect(
      layoutDirection(), rect(),
      QRect(width() - side - 3, (height() - side) / 2, side, side)));
  setTextMargins(isRightToLeft() ? side : 0, 0, isRightToLeft() ? 0 : side, 0);
}

void ChatModelField::resizeEvent(QResizeEvent *event) {
  QLineEdit::resizeEvent(event);
  placeArrow();
}

void ChatModelField::changeEvent(QEvent *event) {
  QLineEdit::changeEvent(event);
  if (event->type() == QEvent::LayoutDirectionChange)
    placeArrow();
  if (event->type() == QEvent::LanguageChange)
    refreshIcons();
  if (event->type() == QEvent::ReadOnlyChange)
    Arrow->setEnabled(!isReadOnly());
}

// A temporary hide while detaching the card isn't the end of the edit.
void ChatModelField::finish() {
  if (Fetching || !Catalog.isEmpty()) {
    Fetching = false;
    Catalog = {};
    Offered.clear();
    emit cancelList(false);
  }
  if (Picker->suggesting())
    Picker->dismiss(false);
}

// Escape closes just the picker. A completed catalog is reusable while
// editing this field; a pending one cannot reopen it on a late reply.
bool ChatModelField::eventFilter(QObject *object, QEvent *event) {
  if (object == Picker && Picker->suggesting()) {
    if (event->type() == QEvent::Show || event->type() == QEvent::Hide)
      refreshIcons();
    if (event->type() == QEvent::Hide && std::exchange(Fetching, false))
      emit cancelList(!Catalog.isEmpty());
  }
  return QLineEdit::eventFilter(object, event);
}

void ChatModelField::choose() {
  if (isReadOnly())
    return;
  if (Picker->suggesting())
    Picker->dismiss();
  else if (Remote && Catalog.isEmpty())
    fetch();
  else
    display();
}

void ChatModelField::fetch() {
  Fetching = true;
  display(QCoreApplication::translate("ModelSettings", "Fetching…"));
  emit requestList(++Generation);
}

void ChatModelField::receive(const QJsonObject &message) {
  if (!Fetching || message["requestId"].toInt() != Generation)
    return;
  Fetching = false;
  const bool failed = message["failed"].toBool();
  if (!failed) {
    Catalog = message["models"].toArray();
    Offered.clear();
    for (const auto &entry : std::as_const(Catalog)) {
      const auto row = entry.toObject();
      if (row.contains("levels"))
        Offered.insert(row["id"].toString(), row["levels"].toArray());
    }
    emit choicesChanged();
  }
  display(failed ? tr("Could not load models. Retry or enter an ID manually.")
                 : QString{});
}

void ChatModelField::display(const QString &notice) {
  ChatPicker::Options rows;
  QSet<QString> seen;
  const auto current = text().trimmed();
  const auto add = [&](const QString &id, const QString &detail = {}) {
    if (id.isEmpty() || seen.contains(id))
      return;
    seen.insert(id);
    rows.append({id,
                 id == current ? "check" : "",
                 "IconEdit",
                 [this, id](const QString &) {
                   PinModel = true;
                   setText(id);
                 },
                 {},
                 {},
                 detail});
  };
  for (const auto &value : std::as_const(Catalog)) {
    const auto item = value.toObject();
    add(item["id"].toString(), item["displayName"].toString());
  }
  add(Session["globalModel"].toString());
  for (const auto &entry : Session["models"].toArray())
    add(entry.toString());
  Refresh->setEnabled(!Fetching);
  Picker->suggest(this, std::move(rows),
                  QCoreApplication::translate("ModelPicker", "Search models"),
                  notice, Remote ? Refresh : nullptr);
}
} // namespace neverd::gui::pluginui

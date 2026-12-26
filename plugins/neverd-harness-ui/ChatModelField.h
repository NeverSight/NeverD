//===- ChatModelField.h - Model for one workbench chat ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Edit an exact server ID. Picking a row fills this field, never the draft
/// or the global profile. Only the enclosing command commits the ID.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATMODELFIELD_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATMODELFIELD_H

#include "ChatStyle.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>

class QToolButton;

namespace neverd::gui::pluginui {
class ChatPicker;
class ChatShortcuts;
class ChatModelField final : public QLineEdit {
  Q_OBJECT
public:
  ChatModelField(const AppearanceContext *appearance, QWidget *parent);
  void bind(ChatPicker &picker, ChatShortcuts &keys);
  void begin(const QJsonObject &options, const QJsonObject &session,
             bool remote);
  void finish();
  QJsonArray levels() const;
  QVariant effort() const;
  void setEffort(const QVariant &effort);
  QJsonObject overrides() const;
  void receive(const QJsonObject &message);
  void refreshIcons();

signals:
  void choicesChanged();
  void requestList(int requestId);
  void cancelList(bool keepChoices);

protected:
  void changeEvent(QEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  bool eventFilter(QObject *object, QEvent *event) override;

private:
  void placeArrow();
  void choose();
  void fetch();
  void display(const QString &notice = {});

  Colors Color;
  QToolButton *Arrow;
  QAction *Refresh;
  ChatPicker *Picker = nullptr;
  QJsonObject Session, Current;
  QJsonArray Catalog;
  QHash<QString, QJsonArray> Offered;
  QVariant DraftEffort;
  bool PinModel = false;
  int Generation = 0;
  bool Remote = false;
  bool Fetching = false;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATMODELFIELD_H

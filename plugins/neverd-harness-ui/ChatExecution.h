//===- ChatExecution.h - Workbench execution history ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lazy trace disclosure for one answer, using only the workbench's public
/// summary fields. A filter changes the view, not row or evidence identity.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATEXECUTION_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATEXECUTION_H

#include "ChatStyle.h"
#include "ChatTranscript.h"

class QHBoxLayout;
class QLabel;
class QTreeWidget;

namespace neverd::gui::pluginui {
class ChatExecution final : public QWidget {
public:
  ChatExecution(QString runId, const ChatTranscript::OpenLink &openLink,
                const ChatTranscript::RequestExecution &request,
                const AppearanceContext *appearance, QWidget *parent);
  bool hasRecords() const { return !Records.isEmpty(); }
  void reveal();
  void retranslate();
  void setState(bool running, const QJsonObject &usage);
  void setInputPhase(const QString &phase);
  void applyRows(qsizetype first, const QJsonArray &entries);

private:
  void changeEvent(QEvent *event) override;
  void updateChevron();
  void describe(int index);
  static QString description(const QJsonObject &record);
  QString statusText(const QJsonObject &record) const;
  void refresh();
  bool eventFilter(QObject *object, QEvent *event) override;
  void createActions();
  void filter();
  void showError();
  QString summary(int row) const;
  void copyFailed();
  void updateCopy();
  void updateActions();

  QString RunId;
  QString InputPhase;
  Colors Color;
  QHBoxLayout *Header = nullptr;
  QToolButton *Toggle = nullptr;
  QToolButton *Failures = nullptr;
  QToolButton *CopyFailures = nullptr;
  QTimer *Feedback = nullptr;
  QLabel *Latest = nullptr;
  QLabel *Error = nullptr;
  QTreeWidget *Tree = nullptr;
  QList<QJsonObject> Records;
  int Count = 0, Failed = 0, LoadedFailures = 0;
  bool Received = false;
  bool Running = false;
  bool Expanded = false;
};
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATEXECUTION_H

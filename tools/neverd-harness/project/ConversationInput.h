//===- ConversationInput.h - Captured user input ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_PROJECT_CONVERSATIONINPUT_H
#define NEVERD_TOOLS_HARNESS_PROJECT_CONVERSATIONINPUT_H

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <optional>

namespace neverd::harness {
/// Exchange the editor and its one saved slot, including captured references.
/// Positions are UTF-16 offsets as in the editor. -1 means no saved draft.
int savedDraftCursor(const QJsonObject &conversation);
bool exchangeDraft(QJsonObject &conversation, int cursor);

struct ConversationInput {
  QString Id, Text, ObjectId, CreatedAt;
  QJsonArray Context;
  static ConversationInput capture(QString text, QString objectId,
                                   QJsonArray context = {},
                                   bool verbatim = false);
  static std::optional<ConversationInput> fromJson(const QJsonObject &value,
                                                   QString &error);
  QJsonObject toJson() const;
  void enqueue(QJsonObject &conversation) const;
  QJsonObject message(const QString &status = "saved") const;
  QString prompt() const;
};
} // namespace neverd::harness
#endif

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
#include <QVariantList>
#include <optional>

namespace neverd::harness {
/// Exchange the editor and its one saved slot, including captured references.
/// Positions are UTF-16 offsets as in the editor. -1 means no saved draft.
int savedDraftCursor(const QJsonObject &conversation);
bool exchangeDraft(QJsonObject &conversation, int cursor);

/// Project a saved question as public input to the same conversation. Image
/// references become labels, and UI-only selection positions stay local.
QString messagePrompt(const QJsonObject &message);

/// The bridge issues edit handles only for messages the runtime can change.
/// A live update becomes editable after it has actually joined the turn.
bool editableMessage(const QJsonObject &message);

/// A reply version belongs to an adjacent saved question and assistant
/// answer in storage order, not to a row number in the rendered list.
bool isReplyPair(const QJsonObject &question, const QJsonObject &answer,
                 bool allowLive = false);
/// The workbench receives only non-editable navigation handles, never a
/// persistent message ID. Reply versions keep separate follow-up histories.
QString passageHandle(const QString &id);
QString passageSlot(const QString &id, int version);
QJsonObject passageReference(QJsonObject anchor, const QString &title);
bool validPassageThreads(const QJsonObject &conversation);
enum class TranscriptView { Main, Side, Workbench };
QVariantList visibleMessages(const QJsonObject &conversation,
                             TranscriptView view);
struct ConversationInput {
  QString Id, Text, ObjectId, CreatedAt;
  QJsonArray Context;
  // An explicit recovery belongs to this input, not to a chat or profile.
  bool TextRecovery = false;
  static ConversationInput capture(QString text, QString objectId,
                                   QJsonArray context = {},
                                   bool verbatim = false);
  static std::optional<ConversationInput> fromJson(const QJsonObject &value,
                                                   QString &error);
  QJsonObject toJson() const;
  void enqueue(QJsonObject &conversation) const;
  void appendSteer(QJsonObject &conversation) const;
  QJsonObject message(const QString &status = "saved") const;
  QString prompt() const;
};
} // namespace neverd::harness
#endif

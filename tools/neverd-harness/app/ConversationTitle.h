//===- ConversationTitle.h - Desktop conversation names ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Name a conversation from its first local question.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_CONVERSATIONTITLE_H
#define NEVERD_TOOLS_HARNESS_APP_CONVERSATIONTITLE_H

#include <QString>
#include <functional>

class QJsonObject;
class QObject;

namespace neverd::harness {
struct ModelProfile;

QString conversationTitle(const QJsonObject &conversation);
void requestConversationTitle(QObject &owner, ModelProfile profile,
                              const QString &key, const QString &question,
                              std::function<void(const QString &)> accept);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_CONVERSATIONTITLE_H

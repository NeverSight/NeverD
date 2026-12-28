//===- ComposerImages.h - Local image input --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode only user-selected local images and capture the destination chat.
//===----------------------------------------------------------------------===//
#pragma once

#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QUrl>

namespace neverd::harness {
class WorkspaceClient;
class ComposerImages final : public QObject {
  Q_OBJECT
public:
  explicit ComposerImages(WorkspaceClient &client);
  Q_INVOKABLE void watch(QQuickItem *surface, bool side);
  Q_INVOKABLE int dropTarget(QQuickItem *source, qreal x, qreal y,
                             const QList<QUrl> &urls) const;
  Q_INVOKABLE bool canPaste() const;
  Q_INVOKABLE bool paste(bool side);
  Q_INVOKABLE bool files(const QList<QUrl> &urls, bool side);
  Q_INVOKABLE QUrl fileUrl(const QString &root, const QString &sha) const;

private:
  WorkspaceClient &Client;
  QPointer<QQuickItem> Main, Side;
  QString sessionId(bool side) const;
};
} // namespace neverd::harness

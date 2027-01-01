//===- ComposerImages.h - Local image input --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode only user-selected local images and capture the destination chat.
//===----------------------------------------------------------------------===//
#pragma once

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QUrl>
#include <QVariant>
#include <QVariantMap>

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
  Q_INVOKABLE QVariant preview(const QString &root, const QVariantMap &ref,
                               bool thumbnail) const;
  Q_INVOKABLE bool reuse(const QString &root, const QVariantMap &ref,
                         bool side);

private:
  WorkspaceClient &Client;
  QPointer<QQuickItem> Main, Side;
  QString sessionId(bool side) const;
};

/// Render only a verified workspace attachment. No user-supplied URL is
/// handed to the QML engine, even when the attachment is unavailable.
class AttachmentPreview : public QQuickItem {
  Q_OBJECT
  Q_PROPERTY(QVariant request MEMBER Request NOTIFY requestChanged)
  Q_PROPERTY(bool ready READ ready NOTIFY statusChanged)
  Q_PROPERTY(bool loading READ loading NOTIFY statusChanged)
public:
  AttachmentPreview();
  bool ready() const { return !Image.isNull(); }
  bool loading() const { return Loading; }

signals:
  void requestChanged();
  void statusChanged();

private:
  void reload();
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
  void geometryChange(const QRectF &geometry, const QRectF &old) override;
  QVariant Request;
  quint64 Generation = 0;
  QImage Image;
  bool Loading = false, Replace = false;
};
} // namespace neverd::harness
